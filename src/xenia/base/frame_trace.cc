/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/base/frame_trace.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace xe {
namespace trace {

DEFINE_transient_bool(trace_capture, false,
                      "Start a frame trace capture (writes a chrome://tracing "
                      "JSON when the burst completes).",
                      "Trace");
DEFINE_uint32(trace_capture_frames, 60,
              "Number of guest frames to capture before auto-dumping JSON. 0 "
              "captures until trace_capture is set false again.",
              "Trace");
DEFINE_uint32(trace_capture_delay_frames, 120,
              "Number of guest frames to skip before starting trace capture. "
              "Use this to skip load screens and warmup. 0 = capture "
              "immediately. ~120 frames = ~3 seconds at 30 FPS.",
              "Trace");
DEFINE_string(trace_output_dir, "",
              "Directory for trace JSON files. Empty = current working dir.",
              "Trace");

namespace {

// One complete (ph:"X") CPU event recorded by a ScopedCpuEvent.
struct CpuEvent {
  const char* category;
  const char* name;
  int64_t ts_us;  // begin
  int64_t dur_us;
  uint32_t tid;
};

// One counter sample (ph:"C").
struct CounterEvent {
  const char* name;
  int64_t ts_us;
  int64_t value;
  uint32_t tid;
};

// One injected GPU event (ph:"X" on a separate pid).
struct GpuEvent {
  const char* category;
  const char* name;
  uint64_t ts_us;
  uint64_t dur_us;
  uint32_t pid;
};

// One injected GPU counter (ph:"C" on a separate pid).
struct GpuCounter {
  const char* name;
  int64_t ts_us;
  int64_t value;
  uint32_t pid;
};

// Per-thread state. Lifetime tied to the thread; cleared between captures.
struct ThreadState {
  std::vector<CpuEvent> cpu_events;
  std::vector<CounterEvent> counters;
  uint32_t tid;
  std::string name;
};

// Active threads registry (keyed by std::thread::id). A thread registers on
// first event emission and is kept for the process lifetime so names persist.
std::mutex g_threads_mutex;
std::unordered_map<std::thread::id, ThreadState*> g_threads;
std::atomic<uint32_t> g_next_tid{1};

// GPU-side injected events (written from the GPU/command-processor thread, but
// guarded by a mutex since multiple backends could contribute).
std::mutex g_gpu_mutex;
std::vector<GpuEvent> g_gpu_events;
std::vector<GpuCounter> g_gpu_counters;
std::atomic<uint32_t> g_next_gpu_pid{0x10000};

// Capture state.
std::atomic<bool> g_capturing{false};
std::atomic<int64_t> g_capture_start_us{0};  // epoch baseline for ts
std::atomic<uint32_t> g_frames_remaining{0};
std::atomic<bool> g_bounded{false};

// Total event count guard so a runaway capture cannot OOM.
std::atomic<size_t> g_total_events{0};
constexpr size_t kMaxEvents = 16 * 1024 * 1024;
std::atomic<uint32_t> g_captured_frame_index{0};

ThreadState* GetThreadState() {
  thread_local ThreadState* tls = nullptr;
  if (tls) {
    return tls;
  }
  // Register lazily.
  ThreadState* s = new ThreadState();
  s->tid = g_next_tid.fetch_add(1, std::memory_order_relaxed);
  {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "thread_%u", s->tid);
    s->name = buf;
  }
  s->cpu_events.reserve(4096);
  s->counters.reserve(256);
  std::lock_guard<std::mutex> lock(g_threads_mutex);
  g_threads[std::this_thread::get_id()] = s;
  tls = s;
  return s;
}

int64_t NowUs() {
  // steady_clock is monotonic and unaffected by wall-clock adjustments.
  auto now = std::chrono::steady_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::microseconds>(now).count();
}

// JSON-escapes a string into out. Names here are compile-time string literals
// (category/name), so this is cheap and only runs at dump time.
void EscapeJson(const char* s, std::string& out) {
  if (!s) {
    return;
  }
  for (const char* p = s; *p; ++p) {
    unsigned char c = static_cast<unsigned char>(*p);
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
        break;
    }
  }
}

std::string TimestampForFilename() {
  std::time_t now = std::time(nullptr);
  std::tm tmv;
#ifdef _WIN32
  localtime_s(&tmv, &now);
#else
  localtime_r(&now, &tmv);
#endif
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d", tmv.tm_year + 1900,
                tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
  return buf;
}

void DoDump() {
  g_capturing.store(false, std::memory_order_release);

  const std::string dir = cvars::trace_output_dir;
  std::string filename =
      (dir.empty() ? std::string() : (dir + "/")) +
      "xenia_trace_" + TimestampForFilename() + ".json";

  std::string out;
  out.reserve(1 << 20);
  out += "{\"traceEvents\":[";

  bool first = true;

  // Process/thread metadata (ph:"M") so chrome shows friendly names.
  {
    std::lock_guard<std::mutex> lock(g_threads_mutex);
    for (auto& [id, s] : g_threads) {
      if (!first) out += ',';
      first = false;
      out += "{\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":1,\"tid\":";
      out += std::to_string(s->tid);
      out += ",\"args\":{\"name\":\"";
      EscapeJson(s->name.c_str(), out);
      out += "\"}}";
    }
  }

  // CPU events.
  {
    std::lock_guard<std::mutex> lock(g_threads_mutex);
    for (auto& [id, s] : g_threads) {
      for (const auto& e : s->cpu_events) {
        if (!first) out += ',';
        first = false;
        out += "{\"name\":\"";
        EscapeJson(e.name, out);
        out += "\",\"cat\":\"";
        EscapeJson(e.category, out);
        out += "\",\"ph\":\"X\",\"ts\":";
        out += std::to_string(e.ts_us);
        out += ",\"dur\":";
        out += std::to_string(e.dur_us);
        out += ",\"pid\":1,\"tid\":";
        out += std::to_string(e.tid);
        out += "}";
      }
      for (const auto& c : s->counters) {
        if (!first) out += ',';
        first = false;
        out += "{\"name\":\"";
        EscapeJson(c.name, out);
        out +=
            "\",\"cat\":\"counter\",\"ph\":\"C\",\"ts\":";
        out += std::to_string(c.ts_us);
        out += ",\"pid\":1,\"tid\":";
        out += std::to_string(c.tid);
        out += ",\"args\":{\"value\":";
        out += std::to_string(c.value);
        out += "}}";
      }
    }
  }

  // GPU events + GPU counters.
  uint32_t gpu_pid = 0x10000;
  {
    std::lock_guard<std::mutex> lock(g_gpu_mutex);
    // Pick the first pid used by any GPU event (there is normally one).
    if (!g_gpu_events.empty()) {
      gpu_pid = g_gpu_events.front().pid;
    } else if (!g_gpu_counters.empty()) {
      gpu_pid = g_gpu_counters.front().pid;
    }
    // Metadata: name the GPU process timeline.
    if (gpu_pid != 0x10000 || !g_gpu_events.empty() || !g_gpu_counters.empty()) {
      if (!first) out += ',';
      first = false;
      out += "{\"name\":\"process_name\",\"ph\":\"M\",\"pid\":";
      out += std::to_string(gpu_pid);
      out += ",\"args\":{\"name\":\"GPU\"}}";
    }
    for (const auto& e : g_gpu_events) {
      if (!first) out += ',';
      first = false;
      out += "{\"name\":\"";
      EscapeJson(e.name, out);
      out += "\",\"cat\":\"";
      EscapeJson(e.category, out);
      out += "\",\"ph\":\"X\",\"ts\":";
      out += std::to_string(e.ts_us);
      out += ",\"dur\":";
      out += std::to_string(e.dur_us);
      out += ",\"pid\":";
      out += std::to_string(e.pid);
      out += ",\"tid\":1}";
    }
    for (const auto& c : g_gpu_counters) {
      if (!first) out += ',';
      first = false;
      out += "{\"name\":\"";
      EscapeJson(c.name, out);
      out +=
          "\",\"cat\":\"gpu_counter\",\"ph\":\"C\",\"ts\":";
      out += std::to_string(c.ts_us);
      out += ",\"pid\":";
      out += std::to_string(c.pid);
      out += ",\"args\":{\"value\":";
      out += std::to_string(c.value);
      out += "}}";
    }
  }

  out += "],\"metadata\":{\"version\":\"1.0\",\"xenia\":\"frame_trace\"}}";

  std::ofstream f(filename, std::ios::binary);
  if (f.is_open()) {
    f << out;
    f.close();
    std::printf("xe::trace: wrote %s (%zu bytes)\n", filename.c_str(),
                out.size());
  } else {
    std::printf("xe::trace: FAILED to write %s\n", filename.c_str());
  }

  // Reset buffers for the next capture.
  {
    std::lock_guard<std::mutex> lock(g_threads_mutex);
    for (auto& [id, s] : g_threads) {
      s->cpu_events.clear();
      s->counters.clear();
    }
  }
  {
    std::lock_guard<std::mutex> lock(g_gpu_mutex);
    g_gpu_events.clear();
    g_gpu_counters.clear();
  }
  g_total_events.store(0, std::memory_order_release);
}

}  // namespace

void Initialize() {}

void Shutdown() {
  if (g_capturing.load(std::memory_order_acquire)) {
    DoDump();
  }
}

bool IsCapturing() {
  return g_capturing.load(std::memory_order_acquire);
}

void StartCapture(uint32_t frame_count) {
  if (g_capturing.load(std::memory_order_acquire)) {
    return;
  }
  // Clear any stale data.
  {
    std::lock_guard<std::mutex> lock(g_threads_mutex);
    for (auto& [id, s] : g_threads) {
      s->cpu_events.clear();
      s->counters.clear();
    }
  }
  {
    std::lock_guard<std::mutex> lock(g_gpu_mutex);
    g_gpu_events.clear();
    g_gpu_counters.clear();
  }
  g_total_events.store(0, std::memory_order_release);
  g_captured_frame_index.store(0, std::memory_order_release);

  g_capture_start_us.store(NowUs(), std::memory_order_release);
  g_frames_remaining.store(frame_count, std::memory_order_release);
  g_frames_remaining.store(frame_count, std::memory_order_release);
  g_bounded.store(frame_count != 0, std::memory_order_release);
  g_capturing.store(true, std::memory_order_release);
  std::printf("xe::trace: capture started (%s)\n",
              frame_count ? "bounded" : "unbounded");
}

bool StopCapture() {
  if (!g_capturing.load(std::memory_order_acquire)) {
    return false;
  }
  DoDump();
  return true;
}

void OnFrameClosed() {
  // A capture request may be pending with a warmup delay. The delay counter
  // is process-wide (it ticks even before actual tracing starts).
  static std::atomic<uint32_t> capture_delay_remaining{0};

  if (!g_capturing.load(std::memory_order_acquire)) {
    uint32_t delay = capture_delay_remaining.load(std::memory_order_acquire);
    if (delay > 0) {
      // Warmup delay still in effect — count down one frame.
      uint32_t prev = delay;
      while (prev > 0) {
        if (capture_delay_remaining.compare_exchange_weak(
                prev, prev - 1, std::memory_order_acq_rel)) {
          break;
        }
      }
      if (prev == 1) {
        std::printf("xe::trace: warmup delay complete, starting capture\n");
        StartCapture(cvars::trace_capture_frames);
      }
      return;
    }

    if (cvars::trace_capture) {
      // New capture request. Check for a warmup delay first.
      delay = cvars::trace_capture_delay_frames;
      if (delay > 0) {
        capture_delay_remaining.store(delay, std::memory_order_release);
        cvars::trace_capture = false;  // consumed
        std::printf(
            "xe::trace: capture requested, waiting %u warmup frames\n", delay);
      } else {
        StartCapture(cvars::trace_capture_frames);
      }
    }
    return;
  }
  if (!g_bounded.load(std::memory_order_acquire)) {
    // Unbounded: stop when the user clears the cvar.
    if (!cvars::trace_capture) {
      DoDump();
    }
    return;
  }
  // Emit a frame-closed counter so each frame has a clear index in the trace.
  Counter("frame_closed",
          static_cast<int64_t>(g_captured_frame_index.fetch_add(1)));
  // fetch_sub returns the previous value; guard against underflow if extra
  // frames slip in between the decrement and the state clear.
  uint32_t prev = g_frames_remaining.load(std::memory_order_acquire);
  while (prev > 0) {
    if (g_frames_remaining.compare_exchange_weak(prev, prev - 1,
                                                 std::memory_order_acq_rel)) {
      break;
    }
  }
  if (prev == 1) {
    cvars::trace_capture = false;
    DoDump();
  }
}

void SetThreadName(const char* name) {
  ThreadState* s = GetThreadState();
  std::lock_guard<std::mutex> lock(g_threads_mutex);
  s->name = name ? name : "unnamed";
}

ScopedCpuEvent::ScopedCpuEvent(const char* category, const char* name)
    : begin_ts_us_(0), slot_index_(0), active_(false) {
  if (!g_capturing.load(std::memory_order_acquire)) {
    return;
  }
  if (g_total_events.load(std::memory_order_relaxed) >= kMaxEvents) {
    return;
  }
  ThreadState* s = GetThreadState();
  begin_ts_us_ = NowUs();
  size_t idx = s->cpu_events.size();
  s->cpu_events.push_back(CpuEvent{category, name, begin_ts_us_, 0, s->tid});
  slot_index_ = static_cast<uint32_t>(idx);
  active_ = true;
}

ScopedCpuEvent::~ScopedCpuEvent() {
  if (!active_) {
    return;
  }
  ThreadState* s = GetThreadState();
  int64_t end = NowUs();
  // The slot index is stable for the lifetime of this scope (no other scope
  // can erase it), so write the duration directly.
  s->cpu_events[slot_index_].dur_us = end - begin_ts_us_;
}

void Counter(const char* name, int64_t value) {
  if (!g_capturing.load(std::memory_order_acquire)) {
    return;
  }
  ThreadState* s = GetThreadState();
  s->counters.push_back(
      CounterEvent{name, NowUs(), value, s->tid});
}

void AddGpuEvent(const char* category, const char* name, uint64_t ts_us,
                 uint64_t dur_us, uint32_t pid) {
  if (!g_capturing.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard<std::mutex> lock(g_gpu_mutex);
  g_gpu_events.push_back(GpuEvent{category, name, ts_us, dur_us, pid});
}

void AddGpuCounter(const char* name, int64_t value, uint32_t pid) {
  if (!g_capturing.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard<std::mutex> lock(g_gpu_mutex);
  g_gpu_counters.push_back(
      GpuCounter{name, NowUs(), value, pid});
}

}  // namespace trace
}  // namespace xe

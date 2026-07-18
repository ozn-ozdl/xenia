/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_BASE_FRAME_TRACE_H_
#define XENIA_BASE_FRAME_TRACE_H_

#include <cstdint>

#include "xenia/base/cvar.h"

namespace xe {
namespace trace {

// Chrome "chrome://tracing" JSON profiler/tracer.
//
// Captures scoped CPU events (ph:"X") and counter samples (ph:"C") from
// thread-local buffers with near-zero overhead when disabled, plus GPU
// timestamp-query events injected from the Vulkan backend. On capture
// completion a single JSON file is written that loads directly into
// chrome://tracing.
//
// This is intentionally independent of the legacy MicroProfile integration
// (XE_OPTION_PROFILING) which is compiled out everywhere.

DECLARE_bool(trace_capture);
DECLARE_uint32(trace_capture_frames);
DECLARE_uint32(trace_capture_delay_frames);
DECLARE_string(trace_output_dir);

// Optional explicit init/shutdown (recorder is otherwise lazy).
void Initialize();
void Shutdown();

// --- Capture control --------------------------------------------------------

// True between StartCapture and the auto-dump (or an explicit StopCapture).
bool IsCapturing();

// Begins a capture burst of frame_count guest frames. When frame_count frames
// have closed (OnFrameClosed), the JSON is written automatically. Pass 0 for
// an unbounded capture that must be stopped explicitly with StopCapture.
void StartCapture(uint32_t frame_count);

// Stops capturing immediately and writes the JSON file. Safe to call when not
// capturing. Returns true if a file was written.
bool StopCapture();

// Called by the GPU frame loop at the end of each guest frame (IssueSwap /
// frame close). Decrements the remaining-frame counter and, when it hits zero,
// triggers the JSON dump.
void OnFrameClosed();

// --- CPU events (thread-local, no-op when not capturing) --------------------

class ScopedCpuEvent {
 public:
  ScopedCpuEvent(const char* category, const char* name);
  ~ScopedCpuEvent();
  ScopedCpuEvent(const ScopedCpuEvent&) = delete;
  ScopedCpuEvent& operator=(const ScopedCpuEvent&) = delete;

 private:
  // Begin timestamp (microseconds since capture epoch). Only valid when the
  // constructor found capturing active and recorded an event slot.
  int64_t begin_ts_us_;
  uint32_t slot_index_;
  bool active_;
};

// Records a counter sample on the calling thread.
void Counter(const char* name, int64_t value);

// Sets a human-readable name for the calling thread (call once on thread start).
void SetThreadName(const char* name);

// --- GPU events (thread-safe, injected by the Vulkan backend) ---------------

// Adds a complete GPU event resolved from a timestamp query. pid separates GPU
// timelines from CPU process(es) in chrome://tracing.
void AddGpuEvent(const char* category, const char* name, uint64_t ts_us,
                 uint64_t dur_us, uint32_t pid);

// Marks a GPU counter sample (resolved timestamp-query gap, encoder count, etc).
void AddGpuCounter(const char* name, int64_t value, uint32_t pid);

}  // namespace trace
}  // namespace xe

// Token-paste helper for unique line-local variable names.
#define XE_TRACE_CONCAT_INNER(a, b) a##b
#define XE_TRACE_CONCAT(a, b) XE_TRACE_CONCAT_INNER(a, b)

// Convenience macros. All compile to nothing-of-consequence when capturing is
// off (a single relaxed atomic load + branch).
#define XE_TRACE_SCOPED(category, name)                                    \
  ::xe::trace::ScopedCpuEvent XE_TRACE_CONCAT(__xe_trace_scope_, __LINE__)( \
      category, name)
#define XE_TRACE_SCOPED_F(category)                                         \
  ::xe::trace::ScopedCpuEvent XE_TRACE_CONCAT(__xe_trace_scope_, __LINE__)( \
      category, __FUNCTION__)
#define XE_TRACE_COUNTER(name, value) ::xe::trace::Counter(name, value)

#endif  // XENIA_BASE_FRAME_TRACE_H_

/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2024 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/base/exception_handler.h"

#include <mach/mach.h>
#include <signal.h>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <sys/sysctl.h>
#include <unistd.h>

#include "xenia/base/assert.h"
#include "xenia/base/host_thread_context.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/platform.h"

namespace xe {

bool signal_handlers_installed_ = false;
struct sigaction original_sigill_handler_;
struct sigaction original_sigsegv_handler_;
struct sigaction original_sigbus_handler_;
struct sigaction original_sigtrap_handler_;

constexpr size_t kMaxHandlerCount = 8;

std::pair<ExceptionHandler::Handler, void*> handlers_[kMaxHandlerCount];

// [DIAG] Minimal write-based stderr printing, async-signal-safe enough for
// crash-time tracing (no heap, no locks beyond kernel).
static void TracePrint(const char* format, ...) {
  char buffer[512];
  va_list args;
  va_start(args, format);
  int n = vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  if (n > 0) {
    ssize_t written = ::write(STDERR_FILENO, buffer,
                              static_cast<size_t>(n));
    (void)written;
  }
}

static void ExceptionHandlerCallback(int signal_number, siginfo_t* signal_info,
                                     void* signal_context) {
#if XE_ARCH_ARM64 && XE_PLATFORM_MAC
  // [DIAG] Trace raw kernel-delivered signal state before any processing.
  static const bool exc_trace_enabled =
      std::getenv("XENIA_EXC_TRACE") != nullptr;
  if (exc_trace_enabled) {
    ucontext_t* trace_uc = reinterpret_cast<ucontext_t*>(signal_context);
    // ARM64 unix_signal_context: __ss = thread state, __es = exception state
    // (holds the true FAR and ESR regardless of si_addr fidelity).
    TracePrint(
        "[XEXC] sig=%d si_code=%x si_addr=%p far=%016llx esr=%08x pc=%016llx\n",
        signal_number,
        static_cast<uint32_t>(signal_info ? signal_info->si_code : -1),
        signal_info ? signal_info->si_addr : nullptr,
        (unsigned long long)trace_uc->uc_mcontext->__es.__far,
        (unsigned int)trace_uc->uc_mcontext->__es.__esr,
        (unsigned long long)trace_uc->uc_mcontext->__ss.__pc);
    uint32_t esr = (uint32_t)trace_uc->uc_mcontext->__es.__esr;
    if (esr != 0) {
      uint32_t ec = (esr >> 26) & 0x3F;
      uint32_t iss = esr & 0x1FFFFFF;
      const char* kind = "other";
      if (ec == 0x24) {
        kind = (iss & (1 << 6)) ? "data-abort WRITE" : "data-abort READ";
      } else if (ec == 0x20) {
        kind = "instr-abort";
      } else if (ec == 0x22 || ec == 0x21) {
        kind = "illegal/svc";
      } else if (ec == 0x3C) {
        kind = "BRK";
      }
      bool far_unknown = ((iss >> 24) & 1) != 0;  // ISV/set for data aborts.
      TracePrint("[XEXC]   decoded: EC=%02x class=%s far_valid=%s\n", ec, kind,
                 far_unknown ? "no" : "yes");
    }
  }
#endif
#if XE_ARCH_AMD64
  ucontext_t* uc = reinterpret_cast<ucontext_t*>(signal_context);
  HostThreadContext thread_context;

  thread_context.rip = uint64_t(uc->uc_mcontext->__ss.__rip);
  thread_context.eflags = uint32_t(uc->uc_mcontext->__ss.__rflags);
  thread_context.rax = uint64_t(uc->uc_mcontext->__ss.__rax);
  thread_context.rcx = uint64_t(uc->uc_mcontext->__ss.__rcx);
  thread_context.rdx = uint64_t(uc->uc_mcontext->__ss.__rdx);
  thread_context.rbx = uint64_t(uc->uc_mcontext->__ss.__rbx);
  thread_context.rsp = uint64_t(uc->uc_mcontext->__ss.__rsp);
  thread_context.rbp = uint64_t(uc->uc_mcontext->__ss.__rbp);
  thread_context.rsi = uint64_t(uc->uc_mcontext->__ss.__rsi);
  thread_context.rdi = uint64_t(uc->uc_mcontext->__ss.__rdi);
  thread_context.r8 = uint64_t(uc->uc_mcontext->__ss.__r8);
  thread_context.r9 = uint64_t(uc->uc_mcontext->__ss.__r9);
  thread_context.r10 = uint64_t(uc->uc_mcontext->__ss.__r10);
  thread_context.r11 = uint64_t(uc->uc_mcontext->__ss.__r11);
  thread_context.r12 = uint64_t(uc->uc_mcontext->__ss.__r12);
  thread_context.r13 = uint64_t(uc->uc_mcontext->__ss.__r13);
  thread_context.r14 = uint64_t(uc->uc_mcontext->__ss.__r14);
  thread_context.r15 = uint64_t(uc->uc_mcontext->__ss.__r15);

  for (int i = 0; i < 16; ++i) {
    const uint64_t* xmm_base = reinterpret_cast<const uint64_t*>(
        &uc->uc_mcontext->__fs.__fpu_xmm0);
    thread_context.xmm_registers[i] = *reinterpret_cast<const vec128_t*>(xmm_base + i * 2);
  }

#elif XE_ARCH_ARM64
  ucontext_t* uc = reinterpret_cast<ucontext_t*>(signal_context);
  HostThreadContext thread_context;

  const arm_thread_state64_t& ss = uc->uc_mcontext->__ss;
  for (int i = 0; i < 29; ++i) {
    thread_context.x[i] = ss.__x[i];
  }
  thread_context.sp = ss.__sp;
  thread_context.pc = ss.__pc;
  thread_context.pstate = ss.__cpsr;

  const auto& fpu = uc->uc_mcontext->__ns;
  thread_context.fpsr = fpu.__fpsr;
  thread_context.fpcr = fpu.__fpcr;
  for (int i = 0; i < 32; ++i) {
    thread_context.v[i] = *reinterpret_cast<const vec128_t*>(&fpu.__v[i]);
  }
#endif

  Exception ex;
  switch (signal_number) {
    case SIGILL:
      ex.InitializeIllegalInstruction(&thread_context);
      break;
    case SIGTRAP:
      ex.InitializeIllegalInstruction(&thread_context);
      break;
    case SIGBUS:
    case SIGSEGV: {
      Exception::AccessViolationOperation access_violation_operation =
          Exception::AccessViolationOperation::kUnknown;
#if XE_ARCH_AMD64
      access_violation_operation =
          (uc->uc_mcontext->__es.__err & 0x02)
              ? Exception::AccessViolationOperation::kWrite
              : Exception::AccessViolationOperation::kRead;
#elif XE_ARCH_ARM64
      // macOS does not expose ESR_EL1 in the signal context,
      // so decode the faulting instruction to determine read vs write.
      if (signal_info->si_addr) {
        uint32_t insn = *reinterpret_cast<const uint32_t*>(thread_context.pc);
        // Bit 22 is 1 for loads, 0 for stores (most ARM64 LDR/STR variants)
        // Also check for SIMD/FP loads (bit 22 = 1) vs stores (bit 22 = 0)
        bool is_load = (insn & (1u << 22)) != 0;
        access_violation_operation = is_load
            ? Exception::AccessViolationOperation::kRead
            : Exception::AccessViolationOperation::kWrite;
      }
#endif
      ex.InitializeAccessViolation(
          &thread_context, reinterpret_cast<uint64_t>(signal_info->si_addr),
          access_violation_operation);
    } break;
    default:
      assert_unhandled_case(signal_number);
  }

  for (size_t i = 0; i < xe::countof(handlers_) && handlers_[i].first; ++i) {
    if (handlers_[i].first(&ex, handlers_[i].second)) {
#if XE_ARCH_AMD64
      uc->uc_mcontext->__ss.__rip = thread_context.rip;
      uc->uc_mcontext->__ss.__rflags = thread_context.eflags;

      static constexpr size_t kIntRegisterMap[] = {
          0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
      };
      uint16_t modified_int_registers_remaining = ex.modified_int_registers();
      uint32_t modified_register_index;
      while (xe::bit_scan_forward(modified_int_registers_remaining,
                                  &modified_register_index)) {
        modified_int_registers_remaining &=
            ~(UINT16_C(1) << modified_register_index);
        uint64_t* regs = reinterpret_cast<uint64_t*>(&uc->uc_mcontext->__ss.__rax);
        regs[kIntRegisterMap[modified_register_index]] =
            thread_context.int_registers[modified_register_index];
      }
      uint16_t modified_xmm_registers_remaining = ex.modified_xmm_registers();
      while (xe::bit_scan_forward(modified_xmm_registers_remaining,
                                  &modified_register_index)) {
        modified_xmm_registers_remaining &=
            ~(UINT16_C(1) << modified_register_index);
        auto* xmm_base = reinterpret_cast<uint64_t*>(&uc->uc_mcontext->__fs.__fpu_xmm0);
        auto* xmm_reg = reinterpret_cast<vec128_t*>(xmm_base + modified_register_index * 2);
        *xmm_reg = thread_context.xmm_registers[modified_register_index];
      }
#elif XE_ARCH_ARM64
      arm_thread_state64_t& ss = uc->uc_mcontext->__ss;
      for (int i = 0; i < 29; ++i) {
        if (ex.modified_x_registers() & (1 << i)) {
          ss.__x[i] = thread_context.x[i];
        }
      }
      ss.__sp = thread_context.sp;
      ss.__pc = thread_context.pc;
      ss.__cpsr = thread_context.pstate;

      auto& fpu = uc->uc_mcontext->__ns;
      fpu.__fpsr = thread_context.fpsr;
      fpu.__fpcr = thread_context.fpcr;
      uint32_t modified_v_registers_remaining = ex.modified_v_registers();
      uint32_t modified_register_index;
      while (xe::bit_scan_forward(modified_v_registers_remaining,
                                  &modified_register_index)) {
        modified_v_registers_remaining &=
            ~(UINT32_C(1) << modified_register_index);
        *reinterpret_cast<vec128_t*>(&fpu.__v[modified_register_index]) = thread_context.v[modified_register_index];
      }
#endif
      return;
    }
  }
}

void ExceptionHandler::Install(Handler fn, void* data) {
  if (!signal_handlers_installed_) {
    struct sigaction signal_handler;

    std::memset(&signal_handler, 0, sizeof(signal_handler));
    signal_handler.sa_sigaction = ExceptionHandlerCallback;
    signal_handler.sa_flags = SA_SIGINFO;

    if (sigaction(SIGILL, &signal_handler, &original_sigill_handler_) != 0) {
      assert_always("Failed to install new SIGILL handler");
    }
    if (sigaction(SIGSEGV, &signal_handler, &original_sigsegv_handler_) != 0) {
      assert_always("Failed to install new SIGSEGV handler");
    }
    if (sigaction(SIGBUS, &signal_handler, &original_sigbus_handler_) != 0) {
      assert_always("Failed to install new SIGBUS handler");
    }
    if (sigaction(SIGTRAP, &signal_handler, &original_sigtrap_handler_) != 0) {
      assert_always("Failed to install new SIGTRAP handler");
    }
    signal_handlers_installed_ = true;
  }

  for (size_t i = 0; i < xe::countof(handlers_); ++i) {
    if (!handlers_[i].first) {
      handlers_[i].first = fn;
      handlers_[i].second = data;
      return;
    }
  }
  assert_always("Too many exception handlers installed");
}

void ExceptionHandler::Uninstall(Handler fn, void* data) {
  for (size_t i = 0; i < xe::countof(handlers_); ++i) {
    if (handlers_[i].first == fn && handlers_[i].second == data) {
      for (; i < xe::countof(handlers_) - 1; ++i) {
        handlers_[i] = handlers_[i + 1];
      }
      handlers_[i].first = nullptr;
      handlers_[i].second = nullptr;
      break;
    }
  }

  bool has_any = false;
  for (size_t i = 0; i < xe::countof(handlers_); ++i) {
    if (handlers_[i].first) {
      has_any = true;
      break;
    }
  }
  if (!has_any) {
    if (signal_handlers_installed_) {
      if (sigaction(SIGILL, &original_sigill_handler_, NULL) != 0) {
        assert_always("Failed to restore original SIGILL handler");
      }
      if (sigaction(SIGSEGV, &original_sigsegv_handler_, NULL) != 0) {
        assert_always("Failed to restore original SIGSEGV handler");
      }
      if (sigaction(SIGBUS, &original_sigbus_handler_, NULL) != 0) {
        assert_always("Failed to restore original SIGBUS handler");
      }
      if (sigaction(SIGTRAP, &original_sigtrap_handler_, NULL) != 0) {
        assert_always("Failed to restore original SIGTRAP handler");
      }
      signal_handlers_installed_ = false;
    }
  }
}

}  // namespace xe
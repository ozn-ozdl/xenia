/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/backend/a64/a64_sequences.h"

#include "xenia/cpu/backend/a64/a64_emitter.h"
#include "xenia/cpu/backend/a64/a64_op.h"
#include "xenia/cpu/backend/a64/a64_stack_layout.h"
#include "xenia/cpu/hir/instr.h"

namespace xe {
namespace cpu {
namespace backend {
namespace a64 {

volatile int anchor_control = 0;

// ============================================================================
// OPCODE_BRANCH
// ============================================================================
struct BRANCH : Sequence<BRANCH, I<OPCODE_BRANCH, VoidOp, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.b(e.GetLabel(i.src1.value->id));
  }
};
EMITTER_OPCODE_TABLE(OPCODE_BRANCH, BRANCH);

// ============================================================================
// OPCODE_BRANCH_TRUE / OPCODE_BRANCH_FALSE - lazy guest-CR fast path
// ============================================================================
// The PPC frontend's UpdateCR emits interleaved COMPARE + STORE_CONTEXT pairs
// for the lt/gt/eq bytes of one CR field, and guest conditional branches read
// one of those bytes back (LoadCRField) and test it. When a BRANCH_TRUE/
// BRANCH_FALSE directly consumes such a LOAD_CONTEXT and nothing but flag-
// preserving STORE_CONTEXTs separates the producing integer COMPARE from the
// branch, host NZCV still holds the guest comparison result - so the entire
// chain collapses to a single b.<cond> and the cset/ldrb/cbnz round-trip
// disappears. The context stores are kept; they remain correct for any other
// reader.
namespace {

Xbyak_aarch64::Cond InvertArmCond(Xbyak_aarch64::Cond c) {
  switch (c) {
    case Xbyak_aarch64::EQ:
      return Xbyak_aarch64::NE;
    case Xbyak_aarch64::NE:
      return Xbyak_aarch64::EQ;
    case Xbyak_aarch64::LT:
      return Xbyak_aarch64::GE;
    case Xbyak_aarch64::GE:
      return Xbyak_aarch64::LT;
    case Xbyak_aarch64::LE:
      return Xbyak_aarch64::GT;
    case Xbyak_aarch64::GT:
      return Xbyak_aarch64::LE;
    case Xbyak_aarch64::CC:
      return Xbyak_aarch64::CS;
    case Xbyak_aarch64::CS:
      return Xbyak_aarch64::CC;
    case Xbyak_aarch64::LS:
      return Xbyak_aarch64::HI;
    case Xbyak_aarch64::HI:
      return Xbyak_aarch64::LS;
    default:
      return c;
  }
}

bool TryEmitGuestCondBranch(A64Emitter& e, const hir::Instr* br,
                            const Xbyak_aarch64::Label& label,
                            bool branch_if_set) {
  auto is_icompare = [](hir::Opcode op) {
    switch (op) {
      case hir::OPCODE_COMPARE_EQ:
      case hir::OPCODE_COMPARE_NE:
      case hir::OPCODE_COMPARE_SLT:
      case hir::OPCODE_COMPARE_SLE:
      case hir::OPCODE_COMPARE_SGT:
      case hir::OPCODE_COMPARE_SGE:
      case hir::OPCODE_COMPARE_ULT:
      case hir::OPCODE_COMPARE_ULE:
      case hir::OPCODE_COMPARE_UGT:
      case hir::OPCODE_COMPARE_UGE:
        return true;
      default:
        return false;
    }
  };

  const hir::Instr* cmp = nullptr;
  const hir::Instr* br_prev = br->prev;
  if (br_prev && br_prev->GetOpcodeNum() == hir::OPCODE_LOAD_CONTEXT &&
      br_prev->dest == br->src1.value) {
    // Unpromoted shape: BRANCH consumes a CR-byte LOAD_CONTEXT fed by a
    // STORE_CONTEXT from a compare. Walk the flag-preserving stores back to
    // that compare.
    const uint64_t cr_offset = br_prev->src1.offset;
    const hir::Instr* feeding_store = nullptr;
    const hir::Instr* prev = br_prev->prev;
    while (prev && prev->GetOpcodeNum() == hir::OPCODE_STORE_CONTEXT) {
      if (!feeding_store && prev->src1.offset == cr_offset) {
        feeding_store = prev;
      }
      prev = prev->prev;
    }
    if (!feeding_store || !prev || !is_icompare(prev->GetOpcodeNum()) ||
        prev->dest != feeding_store->src2.value) {
      return false;
    }
    cmp = prev;
  } else {
    // Promoted shape: BRANCH consumes the compare result value directly.
    // UpdateCR emits interleaved compare/store pairs for the lt/gt/eq bits
    // of the same source pair, so walk back through flag-preserving
    // STORE_CONTEXTs and same-source COMPAREs until the compare that produced
    // this branch's condition value. Every compare seen shares the same
    // operand pair, hence the same NZCV relation, so projecting any of them
    // (the producer's own condition) is exact.
    const hir::Value* cond_value = br->src1.value;
    const hir::Value* src1 = nullptr;
    const hir::Value* src2 = nullptr;
    const hir::Instr* prev = br->prev;
    while (prev) {
      const hir::Opcode op = prev->GetOpcodeNum();
      if (op == hir::OPCODE_STORE_CONTEXT) {
        prev = prev->prev;
        continue;
      }
      if (!is_icompare(op)) {
        return false;
      }
      if (!src1) {
        src1 = prev->src1.value;
        src2 = prev->src2.value;
      } else if (prev->src1.value != src1 || prev->src2.value != src2) {
        return false;
      }
      if (op == hir::OPCODE_ASSIGN && prev->dest == cond_value) {
        // Optimization passes may re-expose the condition through a copy;
        // follow it and keep scanning for the producing compare.
        cond_value = prev->src1.value;
        prev = prev->prev;
        continue;
      }
      if (prev->dest == cond_value) {
        cmp = prev;
        break;
      }
      prev = prev->prev;
    }
    if (!cmp) {
      return false;
    }
  }
  Xbyak_aarch64::Cond cond;
  switch (cmp->GetOpcodeNum()) {
    case hir::OPCODE_COMPARE_EQ:
      cond = Xbyak_aarch64::EQ;
      break;
    case hir::OPCODE_COMPARE_NE:
      cond = Xbyak_aarch64::NE;
      break;
    case hir::OPCODE_COMPARE_SLT:
      cond = Xbyak_aarch64::LT;
      break;
    case hir::OPCODE_COMPARE_SLE:
      cond = Xbyak_aarch64::LE;
      break;
    case hir::OPCODE_COMPARE_SGT:
      cond = Xbyak_aarch64::GT;
      break;
    case hir::OPCODE_COMPARE_SGE:
      cond = Xbyak_aarch64::GE;
      break;
    case hir::OPCODE_COMPARE_ULT:
      cond = Xbyak_aarch64::CC;
      break;
    case hir::OPCODE_COMPARE_ULE:
      cond = Xbyak_aarch64::LS;
      break;
    case hir::OPCODE_COMPARE_UGT:
      cond = Xbyak_aarch64::HI;
      break;
    case hir::OPCODE_COMPARE_UGE:
      cond = Xbyak_aarch64::CS;
      break;
    default:
      return false;
  }
  if (!branch_if_set) {
    cond = InvertArmCond(cond);
  }
  e.b(cond, label);
  return true;
}

}  // namespace

// ============================================================================
// OPCODE_BRANCH_TRUE
// ============================================================================
struct BRANCH_TRUE_I8
    : Sequence<BRANCH_TRUE_I8, I<OPCODE_BRANCH_TRUE, VoidOp, I8Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    if (TryEmitGuestCondBranch(e, i.instr, e.GetLabel(i.src2.value->id),
                               true)) {
      return;
    }
    e.cbnz(i.src1, e.GetLabel(i.src2.value->id));
  }
};
struct BRANCH_TRUE_I16
    : Sequence<BRANCH_TRUE_I16, I<OPCODE_BRANCH_TRUE, VoidOp, I16Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.cbnz(i.src1, e.GetLabel(i.src2.value->id));
  }
};
struct BRANCH_TRUE_I32
    : Sequence<BRANCH_TRUE_I32, I<OPCODE_BRANCH_TRUE, VoidOp, I32Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.cbnz(i.src1, e.GetLabel(i.src2.value->id));
  }
};
struct BRANCH_TRUE_I64
    : Sequence<BRANCH_TRUE_I64, I<OPCODE_BRANCH_TRUE, VoidOp, I64Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.cbnz(i.src1, e.GetLabel(i.src2.value->id));
  }
};
struct BRANCH_TRUE_F32
    : Sequence<BRANCH_TRUE_F32, I<OPCODE_BRANCH_TRUE, VoidOp, F32Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.fmov(e.w0, i.src1);
    e.cbnz(e.w0, e.GetLabel(i.src2.value->id));
  }
};
struct BRANCH_TRUE_F64
    : Sequence<BRANCH_TRUE_F64, I<OPCODE_BRANCH_TRUE, VoidOp, F64Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.fmov(e.x0, i.src1);
    e.cbnz(e.x0, e.GetLabel(i.src2.value->id));
  }
};
EMITTER_OPCODE_TABLE(OPCODE_BRANCH_TRUE, BRANCH_TRUE_I8, BRANCH_TRUE_I16,
                     BRANCH_TRUE_I32, BRANCH_TRUE_I64, BRANCH_TRUE_F32,
                     BRANCH_TRUE_F64);

// ============================================================================
// OPCODE_BRANCH_FALSE
// ============================================================================
struct BRANCH_FALSE_I8
    : Sequence<BRANCH_FALSE_I8, I<OPCODE_BRANCH_FALSE, VoidOp, I8Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    if (TryEmitGuestCondBranch(e, i.instr, e.GetLabel(i.src2.value->id),
                               false)) {
      return;
    }
    e.cbz(i.src1, e.GetLabel(i.src2.value->id));
  }
};
struct BRANCH_FALSE_I16
    : Sequence<BRANCH_FALSE_I16,
               I<OPCODE_BRANCH_FALSE, VoidOp, I16Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.cbz(i.src1, e.GetLabel(i.src2.value->id));
  }
};
struct BRANCH_FALSE_I32
    : Sequence<BRANCH_FALSE_I32,
               I<OPCODE_BRANCH_FALSE, VoidOp, I32Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.cbz(i.src1, e.GetLabel(i.src2.value->id));
  }
};
struct BRANCH_FALSE_I64
    : Sequence<BRANCH_FALSE_I64,
               I<OPCODE_BRANCH_FALSE, VoidOp, I64Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.cbz(i.src1, e.GetLabel(i.src2.value->id));
  }
};
struct BRANCH_FALSE_F32
    : Sequence<BRANCH_FALSE_F32,
               I<OPCODE_BRANCH_FALSE, VoidOp, F32Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.fmov(e.w0, i.src1);
    e.cbz(e.w0, e.GetLabel(i.src2.value->id));
  }
};
struct BRANCH_FALSE_F64
    : Sequence<BRANCH_FALSE_F64,
               I<OPCODE_BRANCH_FALSE, VoidOp, F64Op, LabelOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.fmov(e.x0, i.src1);
    e.cbz(e.x0, e.GetLabel(i.src2.value->id));
  }
};
EMITTER_OPCODE_TABLE(OPCODE_BRANCH_FALSE, BRANCH_FALSE_I8, BRANCH_FALSE_I16,
                     BRANCH_FALSE_I32, BRANCH_FALSE_I64, BRANCH_FALSE_F32,
                     BRANCH_FALSE_F64);

// ============================================================================
// OPCODE_RETURN
// ============================================================================
struct RETURN : Sequence<RETURN, I<OPCODE_RETURN, VoidOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // Jump to epilog (unless this is the last instruction before epilog).
    if (i.instr->next || i.instr->block->next) {
      e.b(e.epilog_label());
    }
  }
};
EMITTER_OPCODE_TABLE(OPCODE_RETURN, RETURN);

// ============================================================================
// OPCODE_SET_RETURN_ADDRESS
// ============================================================================
struct SET_RETURN_ADDRESS
    : Sequence<SET_RETURN_ADDRESS,
               I<OPCODE_SET_RETURN_ADDRESS, VoidOp, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.SetReturnAddress(i.src1.constant());
  }
};
EMITTER_OPCODE_TABLE(OPCODE_SET_RETURN_ADDRESS, SET_RETURN_ADDRESS);

// ============================================================================
// OPCODE_DEBUG_BREAK
// ============================================================================
struct DEBUG_BREAK : Sequence<DEBUG_BREAK, I<OPCODE_DEBUG_BREAK, VoidOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) { e.DebugBreak(); }
};
EMITTER_OPCODE_TABLE(OPCODE_DEBUG_BREAK, DEBUG_BREAK);

// ============================================================================
// OPCODE_DEBUG_BREAK_TRUE
// ============================================================================
struct DEBUG_BREAK_TRUE_I8
    : Sequence<DEBUG_BREAK_TRUE_I8, I<OPCODE_DEBUG_BREAK_TRUE, VoidOp, I8Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.DebugBreak();
    e.L(skip);
  }
};
struct DEBUG_BREAK_TRUE_I16
    : Sequence<DEBUG_BREAK_TRUE_I16,
               I<OPCODE_DEBUG_BREAK_TRUE, VoidOp, I16Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.DebugBreak();
    e.L(skip);
  }
};
struct DEBUG_BREAK_TRUE_I32
    : Sequence<DEBUG_BREAK_TRUE_I32,
               I<OPCODE_DEBUG_BREAK_TRUE, VoidOp, I32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.DebugBreak();
    e.L(skip);
  }
};
struct DEBUG_BREAK_TRUE_I64
    : Sequence<DEBUG_BREAK_TRUE_I64,
               I<OPCODE_DEBUG_BREAK_TRUE, VoidOp, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.DebugBreak();
    e.L(skip);
  }
};
struct DEBUG_BREAK_TRUE_F32
    : Sequence<DEBUG_BREAK_TRUE_F32,
               I<OPCODE_DEBUG_BREAK_TRUE, VoidOp, F32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.fmov(e.w0, i.src1);
    auto& skip = e.NewCachedLabel();
    e.cbz(e.w0, skip);
    e.DebugBreak();
    e.L(skip);
  }
};
struct DEBUG_BREAK_TRUE_F64
    : Sequence<DEBUG_BREAK_TRUE_F64,
               I<OPCODE_DEBUG_BREAK_TRUE, VoidOp, F64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.fmov(e.x0, i.src1);
    auto& skip = e.NewCachedLabel();
    e.cbz(e.x0, skip);
    e.DebugBreak();
    e.L(skip);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_DEBUG_BREAK_TRUE, DEBUG_BREAK_TRUE_I8,
                     DEBUG_BREAK_TRUE_I16, DEBUG_BREAK_TRUE_I32,
                     DEBUG_BREAK_TRUE_I64, DEBUG_BREAK_TRUE_F32,
                     DEBUG_BREAK_TRUE_F64);

// ============================================================================
// OPCODE_TRAP
// ============================================================================
struct TRAP : Sequence<TRAP, I<OPCODE_TRAP, VoidOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.Trap(i.instr->flags);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_TRAP, TRAP);

// ============================================================================
// OPCODE_TRAP_TRUE
// ============================================================================
struct TRAP_TRUE_I8
    : Sequence<TRAP_TRUE_I8, I<OPCODE_TRAP_TRUE, VoidOp, I8Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.Trap(i.instr->flags);
    e.L(skip);
  }
};
struct TRAP_TRUE_I16
    : Sequence<TRAP_TRUE_I16, I<OPCODE_TRAP_TRUE, VoidOp, I16Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.Trap(i.instr->flags);
    e.L(skip);
  }
};
struct TRAP_TRUE_I32
    : Sequence<TRAP_TRUE_I32, I<OPCODE_TRAP_TRUE, VoidOp, I32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.Trap(i.instr->flags);
    e.L(skip);
  }
};
struct TRAP_TRUE_I64
    : Sequence<TRAP_TRUE_I64, I<OPCODE_TRAP_TRUE, VoidOp, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.Trap(i.instr->flags);
    e.L(skip);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_TRAP_TRUE, TRAP_TRUE_I8, TRAP_TRUE_I16,
                     TRAP_TRUE_I32, TRAP_TRUE_I64);

// ============================================================================
// OPCODE_RETURN_TRUE
// ============================================================================
struct RETURN_TRUE_I8
    : Sequence<RETURN_TRUE_I8, I<OPCODE_RETURN_TRUE, VoidOp, I8Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.cbnz(i.src1, e.epilog_label());
  }
};
struct RETURN_TRUE_I16
    : Sequence<RETURN_TRUE_I16, I<OPCODE_RETURN_TRUE, VoidOp, I16Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.cbnz(i.src1, e.epilog_label());
  }
};
struct RETURN_TRUE_I32
    : Sequence<RETURN_TRUE_I32, I<OPCODE_RETURN_TRUE, VoidOp, I32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.cbnz(i.src1, e.epilog_label());
  }
};
struct RETURN_TRUE_I64
    : Sequence<RETURN_TRUE_I64, I<OPCODE_RETURN_TRUE, VoidOp, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.cbnz(i.src1, e.epilog_label());
  }
};
EMITTER_OPCODE_TABLE(OPCODE_RETURN_TRUE, RETURN_TRUE_I8, RETURN_TRUE_I16,
                     RETURN_TRUE_I32, RETURN_TRUE_I64);

// ============================================================================
// OPCODE_CALL
// ============================================================================
struct CALL : Sequence<CALL, I<OPCODE_CALL, VoidOp, SymbolOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    assert_true(i.src1.value->is_guest());
    e.Call(i.instr, static_cast<GuestFunction*>(i.src1.value));
  }
};
EMITTER_OPCODE_TABLE(OPCODE_CALL, CALL);

// ============================================================================
// OPCODE_CALL_TRUE
// ============================================================================
struct CALL_TRUE_I8
    : Sequence<CALL_TRUE_I8, I<OPCODE_CALL_TRUE, VoidOp, I8Op, SymbolOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    assert_true(i.src2.value->is_guest());
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.Call(i.instr, static_cast<GuestFunction*>(i.src2.value));
    e.L(skip);
    e.ForgetFpcrMode();
  }
};
struct CALL_TRUE_I16
    : Sequence<CALL_TRUE_I16, I<OPCODE_CALL_TRUE, VoidOp, I16Op, SymbolOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    assert_true(i.src2.value->is_guest());
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.Call(i.instr, static_cast<GuestFunction*>(i.src2.value));
    e.L(skip);
    e.ForgetFpcrMode();
  }
};
struct CALL_TRUE_I32
    : Sequence<CALL_TRUE_I32, I<OPCODE_CALL_TRUE, VoidOp, I32Op, SymbolOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    assert_true(i.src2.value->is_guest());
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.Call(i.instr, static_cast<GuestFunction*>(i.src2.value));
    e.L(skip);
    e.ForgetFpcrMode();
  }
};
struct CALL_TRUE_I64
    : Sequence<CALL_TRUE_I64, I<OPCODE_CALL_TRUE, VoidOp, I64Op, SymbolOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    assert_true(i.src2.value->is_guest());
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    e.Call(i.instr, static_cast<GuestFunction*>(i.src2.value));
    e.L(skip);
    e.ForgetFpcrMode();
  }
};
struct CALL_TRUE_F32
    : Sequence<CALL_TRUE_F32, I<OPCODE_CALL_TRUE, VoidOp, F32Op, SymbolOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    assert_always("CALL_TRUE with float condition is not possible");
  }
};
struct CALL_TRUE_F64
    : Sequence<CALL_TRUE_F64, I<OPCODE_CALL_TRUE, VoidOp, F64Op, SymbolOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    assert_always("CALL_TRUE with float condition is not possible");
  }
};
EMITTER_OPCODE_TABLE(OPCODE_CALL_TRUE, CALL_TRUE_I8, CALL_TRUE_I16,
                     CALL_TRUE_I32, CALL_TRUE_I64, CALL_TRUE_F32,
                     CALL_TRUE_F64);

// ============================================================================
// OPCODE_CALL_INDIRECT
// ============================================================================
struct CALL_INDIRECT
    : Sequence<CALL_INDIRECT, I<OPCODE_CALL_INDIRECT, VoidOp, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    if (i.src1.is_constant) [[unlikely]] {
      if (i.src1.constant() == 0) {
        e.nop();
      } else {
        e.mov(e.w16, static_cast<uint32_t>(i.src1.constant()));
        e.CallIndirect(i.instr, 16);
      }
    } else {
      e.CallIndirect(i.instr, i.src1.reg().getIdx());
    }
    e.ForgetFpcrMode();
  }
};
EMITTER_OPCODE_TABLE(OPCODE_CALL_INDIRECT, CALL_INDIRECT);

// ============================================================================
// OPCODE_CALL_INDIRECT_TRUE
// ============================================================================
struct CALL_INDIRECT_TRUE_I8
    : Sequence<CALL_INDIRECT_TRUE_I8,
               I<OPCODE_CALL_INDIRECT_TRUE, VoidOp, I8Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    if (i.src2.is_constant) {
      e.mov(e.w16, static_cast<uint32_t>(i.src2.constant()));
      e.CallIndirect(i.instr, 16);
    } else {
      e.CallIndirect(i.instr, i.src2.reg().getIdx());
    }
    e.L(skip);
  }
};
struct CALL_INDIRECT_TRUE_I16
    : Sequence<CALL_INDIRECT_TRUE_I16,
               I<OPCODE_CALL_INDIRECT_TRUE, VoidOp, I16Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    if (i.src2.is_constant) {
      e.mov(e.w16, static_cast<uint32_t>(i.src2.constant()));
      e.CallIndirect(i.instr, 16);
    } else {
      e.CallIndirect(i.instr, i.src2.reg().getIdx());
    }
    e.L(skip);
  }
};
struct CALL_INDIRECT_TRUE_I32
    : Sequence<CALL_INDIRECT_TRUE_I32,
               I<OPCODE_CALL_INDIRECT_TRUE, VoidOp, I32Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    if (i.src2.is_constant) {
      e.mov(e.w16, static_cast<uint32_t>(i.src2.constant()));
      e.CallIndirect(i.instr, 16);
    } else {
      e.CallIndirect(i.instr, i.src2.reg().getIdx());
    }
    e.L(skip);
  }
};
struct CALL_INDIRECT_TRUE_I64
    : Sequence<CALL_INDIRECT_TRUE_I64,
               I<OPCODE_CALL_INDIRECT_TRUE, VoidOp, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto& skip = e.NewCachedLabel();
    e.cbz(i.src1, skip);
    if (i.src2.is_constant) {
      e.mov(e.w16, static_cast<uint32_t>(i.src2.constant()));
      e.CallIndirect(i.instr, 16);
    } else {
      e.CallIndirect(i.instr, i.src2.reg().getIdx());
    }
    e.L(skip);
  }
};
struct CALL_INDIRECT_TRUE_F32
    : Sequence<CALL_INDIRECT_TRUE_F32,
               I<OPCODE_CALL_INDIRECT_TRUE, VoidOp, F32Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    assert_always("CALL_INDIRECT_TRUE with float condition is not possible");
  }
};
struct CALL_INDIRECT_TRUE_F64
    : Sequence<CALL_INDIRECT_TRUE_F64,
               I<OPCODE_CALL_INDIRECT_TRUE, VoidOp, F64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    assert_always("CALL_INDIRECT_TRUE with float condition is not possible");
  }
};
EMITTER_OPCODE_TABLE(OPCODE_CALL_INDIRECT_TRUE, CALL_INDIRECT_TRUE_I8,
                     CALL_INDIRECT_TRUE_I16, CALL_INDIRECT_TRUE_I32,
                     CALL_INDIRECT_TRUE_I64, CALL_INDIRECT_TRUE_F32,
                     CALL_INDIRECT_TRUE_F64);

// ============================================================================
// OPCODE_CALL_EXTERN
// ============================================================================
struct CALL_EXTERN
    : Sequence<CALL_EXTERN, I<OPCODE_CALL_EXTERN, VoidOp, SymbolOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.CallExtern(i.instr, i.src1.value);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_CALL_EXTERN, CALL_EXTERN);

}  // namespace a64
}  // namespace backend
}  // namespace cpu
}  // namespace xe

/**
 * @file
 * Tests for the lazy guest-CR conditional-branch fusion in the A64 backend.
 *
 * The PPC frontend's UpdateCR emits interleaved COMPARE + STORE_CONTEXT pairs
 * for the lt/gt/eq bytes of a CR field, and guest branches read one byte back
 * and test it. The A64 backend fuses that chain into a single b.<cond> off
 * host NZCV when nothing but context stores separate the producing compares
 * from the branch. These tests replicate the frontend HIR shape and verify
 * branch outcomes for every integer compare, both polarities, each CR slot,
 * and the fallback path when a byte was not fed by a compare.
 */

#include <functional>
#include <memory>

#include "xenia/cpu/testing/util.h"

using namespace xe;
using namespace xe::cpu;
using namespace xe::cpu::hir;
using namespace xe::cpu::testing;
using xe::cpu::ppc::PPCContext;

namespace {

hir::Value* EmitCompare(HIRBuilder& b, Opcode op, hir::Value* lhs,
                        hir::Value* rhs) {
  switch (op) {
    case hir::OPCODE_COMPARE_EQ:
      return b.CompareEQ(lhs, rhs);
    case hir::OPCODE_COMPARE_NE:
      return b.CompareNE(lhs, rhs);
    case hir::OPCODE_COMPARE_SLT:
      return b.CompareSLT(lhs, rhs);
    case hir::OPCODE_COMPARE_SLE:
      return b.CompareSLE(lhs, rhs);
    case hir::OPCODE_COMPARE_SGT:
      return b.CompareSGT(lhs, rhs);
    case hir::OPCODE_COMPARE_SGE:
      return b.CompareSGE(lhs, rhs);
    case hir::OPCODE_COMPARE_ULT:
      return b.CompareULT(lhs, rhs);
    case hir::OPCODE_COMPARE_ULE:
      return b.CompareULE(lhs, rhs);
    case hir::OPCODE_COMPARE_UGT:
      return b.CompareUGT(lhs, rhs);
    case hir::OPCODE_COMPARE_UGE:
      return b.CompareUGE(lhs, rhs);
    default:
      REQUIRE(false);
      return nullptr;
  }
}

// Builds the UpdateCR HIR shape for (r4 OP r5): three compare/store pairs
// writing the cr0 lt/gt/eq bytes, then loads `slot` byte and branches on it.
void BuildCrBranch(HIRBuilder& b, Opcode op, int slot,
                   bool branch_on_true) {
  auto lhs = b.Truncate(LoadGPR(b, 4), INT32_TYPE);
  auto rhs = b.Truncate(LoadGPR(b, 5), INT32_TYPE);

  const size_t cr_base = offsetof(PPCContext, cr0);
  auto v0 = EmitCompare(b, op, lhs, rhs);
  b.StoreContext(cr_base + 0, v0);
  auto v1 = EmitCompare(b, op, lhs, rhs);
  b.StoreContext(cr_base + 1, v1);
  auto v2 = EmitCompare(b, op, lhs, rhs);
  b.StoreContext(cr_base + 2, v2);

  auto cond = b.LoadContext(cr_base + slot, INT8_TYPE);
  auto* jt = b.NewLabel();
  auto* nt = b.NewLabel();
  auto* done = b.NewLabel();
  if (branch_on_true) {
    b.BranchTrue(cond, jt);
  } else {
    b.BranchFalse(cond, jt);
  }
  b.MarkLabel(nt);
  StoreGPR(b, 3, b.LoadConstantUint64(0));
  b.Branch(done);
  b.MarkLabel(jt);
  StoreGPR(b, 3, b.LoadConstantUint64(1));
  b.Branch(done);
  b.MarkLabel(done);
  b.Return();
}

uint64_t RunGenerated(std::function<bool(HIRBuilder&)> generator,
                      std::function<void(PPCContext*)> setup) {
  auto memory = std::make_unique<Memory>();
  memory->Initialize();

  std::unique_ptr<xe::cpu::backend::Backend> backend;
#if XE_ARCH_AMD64
  backend.reset(new xe::cpu::backend::x64::X64Backend());
#elif XE_ARCH_ARM64
  backend.reset(new xe::cpu::backend::a64::A64Backend());
#endif
  REQUIRE(backend);

  auto processor = std::make_unique<Processor>(memory.get(), nullptr);
  processor->Setup(std::move(backend));

  auto module = std::make_unique<TestModule>(
      processor.get(), "Test",
      [](uint32_t address) { return address == 0x80000000; }, generator,
      /*skip_cf_simplification=*/true);
  processor->AddModule(std::move(module));
  processor->backend()->CommitExecutableRange(0x80000000, 0x80010000);

  auto fn = processor->ResolveFunction(0x80000000);
  REQUIRE(fn != nullptr);

  const uint32_t stack_size = 64 * 1024;
  const uint32_t stack_address = memory->SystemHeapAlloc(stack_size);
  auto thread_state = std::make_unique<ThreadState>(
      processor.get(), 0x100, stack_address + stack_size);
  auto ctx = thread_state->context();
  ctx->lr = 0xBCBCBCBC;
  ctx->r[3] = 99;
  setup(ctx);
  fn->Call(thread_state.get(), uint32_t(ctx->lr));
  memory->SystemHeapFree(stack_address);
  return ctx->r[3];
}

}  // namespace

// (r4=1, r5=2): every stored byte holds the same synthetic predicate result,
// so loading any of the three slots must branch identically. The per-slot
// loop exercises walking over different intervening store patterns.
TEST_CASE("CR_BRANCH_FUSION_ALL_COMPARES", "[a64][cr]") {
  struct Case {
    Opcode op;
    bool pred_true;  // expected result of op(1, 2)
  };
  const Case cases[] = {
      {hir::OPCODE_COMPARE_EQ, false}, {hir::OPCODE_COMPARE_NE, true},
      {hir::OPCODE_COMPARE_SLT, true}, {hir::OPCODE_COMPARE_SLE, true},
      {hir::OPCODE_COMPARE_SGT, false},
      {hir::OPCODE_COMPARE_SGE, false},
      {hir::OPCODE_COMPARE_ULT, true}, {hir::OPCODE_COMPARE_ULE, true},
      {hir::OPCODE_COMPARE_UGT, false},
      {hir::OPCODE_COMPARE_UGE, false},
  };

  for (const auto& c : cases) {
    for (int slot = 0; slot < 3; ++slot) {
      for (bool on_true : {true, false}) {
        DYNAMIC_SECTION(c.op << "_slot" << slot << "_"
                             << (on_true ? "true" : "false")) {
          const uint64_t r3 = RunGenerated(
              [&](HIRBuilder& b) {
                BuildCrBranch(b, c.op, slot, on_true);
                return true;
              },
              [](PPCContext* ctx) {
                ctx->r[4] = 1;
                ctx->r[5] = 2;
              });
          const bool expected_taken = on_true ? c.pred_true : !c.pred_true;
          REQUIRE(r3 == (expected_taken ? 1 : 0));
        }
      }
    }
  }
}

// Signed vs unsigned distinction through the fused branch: -1 as unsigned is
// huge, so ULT(-1 < 2) is true while SLT is also true; UGT is false while SGT
// is false. Use values where signed and unsigned disagree: r4=0xFFFFFFFF.
TEST_CASE("CR_BRANCH_FUSION_SIGNEDNESS", "[a64][cr]") {
  struct Case {
    Opcode op;
    bool pred_true;  // result of op(0xFFFFFFFF, 2)
  };
  const Case cases[] = {
      {hir::OPCODE_COMPARE_SLT, true},   // -1 < 2 signed
      {hir::OPCODE_COMPARE_SGT, false},  // -1 > 2 signed: no
      {hir::OPCODE_COMPARE_ULT, false},  // 4294967295 < 2 unsigned: no
      {hir::OPCODE_COMPARE_UGT, true},   // 4294967295 > 2 unsigned: yes
  };

  for (const auto& c : cases) {
    DYNAMIC_SECTION(c.op << "_eq_slot_branch_true") {
      const uint64_t r3 = RunGenerated(
          [&](HIRBuilder& b) {
            BuildCrBranch(b, c.op, 2, true);
            return true;
          },
          [](PPCContext* ctx) {
            ctx->r[4] = 0xFFFFFFFF;
            ctx->r[5] = 2;
          });
      REQUIRE(r3 == (c.pred_true ? 1 : 0));
    }
  }
}

// Byte fed by a constant store rather than a compare: fusion must not fire
// and the plain cbz/cbnz fallback must produce the right answer.
TEST_CASE("CR_BRANCH_FUSION_FALLBACK_NON_COMPARE_FEED", "[a64][cr]") {
  const uint64_t r3 = RunGenerated(
      [&](HIRBuilder& b) {
        const size_t cr_base = offsetof(PPCContext, cr0);
        b.StoreContext(cr_base + 2, b.LoadConstantInt8(0));
        auto cond = b.LoadContext(cr_base + 2, INT8_TYPE);
        auto* jt = b.NewLabel();
        auto* nt = b.NewLabel();
        auto* done = b.NewLabel();
        b.BranchTrue(cond, jt);
        b.MarkLabel(nt);
        StoreGPR(b, 3, b.LoadConstantUint64(7));
        b.Branch(done);
        b.MarkLabel(jt);
        StoreGPR(b, 3, b.LoadConstantUint64(8));
        b.Branch(done);
        b.MarkLabel(done);
        b.Return();
        return true;
      },
      [](PPCContext*) {});
  REQUIRE(r3 == 7);  // zero byte -> BranchTrue not taken
}



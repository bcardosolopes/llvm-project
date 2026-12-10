//===- PostConversionFixups.cpp - LLVM dialect fixups after CIR lowering --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Rewrites that the direct lowering does on the LLVM dialect after the
// conversion, before the LLVM IR translation, so that every consumer of the
// lowered module sees them: the translation, and tools that keep the module in
// MLIR. They used to run on the translated LLVM IR; the LLVM IR they make is
// the same.
//
// The rewrites reason about LLVM IR instructions. An op that the translation
// folds into a constant (a constant, a symbol's address, or arithmetic on
// constants that IRBuilder folds) is no instruction, and a debug intrinsic op
// becomes a debug record, which is no instruction either.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/LowerToLLVM.h"

#include "mlir/Analysis/Liveness.h"
#include "mlir/Analysis/TopologicalSortUtils.h"
#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Dominance.h"
#include "mlir/IR/IRMapping.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"

#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/APSInt.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/MD5.h"

#include <climits>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

using namespace mlir;

namespace {
namespace LLVM = mlir::LLVM;

constexpr llvm::StringLiteral kEndCatchCleanupAttr =
    "cir.func_has_end_catch_normal_cleanup";
/// Marks a function the rewrites changed: the translation then gives the LLVM
/// IR the names, use-list order and intrinsic declarations of the rewrites as
/// LLVM IR made them. The translation amends a function's attributes in name
/// order; this name sorts where kEndCatchCleanupAttr did, where LLVM IR did
/// the __cxa_end_catch rewrite.
constexpr llvm::StringLiteral kRewritesAttr = "cir.func_llvm_rewrites";

/// Names are recorded as [phase, key, key, name]. Phase 0 is a rewrite LLVM
/// IR did while translating an op, the anchor (`cir.llvm_anchor`): the keys
/// are the anchor's id and the order within the rewrite. Phase 2 is a rewrite
/// LLVM IR did after translating the function: the first key is the order.
enum class RewritePhase : int64_t { AtAnchor = 0, AfterFunction = 2 };

mlir::ArrayAttr nameRecord(Builder &builder, RewritePhase phase, int64_t key1,
                           int64_t key2, llvm::StringRef name) {
  return builder.getArrayAttr(
      {builder.getI64IntegerAttr(static_cast<int64_t>(phase)),
       builder.getI64IntegerAttr(key1), builder.getI64IntegerAttr(key2),
       builder.getStringAttr(name)});
}

/// Records, for the ops a rewrite done at an anchor op's translation makes,
/// the anchor and their order (`cir.llvm_after`): LLVM IR made them at that
/// time, wherever they stand in the block. The anchor carries its id in an
/// attribute named for the one LLVM IR's rewrite ran at, with `_anchor`
/// added, so that the translation reaches it at the same point among the
/// op's attributes, which it amends in name order.
struct AnchoredRewrites {
  explicit AnchoredRewrites(llvm::StringRef anchorAttr)
      : anchorAttr(anchorAttr) {}

  int64_t anchor(Operation *op) {
    int64_t id = nextId++;
    Builder builder(op->getContext());
    op->setAttr(anchorAttr, builder.getI64IntegerAttr(id));
    return id;
  }
  void made(Operation *op, int64_t id, int64_t order) {
    Builder builder(op->getContext());
    op->setAttr("cir.llvm_after",
                builder.getArrayAttr({builder.getI64IntegerAttr(id),
                                      builder.getI64IntegerAttr(order)}));
  }
  void name(Operation *op, int64_t id, int64_t order, llvm::StringRef name) {
    Builder builder(op->getContext());
    op->setAttr("cir.llvm_value_name",
                nameRecord(builder, RewritePhase::AtAnchor, id, order, name));
  }
  std::string anchorAttr;
  int64_t nextId = 0;
};

/// The names the rewrites give blocks and values, in the order they give them:
/// LLVM IR makes a name unique within its function as it is set, so the
/// translation sets them in this order (the CIR translation interface, at
/// kRewritesAttr).
struct LocalNames : public OpBuilder::Listener {
  /// The order the rewrites create ops in, which is the order LLVM IR created
  /// the instructions in and so the order their uses join use lists: the
  /// translation puts the uses of these ops first in each list, the latest
  /// first (`cir.llvm_order`).
  void notifyOperationInserted(Operation *op, OpBuilder::InsertPoint) override {
    created[op] = next++;
  }

  void nameBlock(Block *block, llvm::StringRef name) {
    blocks[block] = {next++, name.str()};
  }
  void nameValue(Operation *op, llvm::StringRef name) {
    values[op] = {next++, name.str()};
  }
  void nameArgument(Block *block, unsigned index, llvm::StringRef name) {
    arguments[block] = {next++, index, name.str()};
  }
  std::string blockName(Block *block) const {
    auto it = blocks.find(block);
    return it == blocks.end() ? std::string() : it->second.second;
  }
  /// Erases an op a rewrite replaced, and the records that would outlive it.
  void erase(Operation *op) {
    created.erase(op);
    values.erase(op);
    op->erase();
  }

  /// Records the names on the ops of `func` for the translation to set.
  void attach(LLVM::LLVMFuncOp func) {
    if (next == 0)
      return;
    Builder builder(func.getContext());
    // A clone is a new instruction made after the function: it has no name
    // and no anchor of its own.
    for (auto &[op, order] : created) {
      op->removeAttr("cir.virtual.typeid_anchor");
      op->removeAttr("cir.llvm_after");
      op->removeAttr("cir.llvm_value_name");
    }
    for (auto &[block, entry] : blocks)
      block->getTerminator()->setAttr("cir.llvm_block_name",
                                      nameRecord(builder,
                                                 RewritePhase::AfterFunction,
                                                 entry.first, 0, entry.second));
    for (auto &[op, entry] : values)
      op->setAttr("cir.llvm_value_name",
                  nameRecord(builder, RewritePhase::AfterFunction, entry.first,
                             0, entry.second));
    for (auto &[block, entry] : arguments)
      block->getTerminator()->setAttr(
          "cir.llvm_arg_name",
          nameRecord(builder, RewritePhase::AfterFunction, std::get<0>(entry),
                     std::get<1>(entry), std::get<2>(entry)));
    // The translation declares an intrinsic where it first translates a call
    // of it. LLVM IR declared one at its first call the translation made, so
    // the translation's other calls of an intrinsic a rewrite calls say where
    // that was (`cir.llvm_decl_probe`).
    auto intrinsicOf = [](Operation *op) -> std::string {
      if (auto call = dyn_cast<LLVM::CallIntrinsicOp>(op))
        return call.getIntrin().str();
      llvm::StringRef name = op->getName().getStringRef();
      return name.starts_with("llvm.intr.") ? name.str() : std::string();
    };
    llvm::StringSet<> rewriteIntrinsics;
    func.walk([&](Operation *op) {
      if (auto it = created.find(op); it != created.end()) {
        op->setAttr("cir.llvm_order", builder.getI64IntegerAttr(it->second));
        if (std::string intrinsic = intrinsicOf(op); !intrinsic.empty())
          rewriteIntrinsics.insert(intrinsic);
      }
    });
    func.walk([&](Operation *op) {
      if (!created.count(op))
        if (std::string intrinsic = intrinsicOf(op);
            !intrinsic.empty() && rewriteIntrinsics.contains(intrinsic))
          op->setAttr("cir.llvm_decl_probe", builder.getUnitAttr());
    });
    func->setAttr(kRewritesAttr, builder.getUnitAttr());
  }

  unsigned next = 0;
  llvm::DenseMap<Operation *, unsigned> created;
  llvm::DenseMap<Block *, std::pair<unsigned, std::string>> blocks;
  llvm::DenseMap<Operation *, std::pair<unsigned, std::string>> values;
  llvm::DenseMap<Block *, std::tuple<unsigned, unsigned, std::string>>
      arguments;
};

/// Whether the translation makes `op` a constant rather than an instruction:
/// a constant, a symbol's address, or an op IRBuilder's constant folder folds
/// because every operand is such a constant.
bool foldsToConstant(Operation *op) {
  if (isa<LLVM::ConstantOp, LLVM::AddressOfOp, LLVM::ZeroOp, LLVM::UndefOp,
          LLVM::PoisonOp, LLVM::DSOLocalEquivalentOp, LLVM::BlockAddressOp,
          LLVM::NoneTokenOp>(op))
    return true;
  if (!isa<LLVM::GEPOp, LLVM::BitcastOp, LLVM::AddrSpaceCastOp,
           LLVM::PtrToIntOp, LLVM::IntToPtrOp, LLVM::TruncOp, LLVM::ZExtOp,
           LLVM::SExtOp, LLVM::FPExtOp, LLVM::FPTruncOp, LLVM::SIToFPOp,
           LLVM::UIToFPOp, LLVM::FPToSIOp, LLVM::FPToUIOp, LLVM::AddOp,
           LLVM::SubOp, LLVM::MulOp, LLVM::UDivOp, LLVM::SDivOp, LLVM::URemOp,
           LLVM::SRemOp, LLVM::AndOp, LLVM::OrOp, LLVM::XOrOp, LLVM::ShlOp,
           LLVM::LShrOp, LLVM::AShrOp, LLVM::FAddOp, LLVM::FSubOp, LLVM::FMulOp,
           LLVM::FDivOp, LLVM::FRemOp, LLVM::FNegOp, LLVM::ICmpOp, LLVM::FCmpOp,
           LLVM::SelectOp, LLVM::ExtractValueOp, LLVM::InsertValueOp,
           LLVM::ExtractElementOp, LLVM::InsertElementOp,
           LLVM::ShuffleVectorOp>(op))
    return false;
  for (Value operand : op->getOperands()) {
    Operation *def = operand.getDefiningOp();
    if (!def || !foldsToConstant(def))
      return false;
  }
  return true;
}

/// Whether `op` is a cast to its operand's own type, which IRBuilder does not
/// emit: its result is its operand.
bool isNoOpCast(Operation *op) {
  return isa<LLVM::BitcastOp, LLVM::AddrSpaceCastOp>(op) &&
         op->getOperand(0).getType() == op->getResult(0).getType();
}

/// The value `value` is in LLVM IR, through casts IRBuilder does not emit.
Value underlying(Value value) {
  while (Operation *def = value.getDefiningOp()) {
    if (!isNoOpCast(def))
      break;
    value = def->getOperand(0);
  }
  return value;
}

/// The users of `value` in LLVM IR, through casts IRBuilder does not emit;
/// `casts` collects those casts.
SmallVector<Operation *>
usersOf(Value value, SmallVectorImpl<Operation *> *casts = nullptr) {
  SmallVector<Operation *> users;
  for (Operation *user : value.getUsers()) {
    if (isNoOpCast(user)) {
      if (casts)
        casts->push_back(user);
      llvm::append_range(users, usersOf(user->getResult(0), casts));
      continue;
    }
    users.push_back(user);
  }
  return users;
}

bool isDebugRecord(Operation *op) {
  return isa<LLVM::DbgDeclareOp, LLVM::DbgValueOp, LLVM::DbgLabelOp>(op);
}

/// Whether `op` becomes an LLVM IR instruction.
bool isInstruction(Operation *op) {
  return !foldsToConstant(op) && !isDebugRecord(op) && !isNoOpCast(op);
}

/// Whether a block has phis in LLVM IR: block arguments, except the entry
/// block's, which are the function's arguments.
bool hasPhis(Block *block) {
  return !block->isEntryBlock() && block->getNumArguments() != 0;
}

/// The function `op` calls directly, if any.
/// The symbol tables of the rewrite running on this thread, if it keeps
/// them (SymbolCacheScope): a lookup through the module scans every symbol.
thread_local SymbolTableCollection *activeSymbols = nullptr;

/// Keeps symbol tables for calledFunction while a rewrite runs. The rewrite
/// must not look up a function it made or erased in that time.
struct SymbolCacheScope {
  SymbolCacheScope() : previous(activeSymbols) { activeSymbols = &symbols; }
  ~SymbolCacheScope() { activeSymbols = previous; }
  SymbolTableCollection symbols;
  SymbolTableCollection *previous;
};

FlatSymbolRefAttr calleeOf(Operation *op) {
  if (auto call = dyn_cast<LLVM::CallOp>(op))
    return call.getCalleeAttr();
  if (auto invoke = dyn_cast<LLVM::InvokeOp>(op))
    return invoke.getCalleeAttr();
  return {};
}

LLVM::LLVMFuncOp calledFunction(Operation *op) {
  FlatSymbolRefAttr callee = calleeOf(op);
  if (!callee)
    return {};
  if (activeSymbols)
    return activeSymbols->lookupNearestSymbolFrom<LLVM::LLVMFuncOp>(op, callee);
  return dyn_cast_or_null<LLVM::LLVMFuncOp>(
      SymbolTable::lookupNearestSymbolFrom(op, callee));
}

bool hasNoUnwind(LLVM::LLVMFuncOp func) {
  if (func.getNoUnwind())
    return true;
  if (ArrayAttr passthrough = func.getPassthroughAttr())
    for (Attribute entry : passthrough)
      if (auto name = dyn_cast<StringAttr>(entry);
          name && name.getValue() == "nounwind")
        return true;
  return false;
}

/// Whether `op` is a call LLVM IR's CallBase::doesNotThrow says cannot throw.
/// Intrinsics, inline asm and anything else that is not a call cannot.
bool doesNotThrow(Operation *op) {
  if (auto call = dyn_cast<LLVM::CallOp>(op)) {
    if (call.getNoUnwind())
      return true;
    if (LLVM::LLVMFuncOp callee = calledFunction(op))
      return hasNoUnwind(callee);
    return false;
  }
  if (auto invoke = dyn_cast<LLVM::InvokeOp>(op)) {
    if (LLVM::LLVMFuncOp callee = calledFunction(op))
      return hasNoUnwind(callee);
    return false;
  }
  return true;
}

/// Whether `op` is a call, as LLVM IR's CallBase counts calls.
bool isCall(Operation *op) {
  return isa<LLVM::CallOp, LLVM::InvokeOp, LLVM::CallIntrinsicOp,
             LLVM::InlineAsmOp>(op) ||
         op->getName().getStringRef().starts_with("llvm.intr.");
}

bool isCallTo(Operation *op, llvm::StringRef name) {
  FlatSymbolRefAttr callee = calleeOf(op);
  return callee && callee.getValue() == name;
}

/// The single successor of an unconditional branch, or null.
Block *unconditionalSuccessor(Operation *terminator) {
  if (auto br = dyn_cast<LLVM::BrOp>(terminator))
    return br.getDest();
  return nullptr;
}

/// The instructions of `block` before its terminator.
SmallVector<Operation *> instructionsOf(Block *block) {
  SmallVector<Operation *> insts;
  for (Operation &op : block->without_terminator())
    if (isInstruction(&op))
      insts.push_back(&op);
  return insts;
}

/// Clones, before `op`'s clone, the ops that fold to constants that `op` uses
/// and `mapping` does not map: in LLVM IR they are constants, usable anywhere,
/// but in MLIR they are values of the block that defines them.
void materializeConstantOperands(OpBuilder &builder, Operation *op,
                                 IRMapping &mapping) {
  for (Value operand : op->getOperands()) {
    if (mapping.contains(operand))
      continue;
    Operation *def = operand.getDefiningOp();
    if (!def || !foldsToConstant(def))
      continue;
    materializeConstantOperands(builder, def, mapping);
    builder.clone(*def, mapping);
  }
}

/// Clones `op` at the builder's insertion point, mapping operands through
/// `mapping`.
Operation *cloneOp(OpBuilder &builder, Operation &op, IRMapping &mapping) {
  materializeConstantOperands(builder, &op, mapping);
  return builder.clone(op, mapping);
}

/// Clones `ops`, in order, at the builder's insertion point, mapping operands
/// through `mapping`. Debug records are not cloned (Instruction::clone does
/// not copy them).
void cloneOps(OpBuilder &builder, ArrayRef<Operation *> ops,
              IRMapping &mapping) {
  for (Operation *op : ops)
    if (!isDebugRecord(op))
      cloneOp(builder, *op, mapping);
}

/// The ops of `block` before its terminator, constants included.
SmallVector<Operation *> opsOf(Block *block) {
  SmallVector<Operation *> ops;
  for (Operation &op : block->without_terminator())
    ops.push_back(&op);
  return ops;
}

/// Follows unconditional branches through blocks that hold no instruction
/// and returns the first block that holds one.
Block *skipEmptyCleanupBlocks(Block *block) {
  llvm::SmallPtrSet<Block *, 8> visited;
  while (block && visited.insert(block).second) {
    if (hasPhis(block))
      return nullptr;
    if (!instructionsOf(block).empty())
      return block;
    block = unconditionalSuccessor(block->getTerminator());
    if (!block)
      return nullptr;
  }
  return nullptr;
}

/// Collects the blocks from `start` along unconditional branches to a return,
/// if every call in them cannot throw and they hold an instruction.
bool collectLinearCleanupChain(Block *start, SmallVectorImpl<Block *> &blocks) {
  llvm::SmallPtrSet<Block *, 8> visited;
  bool hasCleanupInsts = false;
  Block *block = start;
  while (block && visited.insert(block).second) {
    if (hasPhis(block))
      return false;
    blocks.push_back(block);
    for (Operation *op : instructionsOf(block)) {
      hasCleanupInsts = true;
      if (isCall(op) && !doesNotThrow(op))
        return false;
    }
    Operation *terminator = block->getTerminator();
    if (isa<LLVM::ReturnOp>(terminator))
      return hasCleanupInsts;
    block = unconditionalSuccessor(terminator);
    if (!block)
      return false;
  }
  return false;
}

bool isNormalCoroEnd(Operation &op) {
  auto coroEnd = dyn_cast<LLVM::CoroEndOp>(op);
  if (!coroEnd)
    return false;
  auto unwind = coroEnd->getOperand(1).getDefiningOp<LLVM::ConstantOp>();
  if (!unwind)
    return false;
  auto value = dyn_cast<IntegerAttr>(unwind.getValue());
  return value && value.getValue().isZero();
}

/// Whether `func` is a coroutine: it calls llvm.coro.begin.
bool isCoroutine(LLVM::LLVMFuncOp func) {
  return func.walk([](LLVM::CoroBeginOp) { return WalkResult::interrupt(); })
      .wasInterrupted();
}

/// Whether `block` returns, or branches to a block that returns, as when a
/// coroutine shares its return with get_return_object_on_allocation_failure().
bool reachesReturn(Block *block) {
  if (isa<LLVM::ReturnOp>(block->getTerminator()))
    return true;
  Block *next = unconditionalSuccessor(block->getTerminator());
  return next && !hasPhis(next) && isa<LLVM::ReturnOp>(next->getTerminator());
}

/// The one llvm.coro.end(..., false) of `func` in a block that reaches the
/// return.
Operation *findNormalCoroutineEnd(LLVM::LLVMFuncOp func) {
  Operation *coroEnd = nullptr;
  for (Block &block : func.getBody()) {
    if (hasPhis(&block) || !reachesReturn(&block))
      continue;
    for (Operation &op : block.without_terminator()) {
      if (!isNormalCoroEnd(op))
        continue;
      if (coroEnd)
        return nullptr;
      coroEnd = &op;
    }
  }
  return coroEnd;
}

/// The predecessors of `block` in LLVM IR's order: the most recent use first.
SmallVector<Block *> predecessorsOf(Block *block) {
  SmallVector<Block *> preds;
  for (Block *pred : block->getPredecessors())
    preds.push_back(pred);
  return preds;
}

bool collectLinearCleanupChainToTarget(Block *start, Block *target,
                                       SmallVectorImpl<Block *> &blocks) {
  llvm::SmallPtrSet<Block *, 8> visited;
  bool hasCleanupInsts = false;
  Block *block = start;
  while (block && block != target && visited.insert(block).second) {
    if (hasPhis(block))
      return false;
    blocks.push_back(block);
    for (Operation *op : instructionsOf(block)) {
      hasCleanupInsts = true;
      if (isCall(op) && !doesNotThrow(op))
        return false;
    }
    block = unconditionalSuccessor(block->getTerminator());
    if (!block)
      return false;
  }
  return block == target && hasCleanupInsts;
}

bool collectCoroutineEndCleanupChain(Block *coroEndBlock,
                                     SmallVectorImpl<Block *> &blocks) {
  bool found = false;
  for (Block *pred : predecessorsOf(coroEndBlock)) {
    SmallVector<Block *, 4> predBlocks;
    if (!collectLinearCleanupChainToTarget(pred, coroEndBlock, predBlocks))
      continue;
    if (found)
      return false;
    blocks.assign(predBlocks.begin(), predBlocks.end());
    found = true;
  }
  return found;
}

/// The ops of `block` before its terminator, if it has no phis, holds an
/// instruction and every call in it cannot throw.
bool collectCleanupBlockOps(Block *block, SmallVectorImpl<Operation *> &ops) {
  if (!block || hasPhis(block))
    return false;
  bool hasCleanupInsts = false;
  for (Operation &op : block->without_terminator()) {
    if (isInstruction(&op)) {
      hasCleanupInsts = true;
      if (isCall(&op) && !doesNotThrow(&op))
        return false;
    }
    ops.push_back(&op);
  }
  return hasCleanupInsts;
}

bool hasCoroFreeCall(ArrayRef<Operation *> ops) {
  return llvm::any_of(ops,
                      [](Operation *op) { return isa<LLVM::CoroFreeOp>(op); });
}

/// The single-entry, single-exit region entered at `entry` whose only exit
/// edge goes to `exit`, entry first, in the order LLVM IR's walk visits it.
bool collectSingleExitCleanupRegion(Block *entry, Block *exit,
                                    SmallVectorImpl<Block *> &blocks) {
  if (entry == exit)
    return false;
  llvm::SmallPtrSet<Block *, 8> inRegion;
  SmallVector<Block *, 8> worklist{entry};
  inRegion.insert(entry);
  constexpr unsigned kMaxRegionBlocks = 64;
  while (!worklist.empty()) {
    Block *block = worklist.pop_back_val();
    blocks.push_back(block);
    if (blocks.size() > kMaxRegionBlocks)
      return false;
    if (hasPhis(block))
      return false;
    Operation *terminator = block->getTerminator();
    if (!isa<LLVM::BrOp, LLVM::CondBrOp, LLVM::UnreachableOp>(terminator))
      return false;
    for (Operation *op : instructionsOf(block))
      if (isCall(op) && !doesNotThrow(op))
        return false;
    for (Block *succ : terminator->getSuccessors()) {
      if (succ == exit)
        continue;
      if (succ == entry)
        return false;
      if (inRegion.insert(succ).second)
        worklist.push_back(succ);
    }
  }
  return !blocks.empty();
}

struct GuardedCoroutineCleanup {
  Block *guardBlock = nullptr;
  LLVM::CondBrOp guardBr;
  Block *deleteBlock = nullptr;
  SmallVector<Operation *, 8> guardOps;
  SmallVector<Block *, 4> deleteRegionBlocks;
};

bool collectGuardedCoroutineEndCleanup(Block *coroEndBlock,
                                       GuardedCoroutineCleanup &pattern) {
  bool found = false;
  for (Block *pred : predecessorsOf(coroEndBlock)) {
    auto guardBr = dyn_cast<LLVM::CondBrOp>(pred->getTerminator());
    if (!guardBr || hasPhis(pred))
      continue;
    Block *deleteBlock = nullptr;
    if (guardBr.getTrueDest() == coroEndBlock)
      deleteBlock = guardBr.getFalseDest();
    else if (guardBr.getFalseDest() == coroEndBlock)
      deleteBlock = guardBr.getTrueDest();
    else
      continue;
    GuardedCoroutineCleanup candidate;
    candidate.guardBlock = pred;
    candidate.guardBr = guardBr;
    candidate.deleteBlock = deleteBlock;
    if (!collectCleanupBlockOps(pred, candidate.guardOps) ||
        !hasCoroFreeCall(candidate.guardOps) ||
        !collectSingleExitCleanupRegion(deleteBlock, coroEndBlock,
                                        candidate.deleteRegionBlocks))
      continue;
    if (found)
      return false;
    pattern = std::move(candidate);
    found = true;
  }
  return found;
}

/// Makes the blocks a rewrite adds, before `before`, and the branches to the
/// block that resumes, which takes the landing pad's value as a phi. The phi's
/// incoming edges follow LLVM IR's use-list order, most recent edge first.
class CleanupBuilder {
public:
  CleanupBuilder(Region &region, Block *before, Location loc, LocalNames &names)
      : region(region), before(before), builder(loc.getContext(), &names),
        loc(loc), names(names) {}

  Block *createBlock(llvm::StringRef name) {
    auto *block = new Block();
    region.getBlocks().insert(before->getIterator(), block);
    names.nameBlock(block, name);
    return block;
  }

  LLVM::LLVMStructType landingPadType() {
    MLIRContext *context = builder.getContext();
    return LLVM::LLVMStructType::getLiteral(
        context,
        {LLVM::LLVMPointerType::get(context), IntegerType::get(context, 32)});
  }

  /// Records a branch edge to `resume`, in the order edges are made.
  void noteResumeEdge(Operation *branch, unsigned successor) {
    resumeEdges.push_back({branch, successor});
  }

  /// Gives each recorded edge its phi position: LLVM IR adds incoming values
  /// by walking the block's predecessors, most recent edge first, once per
  /// predecessor block.
  void setResumePhiPositions() {
    llvm::SmallPtrSet<Block *, 8> seen;
    int32_t position = 0;
    for (auto [branch, successor] : llvm::reverse(resumeEdges)) {
      if (!seen.insert(branch->getBlock()).second)
        continue;
      SmallVector<int32_t> positions(branch->getNumSuccessors(), -1);
      if (auto existing = branch->getAttrOfType<DenseI32ArrayAttr>(
              LLVM::LLVMDialect::getPhiPositionsAttrName()))
        llvm::copy(existing.asArrayRef(), positions.begin());
      positions[successor] = position++;
      branch->setAttr(LLVM::LLVMDialect::getPhiPositionsAttrName(),
                      DenseI32ArrayAttr::get(builder.getContext(), positions));
    }
  }

  Region &region;
  Block *before;
  OpBuilder builder;
  Location loc;
  LocalNames &names;
  SmallVector<std::pair<Operation *, unsigned>> resumeEdges;
};

/// Clones the region `blocks` (entry first) before `cb.before`, preserving its
/// branches, with its exit edge to `exit` redirected to `newExit`, which, if it
/// is `resume`, takes `landingPad` as its argument. Returns the entry's clone.
Block *cloneCleanupRegion(CleanupBuilder &cb, ArrayRef<Block *> blocks,
                          Block *exit, Block *newExit, Block *resume,
                          Value landingPad, IRMapping &mapping) {
  for (Block *block : blocks)
    mapping.map(block,
                cb.createBlock(cb.names.blockName(block) + ".endcatch.coro"));
  for (Block *block : blocks) {
    auto *clone = mapping.lookup(block);
    cb.builder.setInsertionPointToEnd(clone);
    for (Operation &op : *block) {
      if (isDebugRecord(&op))
        continue;
      Operation *cloned = cloneOp(cb.builder, op, mapping);
      if (!cloned->hasTrait<OpTrait::IsTerminator>())
        continue;
      for (unsigned i = 0, e = cloned->getNumSuccessors(); i != e; ++i) {
        if (op.getSuccessor(i) != exit)
          continue;
        cloned->setSuccessor(newExit, i);
        if (newExit == resume) {
          cast<BranchOpInterface>(cloned).getSuccessorOperands(i).append(
              landingPad);
          cb.noteResumeEdge(cloned, i);
        }
      }
    }
  }
  return mapping.lookup(blocks.front());
}

Value createConstantI1(OpBuilder &builder, Location loc, bool value) {
  return LLVM::ConstantOp::create(builder, loc, builder.getI1Type(),
                                  builder.getBoolAttr(value));
}

/// Coroutines can exit a catch handler into final_suspend: classic codegen
/// makes a landing pad that calls llvm.coro.end(..., true) and resumes,
/// running the coroutine's frame cleanup in the ramp. Rebuilds that path from
/// the shared normal coro.end block.
Block *createCoroutineCleanupLandingPad(Block *normalDest, Operation *coroEnd,
                                        Location loc, LocalNames &names) {
  Block *coroEndBlock = coroEnd->getBlock();
  if (hasPhis(coroEndBlock))
    return nullptr;
  for (Operation &op : *coroEndBlock) {
    if (&op == coroEnd)
      break;
    if (isInstruction(&op) && isCall(&op) && !doesNotThrow(&op))
      return nullptr;
  }

  CleanupBuilder cb(*normalDest->getParent(), normalDest, loc, names);
  OpBuilder &builder = cb.builder;
  Block *unwindBlock = cb.createBlock("lpad.endcatch.coro");
  Block *cleanupCont = cb.createBlock("cleanup.cont.endcatch.coro");
  Block *resume = cb.createBlock("eh.resume.endcatch.coro");
  LLVM::LLVMStructType landingPadType = cb.landingPadType();

  builder.setInsertionPointToEnd(unwindBlock);
  auto landingPad = LLVM::LandingpadOp::create(builder, loc, landingPadType,
                                               /*cleanup=*/true, ValueRange{});
  {
    IRMapping mapping;
    mapping.map(coroEnd->getOperand(1), createConstantI1(builder, loc, true));
    cloneOp(builder, *coroEnd, mapping);
  }
  auto inRamp = LLVM::CallIntrinsicOp::create(
      builder, loc, builder.getI1Type(),
      builder.getStringAttr("llvm.coro.is_in_ramp"), ValueRange{});
  names.nameValue(inRamp, "InRamp");
  auto unwindBr =
      LLVM::CondBrOp::create(builder, loc, inRamp.getResult(0), cleanupCont,
                             ValueRange{}, resume, ValueRange{landingPad});
  cb.noteResumeEdge(unwindBr, 1);

  SmallVector<Operation *, 8> cleanupOps;
  bool cleanupHasInsts = false;
  GuardedCoroutineCleanup guarded;
  bool hasGuardedCleanup =
      collectGuardedCoroutineEndCleanup(coroEndBlock, guarded);
  for (Operation &op : *coroEndBlock) {
    if (&op == coroEnd)
      break;
    cleanupOps.push_back(&op);
    cleanupHasInsts |= isInstruction(&op);
  }
  if (!hasGuardedCleanup && !cleanupHasInsts) {
    SmallVector<Block *, 4> chain;
    if (collectCoroutineEndCleanupChain(coroEndBlock, chain)) {
      cleanupOps.clear();
      for (Block *block : chain)
        llvm::append_range(cleanupOps, opsOf(block));
      cleanupHasInsts = true;
    }
  }

  Block *cleanupTail = nullptr;
  Block *cleanupTailDest = resume;
  if (hasGuardedCleanup && cleanupHasInsts) {
    cleanupTail = cb.createBlock("cleanup.tail.endcatch.coro");
    cleanupTailDest = cleanupTail;
  }

  if (hasGuardedCleanup) {
    IRMapping mapping;
    builder.setInsertionPointToEnd(cleanupCont);
    cloneOps(builder, guarded.guardOps, mapping);
    Block *deleteClone =
        cloneCleanupRegion(cb, guarded.deleteRegionBlocks, coroEndBlock,
                           cleanupTailDest, resume, landingPad, mapping);
    Value cond = mapping.lookupOrDefault(guarded.guardBr.getCondition());
    Block *succ0 = guarded.guardBr.getTrueDest() == guarded.deleteBlock
                       ? deleteClone
                       : cleanupTailDest;
    Block *succ1 = guarded.guardBr.getFalseDest() == guarded.deleteBlock
                       ? deleteClone
                       : cleanupTailDest;
    builder.setInsertionPointToEnd(cleanupCont);
    SmallVector<Value, 1> operands0, operands1;
    if (succ0 == resume)
      operands0.push_back(landingPad);
    if (succ1 == resume)
      operands1.push_back(landingPad);
    auto guardBr = LLVM::CondBrOp::create(builder, loc, cond, succ0, operands0,
                                          succ1, operands1);
    if (succ0 == resume)
      cb.noteResumeEdge(guardBr, 0);
    if (succ1 == resume)
      cb.noteResumeEdge(guardBr, 1);
  } else {
    IRMapping mapping;
    builder.setInsertionPointToEnd(cleanupCont);
    cloneOps(builder, cleanupOps, mapping);
    auto br = LLVM::BrOp::create(builder, loc, ValueRange{landingPad}, resume);
    cb.noteResumeEdge(br, 0);
  }

  if (cleanupTail) {
    IRMapping mapping;
    builder.setInsertionPointToEnd(cleanupTail);
    cloneOps(builder, cleanupOps, mapping);
    auto br = LLVM::BrOp::create(builder, loc, ValueRange{landingPad}, resume);
    cb.noteResumeEdge(br, 0);
  }

  Value phi = resume->addArgument(landingPadType, loc);
  names.nameArgument(resume, 0, "lpad.val");
  builder.setInsertionPointToEnd(resume);
  LLVM::ResumeOp::create(builder, loc, phi);
  cb.setResumePhiPositions();
  return unwindBlock;
}

/// The next op after `op` in its block that becomes an instruction, or the
/// terminator.
Operation *nextInstruction(Operation *op) {
  for (Operation *next = op->getNextNode(); next; next = next->getNextNode())
    if (isInstruction(next) || next->hasTrait<OpTrait::IsTerminator>())
      return next;
  return nullptr;
}

/// Rewrites a call of __cxa_end_catch that may throw, on a catch handler's
/// normal exit with cleanups to run, into an invoke whose landing pad runs
/// those cleanups and resumes, as classic codegen emits it.
bool rewriteEndCatchWithCleanupInvoke(LLVM::CallOp call, LocalNames &names) {
  if (!isCallTo(call, "__cxa_end_catch") || doesNotThrow(call))
    return false;
  Block *callBlock = call->getBlock();
  Operation *next = nextInstruction(call);
  auto br = dyn_cast<LLVM::BrOp>(callBlock->getTerminator());
  // Unless __cxa_end_catch is the last instruction before an unconditional
  // branch, split the block after it.
  if (!br || next != br.getOperation()) {
    if (!next)
      return false;
    Block *split = callBlock->splitBlock(next);
    names.nameBlock(split, "endcatch.split");
    OpBuilder builder = OpBuilder::atBlockEnd(callBlock, &names);
    // splitBasicBlock gives the branch the split point's location.
    br = LLVM::BrOp::create(builder, next->getLoc(), ValueRange{}, split);
  }
  Block *normalDest = br.getDest();
  SmallVector<Value> normalOperands(br.getDestOperands());

  Block *unwindBlock = nullptr;
  SmallVector<Value> unwindOperands;
  Block *cleanupStart = skipEmptyCleanupBlocks(normalDest);
  if (!cleanupStart) {
    llvm::SmallPtrSet<Block *, 8> visited;
    Block *block = normalDest;
    while (block && visited.insert(block).second) {
      if (hasPhis(block))
        break;
      if (auto invoke = dyn_cast<LLVM::InvokeOp>(block->getTerminator())) {
        // A landing pad with phis needs a value for each from the new edge
        // too: the one the shared edge passes. It must be available here. A
        // value defined on the way from here to that invoke is not.
        if (llvm::any_of(invoke.getUnwindDestOperands(), [&](Value value) {
              return visited.contains(value.getParentBlock());
            }))
          return false;
        unwindBlock = invoke.getUnwindDest();
        unwindOperands.assign(invoke.getUnwindDestOperands().begin(),
                              invoke.getUnwindDestOperands().end());
        break;
      }
      block = unconditionalSuccessor(block->getTerminator());
    }
  }

  // The landing pads and branches LLVM IR's rewrite made had no location; the
  // invoke takes the call's.
  Location loc = UnknownLoc::get(call.getContext());
  SmallVector<Block *, 8> cleanupBlocks;
  if (cleanupStart && collectLinearCleanupChain(cleanupStart, cleanupBlocks)) {
    CleanupBuilder cb(*callBlock->getParent(), normalDest, loc, names);
    unwindBlock = cb.createBlock("lpad.endcatch.cleanup");
    cb.builder.setInsertionPointToEnd(unwindBlock);
    auto landingPad = LLVM::LandingpadOp::create(
        cb.builder, loc, cb.landingPadType(), /*cleanup=*/true, ValueRange{});
    IRMapping mapping;
    for (Block *block : cleanupBlocks)
      cloneOps(cb.builder, opsOf(block), mapping);
    LLVM::ResumeOp::create(cb.builder, loc, landingPad);
  }

  // Fallback: clone the cleanups of a block that resumes, if they are calls
  // that cannot throw, other than __cxa_end_catch, on values of that block.
  // Never in a coroutine: a block that resumes there can hold the ramp's own
  // cleanups, such as the destruction of a parameter the callee destroys,
  // which classic codegen runs only in the ramp, behind llvm.coro.is_in_ramp.
  // The coroutine landing pad below runs them that way.
  auto func = call->getParentOfType<LLVM::LLVMFuncOp>();
  if (!unwindBlock && !isCoroutine(func)) {
    for (Block &block : func.getBody()) {
      if (!isa<LLVM::ResumeOp>(block.getTerminator()))
        continue;
      SmallVector<Operation *, 4> cleanupOps;
      bool valid = true;
      bool hasNonEndCatchCleanup = false;
      bool hasInstruction = false;
      for (Operation &op : block.without_terminator()) {
        if (!isInstruction(&op)) {
          if (foldsToConstant(&op))
            cleanupOps.push_back(&op);
          continue;
        }
        if (isa<LLVM::LandingpadOp, LLVM::InsertValueOp, LLVM::ExtractValueOp>(
                op))
          continue;
        if (isCall(&op)) {
          if (!doesNotThrow(&op)) {
            valid = false;
            break;
          }
          if (!isCallTo(&op, "__cxa_end_catch"))
            hasNonEndCatchCleanup = true;
        } else {
          hasNonEndCatchCleanup = true;
        }
        for (Value operand : op.getOperands()) {
          Operation *def = operand.getDefiningOp();
          if (!def) {
            // A function argument dominates everything; a phi of this block
            // does not dominate the landing pad.
            if (cast<BlockArgument>(operand).getOwner()->isEntryBlock())
              continue;
            valid = false;
            break;
          }
          if (foldsToConstant(def))
            continue;
          if (def->getBlock() != &block ||
              isa<LLVM::LandingpadOp, LLVM::InsertValueOp,
                  LLVM::ExtractValueOp>(def)) {
            valid = false;
            break;
          }
        }
        if (!valid)
          break;
        cleanupOps.push_back(&op);
        hasInstruction = true;
      }
      if (!valid || !hasInstruction || !hasNonEndCatchCleanup)
        continue;
      CleanupBuilder cb(*callBlock->getParent(), normalDest, loc, names);
      unwindBlock = cb.createBlock("lpad.endcatch.cleanup");
      cb.builder.setInsertionPointToEnd(unwindBlock);
      auto landingPad =
          LLVM::LandingpadOp::create(cb.builder, loc, cb.landingPadType(),
                                     /*cleanup=*/true, ValueRange{});
      IRMapping mapping;
      cloneOps(cb.builder, cleanupOps, mapping);
      LLVM::ResumeOp::create(cb.builder, loc, landingPad);
      break;
    }
  }

  if (!unwindBlock)
    if (Operation *coroEnd = findNormalCoroutineEnd(func))
      unwindBlock =
          createCoroutineCleanupLandingPad(normalDest, coroEnd, loc, names);

  if (!unwindBlock)
    return false;

  OpBuilder builder(br, &names);
  auto invoke = LLVM::InvokeOp::create(
      builder, call.getLoc(), call.getCalleeFunctionType(),
      call.getCalleeAttr(), call.getArgOperands(), normalDest, normalOperands,
      unwindBlock, unwindOperands);
  invoke.setCConv(call.getCConv());
  if (ArrayAttr argAttrs = call.getArgAttrsAttr())
    invoke.setArgAttrsAttr(argAttrs);
  if (ArrayAttr resAttrs = call.getResAttrsAttr())
    invoke.setResAttrsAttr(resAttrs);
  for (NamedAttribute attr : call->getDiscardableAttrs())
    invoke->setAttr(attr.getName(), attr.getValue());
  names.erase(br);
  names.erase(call);
  return true;
}
/// The arguments of a call, without the callee of an indirect one.
OperandRange callArgs(Operation *op) {
  if (auto call = dyn_cast<LLVM::CallOp>(op))
    return call.getArgOperands();
  return cast<LLVM::InvokeOp>(op).getArgOperands();
}

/// The callee operand of an indirect call, or null.
Value indirectCallee(Operation *op) {
  if (auto call = dyn_cast<LLVM::CallOp>(op))
    return call.getCallee() ? Value() : call.getCalleeOperands().front();
  auto invoke = cast<LLVM::InvokeOp>(op);
  return invoke.getCallee() ? Value() : invoke.getCalleeOperands().front();
}

bool callArgHasAttr(Operation *op, unsigned index, llvm::StringRef name) {
  auto argAttrs = op->getAttrOfType<ArrayAttr>("arg_attrs");
  if (!argAttrs || index >= argAttrs.size())
    return false;
  auto dict = dyn_cast<DictionaryAttr>(argAttrs[index]);
  return dict && dict.contains(name);
}

bool hasNoSanitize(Operation *op) {
  return op->hasAttr("cir.nosanitize") ||
         op->hasAttr(LLVM::LLVMDialect::getNoSanitizeAttrName());
}

/// The `llvm.load.relative` that loads a virtual function from a relative
/// vtable, or null.
Operation *relativeVTableSlotLoad(Value calledOp) {
  Operation *def = calledOp ? calledOp.getDefiningOp() : nullptr;
  if (auto call = dyn_cast_or_null<LLVM::CallIntrinsicOp>(def))
    if (call.getIntrin().starts_with("llvm.load.relative"))
      return call;
  return nullptr;
}

/// The constant byte offset a GEP adds, as
/// GetElementPtrInst::accumulateConstantOffset computes it, if every index is
/// constant.
std::optional<int64_t> constantOffset(LLVM::GEPOp gep,
                                      const DataLayout &layout) {
  auto constantIndex = [](llvm::PointerUnion<IntegerAttr, Value> index)
      -> std::optional<int64_t> {
    if (auto attr = llvm::dyn_cast<IntegerAttr>(index))
      return attr.getValue().getSExtValue();
    auto value = llvm::cast<Value>(index);
    if (auto constant = value.getDefiningOp<LLVM::ConstantOp>())
      if (auto attr = dyn_cast<IntegerAttr>(constant.getValue()))
        return attr.getValue().getSExtValue();
    return std::nullopt;
  };
  auto allocSize = [&](Type type) -> int64_t {
    int64_t size = layout.getTypeSize(type);
    int64_t align = layout.getTypeABIAlignment(type);
    return llvm::alignTo(size, align);
  };
  int64_t offset = 0;
  Type type = gep.getElemType();
  bool first = true;
  for (auto index : gep.getIndices()) {
    std::optional<int64_t> value = constantIndex(index);
    if (!value)
      return std::nullopt;
    if (first) {
      offset += *value * allocSize(type);
      first = false;
      continue;
    }
    if (auto structType = dyn_cast<LLVM::LLVMStructType>(type)) {
      int64_t fieldOffset = 0;
      ArrayRef<Type> body = structType.getBody();
      for (int64_t i = 0; i < *value; ++i) {
        if (!structType.isPacked())
          fieldOffset =
              llvm::alignTo(fieldOffset, layout.getTypeABIAlignment(body[i]));
        fieldOffset += layout.getTypeSize(body[i]);
      }
      if (!structType.isPacked())
        fieldOffset = llvm::alignTo(fieldOffset,
                                    layout.getTypeABIAlignment(body[*value]));
      offset += fieldOffset;
      type = body[*value];
    } else if (auto arrayType = dyn_cast<LLVM::LLVMArrayType>(type)) {
      type = arrayType.getElementType();
      offset += *value * allocSize(type);
    } else {
      return std::nullopt;
    }
  }
  return offset;
}

/// Makes the type test of a virtual call's type identifier. An internal type
/// is tested against the distinct node its vtables carry, which the CIR
/// translation keeps by name (`cir.type_id_hidden`).
template <typename OpT>
OpT createTypeTest(OpBuilder &builder, Location loc, Value ptr,
                   StringAttr typeId, bool distinct) {
  auto test = OpT::create(builder, loc, builder.getI1Type(), ptr, typeId,
                          /*constant_type_id=*/false);
  if (distinct)
    test->setAttr("cir.type_id_hidden", builder.getUnitAttr());
  return test;
}

/// Emits the devirtualization sequence of a virtual call ClangIR marked with
/// `cir.virtual.typeid`, as classic codegen emits it: a type test and an
/// assume before the vtable slot load, or `llvm.type.checked.load` in place
/// of that load. A call to `__cir_virtual_memptr_slot_load`, which loads the
/// slot of a member function pointer, becomes the test and the load. A CFI
/// virtual call is left to the translation.
void rewriteVirtualCall(Operation *op, const DataLayout &layout,
                        AnchoredRewrites &anchored) {
  auto typeId = op->getAttrOfType<StringAttr>("cir.virtual.typeid");
  if (!typeId || op->hasAttr("cir.virtual.cfi_vcall_kind"))
    return;
  bool useTypeCheckedLoad = op->hasAttr("cir.virtual.typecheckedload") ||
                            !op->hasAttr("cir.virtual.typetest_kind");
  bool distinct = op->hasAttr("cir.virtual.typeid_distinct");
  llvm::StringRef kind = "hidden";
  if (auto kindAttr =
          op->getAttrOfType<StringAttr>("cir.virtual.typetest_kind"))
    kind = kindAttr.getValue();
  auto dropAttrs = [&] {
    for (llvm::StringRef name :
         {"cir.virtual.typeid", "cir.virtual.typeid_distinct",
          "cir.virtual.typecheckedload", "cir.virtual.typetest_kind",
          "cir.virtual.assume_typetest"})
      op->removeAttr(name);
  };
  MLIRContext *context = op->getContext();
  auto ptrType = LLVM::LLVMPointerType::get(context);
  UnitAttr unit = UnitAttr::get(context);
  llvm::StringRef noSanitizeName = LLVM::LLVMDialect::getNoSanitizeAttrName();
  OperandRange args = callArgs(op);

  auto markNoSanitize = [&](Operation *made, bool noSanitize) {
    if (noSanitize)
      made->setAttr(noSanitizeName, unit);
  };

  if (isCallTo(op, "__cir_virtual_memptr_slot_load")) {
    // LLVM IR made these where the call stood, as it translated the call, so
    // their place in the block is their place in time.
    if (args.empty() || !isa<LLVM::LLVMPointerType>(args[0].getType()))
      return;
    Value slotAddr = args[0];
    Operation *slotDef = underlying(slotAddr).getDefiningOp();
    bool noSanitize =
        slotDef && isInstruction(slotDef) && hasNoSanitize(slotDef);
    OpBuilder builder(op);
    Location loc = op->getLoc();
    Value replacement;
    if (useTypeCheckedLoad) {
      Value zero = LLVM::ConstantOp::create(builder, loc, builder.getI32Type(),
                                            builder.getI32IntegerAttr(0));
      auto checkedLoad = LLVM::TypeCheckedLoadOp::create(
          builder, loc,
          LLVM::LLVMStructType::getLiteral(context,
                                           {ptrType, builder.getI1Type()}),
          slotAddr, zero, typeId, /*constant_type_id=*/false);
      if (distinct)
        checkedLoad->setAttr("cir.type_id_hidden", unit);
      auto checkedFn = LLVM::ExtractValueOp::create(builder, loc, checkedLoad,
                                                    ArrayRef<int64_t>{0});
      auto checkedOk = LLVM::ExtractValueOp::create(builder, loc, checkedLoad,
                                                    ArrayRef<int64_t>{1});
      markNoSanitize(checkedLoad, noSanitize);
      markNoSanitize(checkedFn, noSanitize);
      markNoSanitize(checkedOk, noSanitize);
      replacement = checkedFn;
    } else {
      // Classic codegen leaves this test unused: it marks the slot for
      // whole-program devirtualization but asserts nothing. Under
      // -whole-program-vtables-test-all-calls an assume keeps the test (OGCG
      // EmitLoadOfMemberFunctionPointer).
      Operation *test = kind == "public"
                            ? createTypeTest<LLVM::PublicTypeTestOp>(
                                  builder, loc, slotAddr, typeId, distinct)
                                  .getOperation()
                            : createTypeTest<LLVM::TypeTestOp>(
                                  builder, loc, slotAddr, typeId, distinct)
                                  .getOperation();
      if (op->hasAttr("cir.virtual.assume_typetest"))
        markNoSanitize(LLVM::AssumeOp::create(builder, loc, test->getResult(0)),
                       noSanitize);
      auto loadedFn = LLVM::LoadOp::create(builder, loc, ptrType, slotAddr);
      markNoSanitize(test, noSanitize);
      markNoSanitize(loadedFn, noSanitize);
      replacement = loadedFn;
    }
    for (Value result : op->getResults())
      result.replaceAllUsesWith(replacement);
    op->erase();
    return;
  }

  if (args.empty())
    return;
  Value thisArg =
      args.size() > 1 &&
              callArgHasAttr(op, 0, LLVM::LLVMDialect::getStructRetAttrName())
          ? args[1]
          : args[0];
  if (!isa<LLVM::LLVMPointerType>(thisArg.getType()))
    return;

  // The vtable load, found by tracing back from the indirect callee: the
  // callee (the slot load), its GEP, the vtable load. The sequence goes
  // before the GEP, as classic codegen places it.
  Value vtable;
  LLVM::GEPOp slotGEP;
  LLVM::LoadOp slotLoad;
  Operation *insertPt = op;
  Value calledOp = indirectCallee(op);
  if (calledOp)
    calledOp = underlying(calledOp);
  if (auto vfnLoad =
          calledOp ? calledOp.getDefiningOp<LLVM::LoadOp>() : LLVM::LoadOp()) {
    slotLoad = vfnLoad;
    auto gep = underlying(vfnLoad.getAddr()).getDefiningOp<LLVM::GEPOp>();
    if (gep && isInstruction(gep)) {
      slotGEP = gep;
      if (auto vtableLoad =
              underlying(gep.getBase()).getDefiningOp<LLVM::LoadOp>()) {
        vtable = vtableLoad;
        insertPt = gep;
      }
    }
  } else if (Operation *relativeLoad = relativeVTableSlotLoad(calledOp)) {
    vtable = relativeLoad->getOperand(0);
    insertPt = relativeLoad;
  }

  // LLVM IR made these as it translated the call, after what precedes the
  // call in its block, though they stand before the GEP.
  int64_t id = anchored.anchor(op);
  int64_t order = 0;
  OpBuilder builder(insertPt);
  Location loc = insertPt->getLoc();
  if (!vtable) {
    auto load = LLVM::LoadOp::create(builder, loc, ptrType, thisArg);
    anchored.made(load, id, order);
    anchored.name(load, id, order, "vtable");
    ++order;
    vtable = load;
  }
  bool noSanitize = op->hasAttr("cir.nosanitize");
  auto stripCallNoSanitize = [&] { op->removeAttr("cir.nosanitize"); };

  if (useTypeCheckedLoad) {
    if (!slotGEP || !slotLoad) {
      dropAttrs();
      return;
    }
    std::optional<int64_t> offset = constantOffset(slotGEP, layout);
    if (!offset) {
      dropAttrs();
      return;
    }
    Value offsetValue = LLVM::ConstantOp::create(
        builder, loc, builder.getI32Type(), builder.getI32IntegerAttr(*offset));
    auto checkedLoad = LLVM::TypeCheckedLoadOp::create(
        builder, loc,
        LLVM::LLVMStructType::getLiteral(context,
                                         {ptrType, builder.getI1Type()}),
        vtable, offsetValue, typeId, /*constant_type_id=*/false);
    if (distinct)
      checkedLoad->setAttr("cir.type_id_hidden", unit);
    anchored.made(checkedLoad, id, order++);
    auto checkedFn = LLVM::ExtractValueOp::create(builder, loc, checkedLoad,
                                                  ArrayRef<int64_t>{0});
    anchored.made(checkedFn, id, order++);
    auto checkedOk = LLVM::ExtractValueOp::create(builder, loc, checkedLoad,
                                                  ArrayRef<int64_t>{1});
    anchored.made(checkedOk, id, order++);
    markNoSanitize(checkedLoad, noSanitize);
    markNoSanitize(checkedFn, noSanitize);
    markNoSanitize(checkedOk, noSanitize);
    slotLoad.getResult().replaceAllUsesWith(checkedFn.getResult());
    slotLoad.erase();
    if (slotGEP->use_empty())
      slotGEP.erase();
    stripCallNoSanitize();
    dropAttrs();
    return;
  }

  Operation *test = kind == "public"
                        ? createTypeTest<LLVM::PublicTypeTestOp>(
                              builder, loc, vtable, typeId, distinct)
                              .getOperation()
                        : createTypeTest<LLVM::TypeTestOp>(builder, loc, vtable,
                                                           typeId, distinct)
                              .getOperation();
  anchored.made(test, id, order++);
  markNoSanitize(test, noSanitize);
  stripCallNoSanitize();
  auto assume = LLVM::AssumeOp::create(builder, loc, test->getResult(0));
  anchored.made(assume, id, order++);
  markNoSanitize(assume, noSanitize);
  dropAttrs();
}
} // namespace

/// Replaces an `llvm.call_intrinsic` of an intrinsic the LLVM dialect has an
/// op for with that op, which the translation turns into the same call, so
/// that passes that match the op see it. Only a plain call is replaced: one
/// with no fast-math flags, operand bundles, argument or result attributes,
/// alias metadata or other attributes, each of which the op would not carry.
static void nameIntrinsicCall(LLVM::CallIntrinsicOp call) {
  if (call.getFastmathFlags() != LLVM::FastmathFlags::none ||
      !call.getOpBundleOperands().empty() || call.getOpBundleTags() ||
      call.getArgAttrs() || call.getResAttrs() || call.getAccessGroupsAttr() ||
      call.getAliasScopesAttr() || call.getNoaliasScopesAttr() ||
      call.getTbaaAttr() || !call->getDiscardableAttrs().empty())
    return;
  llvm::StringRef name = call.getIntrin();
  OperandRange args = call.getArgs();
  OpBuilder builder(call);
  Location loc = call.getLoc();
  Operation *named = nullptr;
  if (name == "llvm.trap" && args.empty() && call.getNumResults() == 0) {
    named = LLVM::Trap::create(builder, loc, TypeRange{}, ValueRange{},
                               ArrayRef<NamedAttribute>{});
  } else if (name == "llvm.debugtrap" && args.empty() &&
             call.getNumResults() == 0) {
    named = LLVM::DebugTrap::create(builder, loc, TypeRange{}, ValueRange{},
                                    ArrayRef<NamedAttribute>{});
  } else if (name == "llvm.assume" && args.size() == 1 &&
             call.getNumResults() == 0) {
    named = LLVM::AssumeOp::create(builder, loc, args[0]);
  } else if (name == "llvm.invariant.start" && args.size() == 2 &&
             call.getNumResults() == 1) {
    auto size = args[0].getDefiningOp<LLVM::ConstantOp>();
    auto sizeAttr = size ? dyn_cast<IntegerAttr>(size.getValue()) : nullptr;
    if (!sizeAttr)
      return;
    named = LLVM::InvariantStartOp::create(
        builder, loc, call.getResult(0).getType(), sizeAttr.getInt(), args[1]);
  } else if (args.size() == 2 && call.getNumResults() == 1) {
    // `llvm.<op>.with.overflow`, with or without its type suffix.
    llvm::StringRef base = name;
    base.consume_back(".i8") || base.consume_back(".i16") ||
        base.consume_back(".i32") || base.consume_back(".i64") ||
        base.consume_back(".i128");
    Type type = call.getResult(0).getType();
    Value lhs = args[0], rhs = args[1];
    if (base == "llvm.sadd.with.overflow")
      named = LLVM::SAddWithOverflowOp::create(builder, loc, type, lhs, rhs);
    else if (base == "llvm.uadd.with.overflow")
      named = LLVM::UAddWithOverflowOp::create(builder, loc, type, lhs, rhs);
    else if (base == "llvm.ssub.with.overflow")
      named = LLVM::SSubWithOverflowOp::create(builder, loc, type, lhs, rhs);
    else if (base == "llvm.usub.with.overflow")
      named = LLVM::USubWithOverflowOp::create(builder, loc, type, lhs, rhs);
    else if (base == "llvm.smul.with.overflow")
      named = LLVM::SMulWithOverflowOp::create(builder, loc, type, lhs, rhs);
    else if (base == "llvm.umul.with.overflow")
      named = LLVM::UMulWithOverflowOp::create(builder, loc, type, lhs, rhs);
  }
  if (!named)
    return;
  call->replaceAllUsesWith(named->getResults());
  call.erase();
}

/// Whether `op` has an inherent attribute `name`.
static bool hasInherentAttr(Operation *op, llvm::StringRef name) {
  std::optional<RegisteredOperationName> info = op->getRegisteredInfo();
  if (!info)
    return false;
  return llvm::any_of(info->getAttributeNames(), [&](StringAttr attrName) {
    return attrName.getValue() == name;
  });
}

/// Carries the call-site attributes ClangIR's lowering leaves on a call as
/// `cir.call_*` into the call op's own slots and passthrough entries, from
/// which the translation makes the same LLVM IR attributes. An attribute the
/// op has no place for stays for the translation.
static void carryCallSiteAttributes(Operation *op) {
  SmallVector<NamedAttribute> cirAttrs;
  for (NamedAttribute attr : op->getDiscardableAttrs())
    if (attr.getName().getValue().starts_with("cir.call_"))
      cirAttrs.push_back(attr);
  if (cirAttrs.empty())
    return;
  Builder builder(op->getContext());
  bool hasPassthrough = hasInherentAttr(op, "passthrough");
  SmallVector<Attribute> passthrough;
  if (auto existing = op->getAttrOfType<ArrayAttr>("passthrough"))
    llvm::append_range(passthrough, existing);
  bool passthroughChanged = false;
  auto addPassthrough = [&](Attribute entry) {
    if (!hasPassthrough)
      return false;
    passthrough.push_back(entry);
    passthroughChanged = true;
    return true;
  };
  for (NamedAttribute attr : cirAttrs) {
    llvm::StringRef name = attr.getName().getValue().drop_front(
        llvm::StringRef("cir.call_").size());
    // Enum attributes the call op has a slot for.
    llvm::StringRef slot = llvm::StringSwitch<llvm::StringRef>(name)
                               .Case("noreturn", "no_return")
                               .Case("cold", "cold")
                               .Case("builtin", "builtin")
                               .Case("nomerge", "no_merge")
                               .Case("convergent", "convergent")
                               .Case("optsize", "opt_size")
                               .Case("minsize", "min_size")
                               .Default("");
    // Enum attributes without a slot, which go in passthrough.
    llvm::StringRef enumName = llvm::StringSwitch<llvm::StringRef>(name)
                                   .Case("nobuiltin", "nobuiltin")
                                   .Case("strictfp", "strictfp")
                                   .Case("nocallback", "nocallback")
                                   .Case("returns_twice", "returns_twice")
                                   .Case("hot", "hot")
                                   .Case("noduplicate", "noduplicate")
                                   .Case("coro_elide_safe", "coro_elide_safe")
                                   .Default("");
    bool carried = false;
    if (!slot.empty() && hasInherentAttr(op, slot)) {
      op->setAttr(slot, builder.getUnitAttr());
      carried = true;
    } else if (!slot.empty() || !enumName.empty()) {
      carried = addPassthrough(
          builder.getStringAttr(enumName.empty() ? name : enumName));
    } else if (name == "allocsize") {
      // LLVM's packed form: the element size argument in the high half, the
      // element count argument, or all ones, in the low half.
      auto raw = dyn_cast<StringAttr>(attr.getValue());
      uint64_t packed;
      if (raw && !raw.getValue().getAsInteger(10, packed) &&
          hasInherentAttr(op, "alloc_size")) {
        SmallVector<int32_t, 2> args{static_cast<int32_t>(packed >> 32)};
        if (static_cast<uint32_t>(packed) != 0xFFFFFFFFu)
          args.push_back(static_cast<int32_t>(static_cast<uint32_t>(packed)));
        op->setAttr("alloc_size", builder.getDenseI32ArrayAttr(args));
        carried = true;
      }
    } else if (name == "noalias_return") {
      if (op->getNumResults() == 1 && hasInherentAttr(op, "res_attrs")) {
        NamedAttrList result;
        if (auto existing = op->getAttrOfType<ArrayAttr>("res_attrs"))
          if (!existing.empty())
            if (auto dict = dyn_cast<DictionaryAttr>(existing[0]))
              result.append(dict.getValue());
        result.set(LLVM::LLVMDialect::getNoAliasAttrName(),
                   builder.getUnitAttr());
        op->setAttr("res_attrs", builder.getArrayAttr(
                                     {result.getDictionary(op->getContext())}));
        carried = true;
      }
    } else if (name == "memory_none") {
      if (hasInherentAttr(op, "memory_effects")) {
        op->setAttr(
            "memory_effects",
            LLVM::MemoryEffectsAttr::get(
                op->getContext(),
                {LLVM::ModRefInfo::NoModRef, LLVM::ModRefInfo::NoModRef,
                 LLVM::ModRefInfo::NoModRef, LLVM::ModRefInfo::NoModRef,
                 LLVM::ModRefInfo::NoModRef, LLVM::ModRefInfo::NoModRef}));
        carried = true;
      }
    } else if (name == "sample_profile_suffix") {
      if (auto value = dyn_cast<StringAttr>(attr.getValue()))
        carried = addPassthrough(builder.getArrayAttr(
            {builder.getStringAttr("sample-profile-suffix-elision-policy"),
             value}));
    } else if (name == "no-builtins" || name.starts_with("no-builtin-") ||
               name == "no_caller_saved_registers") {
      // The AArch64 SME attributes (`aarch64_*`) stay for the translation:
      // the call op has its own attribute for some of them.
      // String attributes without a value.
      carried = addPassthrough(builder.getArrayAttr(
          {builder.getStringAttr(name), builder.getStringAttr("")}));
    }
    if (carried)
      op->removeAttr(attr.getName());
  }
  if (passthroughChanged)
    op->setAttr("passthrough", builder.getArrayAttr(passthrough));
}

void cir::direct::carryCallSiteAttributes(mlir::ModuleOp module) {
  module.walk([](Operation *op) {
    if (isa<LLVM::CallOp, LLVM::InvokeOp>(op))
      ::carryCallSiteAttributes(op);
  });
}

namespace {
/// A constant a UBSan handler's static data holds, built in a global's
/// initializer region.
struct UBSanConst {
  enum Kind { Int, Null, Address, String, Struct, Zero } kind;
  unsigned width = 0;
  uint64_t value = 0;
  std::string text;
  std::vector<UBSanConst> fields;

  static UBSanConst integer(unsigned width, uint64_t value) {
    UBSanConst c{Int};
    c.width = width;
    c.value = value;
    return c;
  }
  static UBSanConst null() { return UBSanConst{Null}; }
  static UBSanConst address(llvm::StringRef symbol) {
    UBSanConst c{Address};
    c.text = symbol.str();
    return c;
  }
  /// A C string: `text` and its terminating null.
  static UBSanConst string(llvm::StringRef text) {
    UBSanConst c{String};
    c.text = text.str();
    c.text.push_back('\0');
    return c;
  }
  static UBSanConst record(std::vector<UBSanConst> fields) {
    UBSanConst c{Struct};
    c.fields = std::move(fields);
    return c;
  }
  /// The null value of `like`'s type.
  static UBSanConst zeroOf(const UBSanConst &like) {
    UBSanConst c = like;
    c.kind = Zero;
    return c;
  }

  Type type(MLIRContext *ctx) const {
    switch (kind) {
    case Int:
      return IntegerType::get(ctx, width);
    case Null:
    case Address:
      return LLVM::LLVMPointerType::get(ctx);
    case String:
      return LLVM::LLVMArrayType::get(IntegerType::get(ctx, 8), text.size());
    case Struct:
    case Zero: {
      SmallVector<Type> types;
      for (const UBSanConst &field : fields)
        types.push_back(field.type(ctx));
      return LLVM::LLVMStructType::getLiteral(ctx, types);
    }
    }
    llvm_unreachable("unknown UBSan constant");
  }

  Value build(OpBuilder &builder, Location loc) const {
    MLIRContext *ctx = builder.getContext();
    Type ty = type(ctx);
    switch (kind) {
    case Int:
      return LLVM::ConstantOp::create(builder, loc, ty,
                                      builder.getIntegerAttr(ty, value));
    case Null:
    case Zero:
      return LLVM::ZeroOp::create(builder, loc, ty);
    case Address:
      return LLVM::AddressOfOp::create(builder, loc, ty, text);
    case String:
      return LLVM::ConstantOp::create(builder, loc, ty,
                                      builder.getStringAttr(text));
    case Struct: {
      Value result = LLVM::UndefOp::create(builder, loc, ty);
      for (auto [index, field] : llvm::enumerate(fields))
        result = LLVM::InsertValueOp::create(
            builder, loc, result, field.build(builder, loc),
            ArrayRef<int64_t>{static_cast<int64_t>(index)});
      return result;
    }
    }
    llvm_unreachable("unknown UBSan constant");
  }
};

/// Replaces ClangIR's `__cir_ubsan_*` stub calls with calls of the UBSan
/// runtime's handlers and the static data they take, as the translation did
/// as it translated each stub call. LLVM IR made the data globals and the
/// handler declarations at that moment, at the end of the module's lists, so
/// the handler call records the ones it made (`cir.llvm_made_globals`,
/// `cir.llvm_made_functions`) and the translation moves them there.
class UBSanRewriter {
public:
  explicit UBSanRewriter(ModuleOp module)
      : module(module), ctx(module.getContext()),
        ptrTy(LLVM::LLVMPointerType::get(ctx)),
        i64Ty(IntegerType::get(ctx, 64)),
        intptrTy(IntegerType::get(
            ctx, DataLayout(module).getTypeSizeInBits(ptrTy))) {
    for (auto global : module.getOps<LLVM::GlobalOp>())
      globals.push_back(global);
  }

  void run() {
    // In the order the translation reaches them: functions in module order,
    // blocks in dominance order, since the first stub to need a global or a
    // declaration is where LLVM IR made it.
    SmallVector<LLVM::CallOp> stubs;
    for (auto func : module.getOps<LLVM::LLVMFuncOp>()) {
      if (func.isExternal())
        continue;
      for (Block *block : getBlocksSortedByDominance(func.getBody()))
        block->walk([&](LLVM::CallOp call) {
          if (call.getCallee() && call->hasAttr("cir.ubsan.handler_name") &&
              call.getCallee()->starts_with("__cir_ubsan_"))
            stubs.push_back(call);
        });
    }
    for (LLVM::CallOp stub : stubs)
      rewrite(stub);
    for (llvm::StringRef name : {"__cir_ubsan_type_mismatch_handler",
                                 "__cir_ubsan_alignment_assumption_handler",
                                 "__cir_ubsan_overflow_handler",
                                 "__cir_ubsan_overflow_handler_negate",
                                 "__cir_ubsan_implicit_conversion",
                                 "__cir_ubsan_implicit_conversion_abort",
                                 "__cir_ubsan_builtin_unreachable",
                                 "__cir_ubsan_invalid_builtin",
                                 "__cir_ubsan_missing_return",
                                 "__cir_ubsan_nonnull_return",
                                 "__cir_ubsan_cfi_check_fail_with_data",
                                 "__cir_ubsan_load_invalid_value_check",
                                 "__cir_ubsan_float_cast_overflow",
                                 "__cir_ubsan_vla_bound_not_positive",
                                 "__cir_ubsan_shift_out_of_bounds",
                                 "__cir_ubsan_shift_out_of_bounds_abort",
                                 "__cir_ubsan_pointer_overflow_check",
                                 "__cir_ubsan_out_of_bounds",
                                 "__cir_ubsan_nonnull_arg_check",
                                 "__cir_ubsan_nonnull_arg",
                                 "__cir_ubsan_nonnull_return_check"})
      if (auto stub = module.lookupSymbol<LLVM::LLVMFuncOp>(name))
        if (stub.isExternal() && SymbolTable::symbolKnownUseEmpty(stub, module))
          stub.erase();
  }

private:
  ModuleOp module;
  MLIRContext *ctx;
  // A handler's value arguments are `uptr`s (`ValueHandle`), as wide as a
  // pointer of the target.
  Type ptrTy, i64Ty, intptrTy;
  SmallVector<LLVM::GlobalOp> globals;
  llvm::StringMap<std::string> sourceFiles;
  llvm::StringMap<std::string> typeDescriptors;
  unsigned nextGlobal = 0;
  // What the stub being rewritten made, in order.
  SmallVector<Attribute> madeGlobals;
  SmallVector<Attribute> madeFunctions;

  /// A private, unnamed_addr global holding `init`, made at the end of the
  /// module and named `name` when LLVM IR made it.
  std::string makeGlobal(const UBSanConst &init, bool isConstant,
                         llvm::StringRef name, unsigned alignment = 0) {
    OpBuilder builder(ctx);
    builder.setInsertionPointToEnd(module.getBody());
    std::string symbol;
    do {
      symbol = "__cir_ubsan_data." + std::to_string(nextGlobal++);
    } while (module.lookupSymbol(symbol));
    Location loc = builder.getUnknownLoc();
    Type type = init.type(ctx);
    auto global = LLVM::GlobalOp::create(
        builder, loc, type, isConstant, LLVM::Linkage::Private, symbol,
        init.kind == UBSanConst::String
            ? Attribute(builder.getStringAttr(init.text))
            : Attribute(),
        alignment);
    global.setUnnamedAddr(LLVM::UnnamedAddr::Global);
    if (init.kind != UBSanConst::String) {
      Block *body = builder.createBlock(&global.getInitializerRegion());
      builder.setInsertionPointToStart(body);
      LLVM::ReturnOp::create(builder, loc, init.build(builder, loc));
    }
    globals.push_back(global);
    madeGlobals.push_back(builder.getArrayAttr(
        {FlatSymbolRefAttr::get(ctx, symbol), builder.getStringAttr(name)}));
    return symbol;
  }

  /// The filename of a source location: the first global that already
  /// holds it as a C string outside any section, or a new `.src`.
  UBSanConst sourceFile(llvm::StringRef file) {
    if (file.empty())
      return UBSanConst::null();
    auto it = sourceFiles.find(file);
    if (it != sourceFiles.end())
      return UBSanConst::address(it->second);
    for (LLVM::GlobalOp global : globals) {
      if (global.getSection())
        continue;
      // The initializer as an attribute, or as the constant its region
      // returns.
      auto value = dyn_cast_or_null<StringAttr>(global.getValueOrNull());
      if (!value)
        if (Block *init = global.getInitializerBlock())
          if (auto ret = dyn_cast<LLVM::ReturnOp>(init->getTerminator()))
            if (ret.getNumOperands() == 1)
              if (auto constant =
                      ret.getOperand(0).getDefiningOp<LLVM::ConstantOp>())
                value = dyn_cast<StringAttr>(constant.getValue());
      if (!value || value.getValue().empty())
        continue;
      llvm::StringRef text = value.getValue();
      if (text.back() != '\0' || text.drop_back().contains('\0') ||
          text.drop_back() != file)
        continue;
      sourceFiles[file] = global.getSymName().str();
      return UBSanConst::address(global.getSymName());
    }
    std::string symbol = makeGlobal(UBSanConst::string(file),
                                    /*isConstant=*/true, ".src");
    sourceFiles[file] = symbol;
    return UBSanConst::address(symbol);
  }

  UBSanConst typeDescriptor(llvm::StringRef name, uint16_t kind,
                            uint16_t info) {
    std::string key = name.str();
    key.push_back('\0');
    key += std::to_string(kind) + "," + std::to_string(info);
    auto it = typeDescriptors.find(key);
    if (it != typeDescriptors.end())
      return UBSanConst::address(it->second);
    std::string symbol =
        makeGlobal(UBSanConst::record({UBSanConst::integer(16, kind),
                                       UBSanConst::integer(16, info),
                                       UBSanConst::string(name)}),
                   /*isConstant=*/true, "");
    typeDescriptors[key] = symbol;
    return UBSanConst::address(symbol);
  }

  UBSanConst typeDescriptor(StringAttr nameAttr, IntegerAttr kindAttr,
                            IntegerAttr infoAttr) {
    return typeDescriptor(
        nameAttr ? nameAttr.getValue() : "'unknown'",
        kindAttr ? static_cast<uint16_t>(kindAttr.getInt()) : 0xFFFF,
        infoAttr ? static_cast<uint16_t>(infoAttr.getInt()) : 0);
  }

  std::string data(std::vector<UBSanConst> fields) {
    return makeGlobal(UBSanConst::record(std::move(fields)),
                      /*isConstant=*/false, "");
  }

  /// The handler, declared at the end of the module if it is new.
  LLVM::LLVMFuncOp handler(llvm::StringRef name, ArrayRef<Type> params) {
    if (auto existing = module.lookupSymbol<LLVM::LLVMFuncOp>(name))
      return existing;
    OpBuilder builder(ctx);
    builder.setInsertionPointToEnd(module.getBody());
    auto fn = LLVM::LLVMFuncOp::create(
        builder, builder.getUnknownLoc(), name,
        LLVM::LLVMFunctionType::get(LLVM::LLVMVoidType::get(ctx), params));
    madeFunctions.push_back(FlatSymbolRefAttr::get(ctx, name));
    return fn;
  }

  /// Gives `fn` exactly the function attributes LLVM IR's AttributeList of
  /// `uwtable` and, for an aborting handler, `noreturn nounwind` gave it.
  void setHandlerAttrs(LLVM::LLVMFuncOp fn, bool abort) {
    fn.removeNoUnwindAttr();
    SmallVector<Attribute> passthrough{ArrayAttr::get(
        ctx, {StringAttr::get(ctx, "uwtable"), StringAttr::get(ctx, "2")})};
    if (abort) {
      passthrough.push_back(StringAttr::get(ctx, "noreturn"));
      fn.setNoUnwind(true);
    }
    fn.setPassthroughAttr(ArrayAttr::get(ctx, passthrough));
  }

  /// Adds `noreturn nounwind` to `fn`, keeping what it has.
  void addAbortAttrs(LLVM::LLVMFuncOp fn) {
    SmallVector<Attribute> passthrough;
    if (ArrayAttr existing = fn.getPassthroughAttr())
      llvm::append_range(passthrough, existing);
    bool hasNoReturn = llvm::any_of(passthrough, [](Attribute a) {
      auto s = dyn_cast<StringAttr>(a);
      return s && s.getValue() == "noreturn";
    });
    if (!hasNoReturn)
      passthrough.push_back(StringAttr::get(ctx, "noreturn"));
    fn.setPassthroughAttr(ArrayAttr::get(ctx, passthrough));
    fn.setNoUnwind(true);
  }

  LLVM::CallOp call(OpBuilder &builder, Location loc, LLVM::LLVMFuncOp fn,
                    ValueRange args) {
    auto result = LLVM::CallOp::create(builder, loc, fn, args);
    result->setAttr(LLVM::LLVMDialect::getNoSanitizeAttrName(),
                    builder.getUnitAttr());
    return result;
  }

  /// `nomerge`, and `noreturn nounwind` or `nounwind`.
  void setCallAttrs(LLVM::CallOp handlerCall, bool abort) {
    handlerCall.setNoMerge(true);
    handlerCall.setNoUnwind(true);
    if (abort)
      handlerCall.setNoReturn(true);
  }

  void finish(LLVM::CallOp stub, Operation *handlerCall) {
    OpBuilder builder(ctx);
    if (!madeGlobals.empty())
      handlerCall->setAttr("cir.llvm_made_globals",
                           builder.getArrayAttr(madeGlobals));
    if (!madeFunctions.empty())
      handlerCall->setAttr("cir.llvm_made_functions",
                           builder.getArrayAttr(madeFunctions));
    madeGlobals.clear();
    madeFunctions.clear();
    stub.erase();
  }

  void rewrite(LLVM::CallOp stub);
};

void UBSanRewriter::rewrite(LLVM::CallOp stub) {
  Operation *op = stub;
  llvm::StringRef calleeName = *stub.getCallee();
  static const llvm::StringSet<> rewritten = {
      "__cir_ubsan_type_mismatch_handler",
      "__cir_ubsan_builtin_unreachable",
      "__cir_ubsan_invalid_builtin",
      "__cir_ubsan_missing_return",
      "__cir_ubsan_nonnull_return",
      "__cir_ubsan_load_invalid_value_check",
      "__cir_ubsan_vla_bound_not_positive",
      "__cir_ubsan_function_type_mismatch_handler",
      "__cir_ubsan_nonnull_arg_check",
      "__cir_ubsan_nonnull_return_check",
      "__cir_ubsan_pointer_overflow_check",
      "__cir_ubsan_overflow_handler",
      "__cir_ubsan_overflow_handler_negate",
      "__cir_ubsan_float_cast_overflow",
      "__cir_ubsan_nonnull_arg",
      "__cir_ubsan_cfi_check_fail",
      "__cir_ubsan_cfi_check_fail_with_data",
      "__cir_ubsan_shift_out_of_bounds",
      "__cir_ubsan_shift_out_of_bounds_abort",
      "__cir_ubsan_implicit_conversion",
      "__cir_ubsan_implicit_conversion_abort",
      "__cir_ubsan_out_of_bounds",
      "__cir_ubsan_alignment_assumption_handler"};
  if (!rewritten.contains(calleeName))
    return;
  auto handlerNameAttr =
      op->getAttrOfType<StringAttr>("cir.ubsan.handler_name");
  if (!handlerNameAttr)
    return;
  llvm::StringRef handlerName = handlerNameAttr.getValue();
  // The vptr check's cache probe is made after the module is translated.
  if (handlerName == "dynamic_type_cache_miss")
    return;

  auto str = [&](llvm::StringRef name) {
    return op->getAttrOfType<StringAttr>(name);
  };
  auto integer = [&](llvm::StringRef name) {
    return op->getAttrOfType<IntegerAttr>(name);
  };
  StringAttr sourceFileAttr = str("cir.ubsan.source_file");
  IntegerAttr sourceLine = integer("cir.ubsan.source_line");
  IntegerAttr sourceColumn = integer("cir.ubsan.source_column");
  StringAttr typeNameAttr = str("cir.ubsan.type_name");
  IntegerAttr typeKindAttr = integer("cir.ubsan.type_kind");
  IntegerAttr typeInfoAttr = integer("cir.ubsan.type_info");
  StringAttr srcTypeNameAttr = str("cir.ubsan.src_type_name");
  IntegerAttr srcTypeKindAttr = integer("cir.ubsan.src_type_kind");
  IntegerAttr srcTypeInfoAttr = integer("cir.ubsan.src_type_info");
  StringAttr dstTypeNameAttr = str("cir.ubsan.dst_type_name");
  IntegerAttr dstTypeKindAttr = integer("cir.ubsan.dst_type_kind");
  IntegerAttr dstTypeInfoAttr = integer("cir.ubsan.dst_type_info");
  IntegerAttr implicitConversionCheckKindAttr =
      integer("cir.ubsan.implicit_conversion_check_kind");
  StringAttr attrSourceFile = str("cir.ubsan.attr.source_file");
  IntegerAttr attrSourceLine = integer("cir.ubsan.attr.source_line");
  IntegerAttr attrSourceColumn = integer("cir.ubsan.attr.source_column");
  IntegerAttr argIndexAttr = integer("cir.ubsan.arg_index");
  IntegerAttr tckAttr = integer("cir.ubsan.type_check_kind");
  StringAttr handlerKindAttr = str("cir.ubsan.handler_kind");
  bool cfiMFCallMinimalRuntime = op->hasAttr("cir.cfi.mfcall.minimal_runtime");
  bool cfiMFCallPreserveAllRegs =
      op->hasAttr("cir.cfi.mfcall.preserve_all_regs");
  llvm::StringRef handlerKind =
      handlerKindAttr ? handlerKindAttr.getValue() : "abort";
  auto runtimeCallConv = LLVM::CConv::C;
  if (auto stubFn = module.lookupSymbol<LLVM::LLVMFuncOp>(calleeName))
    runtimeCallConv = stubFn.getCConv();

  OpBuilder builder(stub);
  Location loc = stub.getLoc();
  OperandRange args = stub.getArgOperands();
  auto inferOverflowHandlerKind = [&]() -> llvm::StringRef {
    for (Operation *next = op->getNextNode(); next;
         next = next->getNextNode()) {
      if (next->getName().getStringRef().starts_with("llvm.intr.dbg."))
        continue;
      if (isa<LLVM::UnreachableOp>(next))
        return "abort";
      return "recover";
    }
    return handlerKind;
  };

  // The source location, whose filename LLVM IR made first.
  UBSanConst filename = UBSanConst::null();
  uint64_t line = 0, column = 0;
  if (sourceFileAttr && sourceLine && sourceColumn) {
    filename = sourceFile(sourceFileAttr.getValue());
    line = static_cast<uint32_t>(sourceLine.getInt());
    column = static_cast<uint32_t>(sourceColumn.getInt());
  }
  UBSanConst srcLoc =
      UBSanConst::record({filename, UBSanConst::integer(32, line),
                          UBSanConst::integer(32, column)});
  std::optional<UBSanConst> typeDesc;
  auto getTypeDesc = [&]() {
    if (!typeDesc)
      typeDesc = typeDescriptor(typeNameAttr, typeKindAttr, typeInfoAttr);
    return *typeDesc;
  };
  uint8_t tck = tckAttr ? static_cast<uint8_t>(tckAttr.getInt()) : 0;
  auto attrLoc = [&]() {
    UBSanConst file = UBSanConst::null();
    uint64_t l = 0, c = 0;
    if (attrSourceFile && attrSourceLine && attrSourceColumn) {
      file = sourceFile(attrSourceFile.getValue());
      l = static_cast<uint32_t>(attrSourceLine.getInt());
      c = static_cast<uint32_t>(attrSourceColumn.getInt());
    }
    return UBSanConst::record(
        {file, UBSanConst::integer(32, l), UBSanConst::integer(32, c)});
  };
  auto i8 = [](uint64_t v) { return UBSanConst::integer(8, v); };
  auto i32 = [](uint64_t v) { return UBSanConst::integer(32, v); };
  auto addr = [&](const std::string &symbol) {
    return LLVM::AddressOfOp::create(builder, loc, ptrTy, symbol).getResult();
  };
  // A unary handler: `uwtable` and, if aborting, `noreturn nounwind`; its
  // call `nomerge` and `noreturn nounwind` or `nounwind`.
  auto unary = [&](llvm::StringRef realName, ArrayRef<Type> params,
                   ValueRange callArgs, bool abort) {
    LLVM::LLVMFuncOp fn = handler(realName, params);
    setHandlerAttrs(fn, abort);
    LLVM::CallOp handlerCall = call(builder, loc, fn, callArgs);
    setCallAttrs(handlerCall, abort);
    return handlerCall;
  };
  std::string suffix = handlerKind == "abort" ? "_abort" : "";
  bool abort = handlerKind == "abort";

  if (handlerName == "cfi_slowpath") {
    auto typeIdAttr = integer("cir.ubsan.cfi_cross_dso_type_id");
    Value vtableArg = args[0];
    Value vtable;
    auto p2i = vtableArg.getDefiningOp<LLVM::PtrToIntOp>();
    if (p2i)
      vtable = p2i.getArg();
    else
      vtable = LLVM::IntToPtrOp::create(builder, loc, ptrTy, vtableArg);
    Value typeId = LLVM::ConstantOp::create(
        builder, loc, i64Ty,
        builder.getI64IntegerAttr(
            typeIdAttr ? static_cast<int64_t>(typeIdAttr.getInt()) : 0));
    LLVM::CallOp slowPathCall;
    if (handlerKind == "trap") {
      LLVM::LLVMFuncOp fn = handler("__cfi_slowpath", {i64Ty, ptrTy});
      slowPathCall = call(builder, loc, fn, {typeId, vtable});
    } else {
      std::string info = data({i8(tck), srcLoc, getTypeDesc()});
      LLVM::LLVMFuncOp fn =
          handler("__cfi_slowpath_diag", {i64Ty, ptrTy, ptrTy});
      slowPathCall = call(builder, loc, fn, {typeId, vtable, addr(info)});
    }
    slowPathCall.setNoUnwind(true);
    finish(stub, slowPathCall);
    if (p2i && p2i->use_empty())
      p2i.erase();
    return;
  }

  if (handlerName == "cfi_check_fail") {
    bool noMergeCall = stub.getNoMerge() || stub->hasAttr("cir.call_nomerge");
    LLVM::LLVMFuncOp fn;
    SmallVector<Value> handlerArgs;
    if (cfiMFCallMinimalRuntime) {
      std::string realName;
      if (handlerKind == "abort")
        realName = "__ubsan_handle_cfi_check_fail_minimal_abort";
      else if (cfiMFCallPreserveAllRegs)
        realName = "__ubsan_handle_cfi_check_fail_minimal_preserve";
      else
        realName = "__ubsan_handle_cfi_check_fail_minimal";
      fn = handler(realName, {});
    } else {
      std::string realName = "__ubsan_handle_cfi_check_fail" + suffix;
      unsigned intptrWidth = cast<IntegerType>(intptrTy).getWidth();
      auto toIntPtr = [&](Value value) -> Value {
        Value converted = value;
        if (isa<LLVM::LLVMPointerType>(value.getType()))
          converted = LLVM::PtrToIntOp::create(builder, loc, intptrTy, value);
        else if (value.getType() != intptrTy) {
          unsigned width = cast<IntegerType>(value.getType()).getWidth();
          if (width < intptrWidth)
            converted = LLVM::ZExtOp::create(builder, loc, intptrTy, value);
          else
            converted = LLVM::TruncOp::create(builder, loc, intptrTy, value);
        }
        // `!nosanitize` went on the value's instruction, converted or not.
        if (Operation *def = converted.getDefiningOp())
          def->setAttr(LLVM::LLVMDialect::getNoSanitizeAttrName(),
                       builder.getUnitAttr());
        return converted;
      };
      if (args.size() == 3) {
        fn = handler(realName, {intptrTy, intptrTy, intptrTy});
        handlerArgs = {toIntPtr(args[0]), toIntPtr(args[1]), toIntPtr(args[2])};
      } else {
        fn = handler(realName, {ptrTy, intptrTy, intptrTy});
        std::string info = data({i8(tck), srcLoc, getTypeDesc()});
        Value checkedValue = toIntPtr(args[0]);
        Value validVtableOrUndef =
            tck == 5 ? LLVM::UndefOp::create(builder, loc, intptrTy).getResult()
                     : toIntPtr(args[1]);
        handlerArgs = {addr(info), checkedValue, validVtableOrUndef};
      }
      // AttributeList::get(FunctionIndex, {uwtable}) replaced every
      // attribute the declaration had.
      fn.removeNoUnwindAttr();
      fn.setPassthroughAttr(ArrayAttr::get(
          ctx, {ArrayAttr::get(ctx, {StringAttr::get(ctx, "uwtable"),
                                     StringAttr::get(ctx, "2")})}));
    }
    // setUWTableKind, and for abort setDoesNotThrow and setDoesNotReturn,
    // add to what the declaration has.
    {
      SmallVector<Attribute> passthrough;
      if (ArrayAttr existing = fn.getPassthroughAttr())
        for (Attribute a : existing) {
          auto pair = dyn_cast<ArrayAttr>(a);
          if (pair && pair.size() == 2 && isa<StringAttr>(pair[0]) &&
              cast<StringAttr>(pair[0]).getValue() == "uwtable")
            continue;
          passthrough.push_back(a);
        }
      passthrough.push_back(ArrayAttr::get(
          ctx, {StringAttr::get(ctx, "uwtable"), StringAttr::get(ctx, "2")}));
      fn.setPassthroughAttr(ArrayAttr::get(ctx, passthrough));
    }
    if (abort)
      addAbortAttrs(fn);
    LLVM::CallOp handlerCall = call(builder, loc, fn, handlerArgs);
    if (noMergeCall)
      handlerCall.setNoMerge(true);
    handlerCall.setNoUnwind(true);
    if (abort)
      handlerCall.setNoReturn(true);
    if (cfiMFCallPreserveAllRegs && cfiMFCallMinimalRuntime && !abort)
      handlerCall.setCConv(LLVM::CConv::PreserveAll);
    finish(stub, handlerCall);
    return;
  }

  Operation *handlerCall = nullptr;
  if (handlerName == "builtin_unreachable") {
    std::string info = data({srcLoc});
    handlerCall = unary("__ubsan_handle_builtin_unreachable", {ptrTy},
                        {addr(info)}, /*abort=*/true);
  } else if (handlerName == "invalid_builtin") {
    IntegerAttr checkKindAttr = integer("cir.ubsan.builtin_check_kind");
    uint8_t checkKind =
        checkKindAttr ? static_cast<uint8_t>(checkKindAttr.getInt()) : 0;
    std::string info = data({srcLoc, i8(checkKind)});
    handlerCall = unary("__ubsan_handle_invalid_builtin" + suffix, {ptrTy},
                        {addr(info)}, abort);
  } else if (handlerName == "missing_return") {
    std::string info = data({srcLoc});
    handlerCall = unary("__ubsan_handle_missing_return", {ptrTy}, {addr(info)},
                        /*abort=*/true);
  } else if (handlerName == "nonnull_return" &&
             calleeName == "__cir_ubsan_nonnull_return") {
    UBSanConst attrLocStruct = attrLoc();
    std::string info = data({attrLocStruct});
    LLVM::LLVMFuncOp fn =
        handler("__ubsan_handle_nonnull_return_v1" + suffix, {ptrTy, intptrTy});
    fn.setCConvAttr(LLVM::CConvAttr::get(ctx, runtimeCallConv));
    setHandlerAttrs(fn, abort);
    LLVM::CallOp c = call(builder, loc, fn, {addr(info), args[0]});
    setCallAttrs(c, abort);
    handlerCall = c;
  } else if (handlerName == "negate_overflow") {
    bool overflowAbort = inferOverflowHandlerKind() == "abort";
    std::string info = data({srcLoc, getTypeDesc()});
    LLVM::LLVMFuncOp fn =
        handler(std::string("__ubsan_handle_negate_overflow") +
                    (overflowAbort ? "_abort" : ""),
                {ptrTy, intptrTy});
    setHandlerAttrs(fn, overflowAbort);
    LLVM::CallOp c = call(builder, loc, fn, {addr(info), args[0]});
    c.setNoUnwind(true);
    c.setNoMerge(true);
    if (overflowAbort)
      c.setNoReturn(true);
    handlerCall = c;
  } else if (handlerName == "add_overflow" || handlerName == "sub_overflow" ||
             handlerName == "mul_overflow" ||
             handlerName == "divrem_overflow") {
    bool overflowAbort = inferOverflowHandlerKind() == "abort";
    std::string info = data({srcLoc, getTypeDesc()});
    LLVM::LLVMFuncOp fn = handler("__ubsan_handle_" + handlerName.str() +
                                      (overflowAbort ? "_abort" : ""),
                                  {ptrTy, intptrTy, intptrTy});
    setHandlerAttrs(fn, overflowAbort);
    LLVM::CallOp c = call(builder, loc, fn, {addr(info), args[0], args[1]});
    c.setNoUnwind(true);
    c.setNoMerge(true);
    if (overflowAbort)
      c.setNoReturn(true);
    handlerCall = c;
  } else if (handlerName == "type_mismatch") {
    IntegerAttr log2AlignAttr = integer("cir.ubsan.log2_alignment");
    uint8_t log2Align =
        log2AlignAttr ? static_cast<uint8_t>(log2AlignAttr.getInt()) : 1;
    std::string info = data({srcLoc, getTypeDesc(), i8(log2Align), i8(tck)});
    handlerCall = unary("__ubsan_handle_type_mismatch_v1" + suffix,
                        {ptrTy, intptrTy}, {addr(info), args[0]}, abort);
  } else if (handlerName == "load_invalid_value") {
    std::string info = data({srcLoc, getTypeDesc()});
    handlerCall = unary("__ubsan_handle_load_invalid_value" + suffix,
                        {ptrTy, intptrTy}, {addr(info), args[0]}, abort);
  } else if (handlerName == "float_cast_overflow") {
    UBSanConst srcTypeDesc = typeDescriptor(str("cir.ubsan.lhs_type_name"),
                                            integer("cir.ubsan.lhs_type_kind"),
                                            integer("cir.ubsan.lhs_type_info"));
    UBSanConst dstTypeDesc = typeDescriptor(str("cir.ubsan.rhs_type_name"),
                                            integer("cir.ubsan.rhs_type_kind"),
                                            integer("cir.ubsan.rhs_type_info"));
    std::string info = data({srcLoc, srcTypeDesc, dstTypeDesc});
    handlerCall = unary("__ubsan_handle_float_cast_overflow" + suffix,
                        {ptrTy, intptrTy}, {addr(info), args[0]}, abort);
  } else if (handlerName == "vla_bound_not_positive") {
    std::string info = data({srcLoc, getTypeDesc()});
    handlerCall = unary("__ubsan_handle_vla_bound_not_positive" + suffix,
                        {ptrTy, intptrTy}, {addr(info), args[0]}, abort);
  } else if (handlerName == "function_type_mismatch") {
    std::string info = data({srcLoc, getTypeDesc()});
    LLVM::LLVMFuncOp fn = handler(
        "__ubsan_handle_function_type_mismatch" + suffix, {ptrTy, intptrTy});
    setHandlerAttrs(fn, abort);
    LLVM::CallOp c = call(builder, loc, fn, {addr(info), args[0]});
    c.setCConv(runtimeCallConv);
    setCallAttrs(c, abort);
    handlerCall = c;
  } else if (handlerName == "nonnull_arg" &&
             calleeName == "__cir_ubsan_nonnull_arg") {
    UBSanConst attrLocStruct = attrLoc();
    std::string info = data(
        {srcLoc, attrLocStruct,
         i32(argIndexAttr ? static_cast<uint64_t>(argIndexAttr.getInt()) : 0)});
    handlerCall = unary("__ubsan_handle_nonnull_arg" + suffix, {ptrTy},
                        {addr(info)}, abort);
  } else if (handlerName == "nonnull_return" ||
             handlerName == "nullability_return") {
    UBSanConst attrLocStruct = attrLoc();
    std::string info = data({attrLocStruct});
    std::string realName = handlerName == "nullability_return"
                               ? "__ubsan_handle_nullability_return_v1"
                               : "__ubsan_handle_nonnull_return_v1";
    LLVM::LLVMFuncOp fn = handler(realName + suffix, {ptrTy, intptrTy});
    if (abort)
      addAbortAttrs(fn);
    Value infoAddr = addr(info);
    Value locAsInt = LLVM::PtrToIntOp::create(builder, loc, intptrTy, infoAddr);
    LLVM::CallOp c = call(builder, loc, fn, {infoAddr, locAsInt});
    c.setNoMerge(true);
    if (abort)
      c.setNoReturn(true);
    else
      c.setNoUnwind(true);
    handlerCall = c;
  } else if (handlerName == "shift_out_of_bounds") {
    UBSanConst lhsTypeDesc = typeDescriptor(str("cir.ubsan.lhs_type_name"),
                                            integer("cir.ubsan.lhs_type_kind"),
                                            integer("cir.ubsan.lhs_type_info"));
    UBSanConst rhsTypeDesc = typeDescriptor(str("cir.ubsan.rhs_type_name"),
                                            integer("cir.ubsan.rhs_type_kind"),
                                            integer("cir.ubsan.rhs_type_info"));
    std::string info = data({srcLoc, lhsTypeDesc, rhsTypeDesc});
    bool isAbort = calleeName == "__cir_ubsan_shift_out_of_bounds_abort";
    handlerCall = unary(std::string("__ubsan_handle_shift_out_of_bounds") +
                            (isAbort ? "_abort" : ""),
                        {ptrTy, intptrTy, intptrTy},
                        {addr(info), args[0], args[1]}, isAbort);
  } else if (handlerName == "implicit_conversion") {
    UBSanConst srcTypeDesc =
        typeDescriptor(srcTypeNameAttr, srcTypeKindAttr, srcTypeInfoAttr);
    UBSanConst dstTypeDesc =
        typeDescriptor(dstTypeNameAttr, dstTypeKindAttr, dstTypeInfoAttr);
    uint8_t checkKind =
        implicitConversionCheckKindAttr
            ? static_cast<uint8_t>(implicitConversionCheckKindAttr.getInt())
            : 0;
    std::string info =
        data({srcLoc, srcTypeDesc, dstTypeDesc, i8(checkKind), i32(0)});
    bool isAbort = calleeName == "__cir_ubsan_implicit_conversion_abort";
    handlerCall = unary(std::string("__ubsan_handle_implicit_conversion") +
                            (isAbort ? "_abort" : ""),
                        {ptrTy, intptrTy, intptrTy},
                        {addr(info), args[0], args[1]}, isAbort);
  } else if (handlerName == "out_of_bounds") {
    StringAttr indexTypeNameAttr = str("cir.ubsan.index_type_name");
    IntegerAttr indexTypeKindAttr = integer("cir.ubsan.index_type_kind");
    IntegerAttr indexTypeInfoAttr = integer("cir.ubsan.index_type_info");
    uint16_t indexTypeKind =
        indexTypeKindAttr
            ? static_cast<uint16_t>(
                  indexTypeKindAttr.getValue().zextOrTrunc(16).getZExtValue())
            : static_cast<uint16_t>(0xFFFF);
    uint16_t indexTypeInfo =
        indexTypeInfoAttr
            ? static_cast<uint16_t>(
                  indexTypeInfoAttr.getValue().zextOrTrunc(16).getZExtValue())
            : static_cast<uint16_t>(0);
    // LLVM IR made the index type's descriptor before the element type's.
    UBSanConst indexTypeDesc = typeDescriptor(
        indexTypeNameAttr ? indexTypeNameAttr.getValue() : "'unknown'",
        indexTypeKind, indexTypeInfo);
    UBSanConst elementTypeDesc = getTypeDesc();
    std::string info = data({srcLoc, elementTypeDesc, indexTypeDesc});
    handlerCall = unary("__ubsan_handle_out_of_bounds" + suffix,
                        {ptrTy, intptrTy}, {addr(info), args[0]}, abort);
  } else if (handlerName == "nonnull_arg" || handlerName == "nullability_arg") {
    handlerCall = unary("__ubsan_handle_" + handlerName.str() + suffix, {ptrTy},
                        {args[0]}, abort);
  } else if (handlerName == "pointer_overflow") {
    std::string info = data({srcLoc});
    handlerCall = unary("__ubsan_handle_pointer_overflow" + suffix,
                        {ptrTy, intptrTy, intptrTy},
                        {addr(info), args[0], args[1]}, abort);
  } else if (handlerName == "alignment_assumption") {
    StringAttr secFileAttr = str("cir.ubsan.secondary_source_file");
    IntegerAttr secLineAttr = integer("cir.ubsan.secondary_source_line");
    IntegerAttr secColAttr = integer("cir.ubsan.secondary_source_column");
    UBSanConst secSrcLoc = UBSanConst::zeroOf(srcLoc);
    if (secFileAttr && secLineAttr && secColAttr) {
      // IRBuilder::CreateGlobalString: unnamed, aligned to 1.
      std::string secFile =
          makeGlobal(UBSanConst::string(secFileAttr.getValue()),
                     /*isConstant=*/true, "", /*alignment=*/1);
      secSrcLoc =
          UBSanConst::record({UBSanConst::address(secFile),
                              i32(static_cast<uint32_t>(secLineAttr.getInt())),
                              i32(static_cast<uint32_t>(secColAttr.getInt()))});
    }
    std::string info = data({srcLoc, secSrcLoc, getTypeDesc()});
    handlerCall = unary("__ubsan_handle_alignment_assumption" + suffix,
                        {ptrTy, intptrTy, intptrTy, intptrTy},
                        {addr(info), args[0], args[1], args[2]}, abort);
  }
  if (!handlerCall) {
    madeGlobals.clear();
    madeFunctions.clear();
    return;
  }
  finish(stub, handlerCall);
}
} // namespace

void cir::direct::rewriteUBSanHandlers(mlir::ModuleOp module) {
  UBSanRewriter(module).run();
}

namespace {
/// The canonical form of a constant a global holds, to find a global with
/// the same initializer as LLVM IR's uniqued constants do.
std::optional<std::string> constantKey(Value value);

std::string typeKey(Type type) {
  std::string text;
  llvm::raw_string_ostream os(text);
  type.print(os);
  return text;
}

std::optional<std::string> constantKey(Value value) {
  Operation *def = value.getDefiningOp();
  if (!def)
    return std::nullopt;
  if (auto constant = dyn_cast<LLVM::ConstantOp>(def)) {
    if (auto str = dyn_cast<StringAttr>(constant.getValue()))
      return "s" + std::to_string(str.getValue().size()) + ":" +
             str.getValue().str();
    if (auto integer = dyn_cast<IntegerAttr>(constant.getValue()))
      return "i" + typeKey(integer.getType()) + ":" +
             std::to_string(integer.getValue().getZExtValue());
    return std::nullopt;
  }
  if (isa<LLVM::ZeroOp>(def))
    return "z" + typeKey(value.getType());
  if (auto address = dyn_cast<LLVM::AddressOfOp>(def))
    return "a" + address.getGlobalName().str();
  if (isa<LLVM::UndefOp, LLVM::InsertValueOp>(def)) {
    auto structTy = dyn_cast<LLVM::LLVMStructType>(value.getType());
    if (!structTy)
      return std::nullopt;
    SmallVector<std::optional<std::string>> fields(structTy.getBody().size());
    SmallVector<LLVM::InsertValueOp> chain;
    Value current = value;
    while (auto insert = current.getDefiningOp<LLVM::InsertValueOp>()) {
      chain.push_back(insert);
      current = insert.getContainer();
    }
    if (!current.getDefiningOp<LLVM::UndefOp>())
      return std::nullopt;
    for (LLVM::InsertValueOp insert : llvm::reverse(chain)) {
      if (insert.getPosition().size() != 1)
        return std::nullopt;
      fields[insert.getPosition()[0]] = constantKey(insert.getValue());
      if (!fields[insert.getPosition()[0]])
        return std::nullopt;
    }
    std::string key = "{";
    for (auto &field : fields) {
      if (!field)
        return std::nullopt;
      key += *field + ",";
    }
    return key + "}";
  }
  return std::nullopt;
}

std::string constantKey(const UBSanConst &c, MLIRContext *ctx) {
  switch (c.kind) {
  case UBSanConst::Int:
    return "i" + typeKey(IntegerType::get(ctx, c.width)) + ":" +
           std::to_string(c.value);
  case UBSanConst::Null:
    return "z" + typeKey(LLVM::LLVMPointerType::get(ctx));
  case UBSanConst::Address:
    return "a" + c.text;
  case UBSanConst::String:
    return "s" + std::to_string(c.text.size()) + ":" + c.text;
  case UBSanConst::Zero:
    return "z" + typeKey(c.type(ctx));
  case UBSanConst::Struct: {
    std::string key = "{";
    for (const UBSanConst &field : c.fields)
      key += constantKey(field, ctx) + ",";
    return key + "}";
  }
  }
  llvm_unreachable("unknown constant");
}

std::optional<std::string> initializerKey(LLVM::GlobalOp global) {
  if (auto str = dyn_cast_or_null<StringAttr>(global.getValueOrNull()))
    return "s" + std::to_string(str.getValue().size()) + ":" +
           str.getValue().str();
  Block *init = global.getInitializerBlock();
  if (!init)
    return std::nullopt;
  auto ret = dyn_cast<LLVM::ReturnOp>(init->getTerminator());
  if (!ret || ret.getNumOperands() != 1)
    return std::nullopt;
  return constantKey(ret.getOperand(0));
}

/// A rewrite LLVM IR did after it translated the whole module. The ops it
/// makes carry when it made them (`cir.llvm_late`), its block names are named
/// at that time, and the globals and declarations it makes carry it too
/// (`cir.llvm_late_global`, `cir.llvm_late_function`), so the translation
/// can put their uses, names and list positions where LLVM IR put them
/// (cir::direct::finishLateRewrites).
class LateRewrites {
public:
  /// Continues the times of the late rewrites that ran before
  /// (`cir.llvm_late_next`).
  explicit LateRewrites(ModuleOp module)
      : module(module), ctx(module.getContext()) {
    if (auto next = module->getAttrOfType<IntegerAttr>("cir.llvm_late_next"))
      counter = next.getInt();
  }
  ~LateRewrites() {
    if (counter)
      module->setAttr("cir.llvm_late_next",
                      IntegerAttr::get(IntegerType::get(ctx, 64), counter));
  }

  /// LLVM IR named `block` and later erased it: its names still took their
  /// numbers in the function (`cir.llvm_phantom_names`).
  void phantom(LLVM::LLVMFuncOp func, Block *block) {
    SmallVector<Attribute> names;
    if (auto existing =
            func->getAttrOfType<ArrayAttr>("cir.llvm_phantom_names"))
      llvm::append_range(names, existing);
    for (Operation &op : *block)
      if (auto name = op.getAttrOfType<ArrayAttr>("cir.llvm_block_name"))
        names.push_back(name);
    if (!names.empty())
      func->setAttr("cir.llvm_phantom_names", ArrayAttr::get(ctx, names));
  }

  /// LLVM IR replaced a value with `op`'s result (replaceAllUsesWith), which
  /// lists the uses in reverse (`cir.llvm_late_rauw`).
  void markReplacement(Operation *op) {
    op->setAttr("cir.llvm_late_rauw", UnitAttr::get(ctx));
  }

  int64_t next() { return counter++; }

  void mark(Operation *op) {
    op->setAttr("cir.llvm_late",
                IntegerAttr::get(IntegerType::get(ctx, 64), next()));
    if (auto func = op->getParentOfType<LLVM::LLVMFuncOp>())
      func->setAttr("cir.func_llvm_rewrites", UnitAttr::get(ctx));
  }

  /// Names `block`, which holds `op`, with a name LLVM IR gave it at time
  /// `when`.
  void nameBlock(Operation *op, int64_t when, llvm::StringRef name) {
    Builder builder(ctx);
    op->setAttr("cir.llvm_block_name",
                builder.getArrayAttr({builder.getI64IntegerAttr(3),
                                      builder.getI64IntegerAttr(when),
                                      builder.getI64IntegerAttr(0),
                                      builder.getStringAttr(name)}));
  }

  std::string makeGlobal(const UBSanConst &init, bool isConstant,
                         llvm::StringRef name) {
    OpBuilder builder(ctx);
    builder.setInsertionPointToEnd(module.getBody());
    std::string symbol;
    do {
      symbol = "__cir_late_data." + std::to_string(nextGlobal++);
    } while (module.lookupSymbol(symbol));
    Location loc = builder.getUnknownLoc();
    auto global =
        LLVM::GlobalOp::create(builder, loc, init.type(ctx), isConstant,
                               LLVM::Linkage::Private, symbol,
                               init.kind == UBSanConst::String
                                   ? Attribute(builder.getStringAttr(init.text))
                                   : Attribute());
    global.setUnnamedAddr(LLVM::UnnamedAddr::Global);
    if (init.kind != UBSanConst::String) {
      Block *body = builder.createBlock(&global.getInitializerRegion());
      builder.setInsertionPointToStart(body);
      LLVM::ReturnOp::create(builder, loc, init.build(builder, loc));
    }
    global->setAttr("cir.llvm_late_global",
                    builder.getArrayAttr({builder.getI64IntegerAttr(next()),
                                          builder.getStringAttr(name)}));
    return symbol;
  }

  /// A global LLVM IR declared by name, external and without initializer,
  /// unless one of that name exists.
  void externalGlobal(llvm::StringRef name, Type type) {
    if (module.lookupSymbol(name))
      return;
    OpBuilder builder(ctx);
    builder.setInsertionPointToEnd(module.getBody());
    auto global = LLVM::GlobalOp::create(
        builder, builder.getUnknownLoc(), type, /*isConstant=*/false,
        LLVM::Linkage::External, name, Attribute());
    global->setAttr("cir.llvm_late_global",
                    builder.getArrayAttr({builder.getI64IntegerAttr(next()),
                                          builder.getStringAttr(name)}));
  }

  /// getOrCreatePrivateUnnamedAddrConstant: the first constant global, in
  /// no section, with the same initializer, or a new private one.
  std::string constant(const UBSanConst &init, llvm::StringRef name) {
    std::string key = constantKey(init, ctx);
    for (auto global : module.getOps<LLVM::GlobalOp>()) {
      if (!global.getConstant() || global.getSection())
        continue;
      std::optional<std::string> existing = initializerKey(global);
      if (existing && *existing == key)
        return global.getSymName().str();
    }
    return makeGlobal(init, /*isConstant=*/true, name);
  }

  /// Module::getOrInsertFunction.
  LLVM::LLVMFuncOp function(llvm::StringRef name, Type result,
                            ArrayRef<Type> params) {
    if (auto existing = module.lookupSymbol<LLVM::LLVMFuncOp>(name))
      return existing;
    OpBuilder builder(ctx);
    builder.setInsertionPointToEnd(module.getBody());
    auto fn =
        LLVM::LLVMFuncOp::create(builder, builder.getUnknownLoc(), name,
                                 LLVM::LLVMFunctionType::get(result, params));
    fn->setAttr("cir.llvm_late_function", builder.getI64IntegerAttr(next()));
    return fn;
  }

  ModuleOp module;
  MLIRContext *ctx;

private:
  int64_t counter = 0;
  unsigned nextGlobal = 0;
};

/// Adds `uwtable`, and for an aborting handler `nounwind noreturn`, to the
/// attributes `fn` has, as setUWTableKind, setDoesNotThrow and
/// setDoesNotReturn do.
void addHandlerAttrs(LLVM::LLVMFuncOp fn, bool abort) {
  MLIRContext *ctx = fn.getContext();
  SmallVector<Attribute> passthrough;
  if (ArrayAttr existing = fn.getPassthroughAttr())
    for (Attribute a : existing) {
      auto pair = dyn_cast<ArrayAttr>(a);
      if (pair && pair.size() == 2 && isa<StringAttr>(pair[0]) &&
          cast<StringAttr>(pair[0]).getValue() == "uwtable")
        continue;
      passthrough.push_back(a);
    }
  passthrough.push_back(ArrayAttr::get(
      ctx, {StringAttr::get(ctx, "uwtable"), StringAttr::get(ctx, "2")}));
  if (abort) {
    bool hasNoReturn = llvm::any_of(passthrough, [](Attribute a) {
      auto s = dyn_cast<StringAttr>(a);
      return s && s.getValue() == "noreturn";
    });
    if (!hasNoReturn)
      passthrough.push_back(StringAttr::get(ctx, "noreturn"));
    fn.setNoUnwind(true);
  }
  fn.setPassthroughAttr(ArrayAttr::get(ctx, passthrough));
}

/// The check LLVM IR wrapped around a CFI indirect call after the module's
/// translation: a type test of the callee, a branch on it, and a block that
/// traps or reports the failure.
void rewriteCFIICall(Operation *call, LateRewrites &late,
                     const DataLayout &layout, bool crossDsoModule,
                     bool icallTrapNoMerge) {
  MLIRContext *ctx = call->getContext();
  Operation *op = call;
  auto typeIdAttr = op->getAttrOfType<StringAttr>("cir.cfi.icall.typeid");
  if (!typeIdAttr)
    return;
  auto str = [&](llvm::StringRef name) {
    return op->getAttrOfType<StringAttr>(name);
  };
  auto integer = [&](llvm::StringRef name) {
    return op->getAttrOfType<IntegerAttr>(name);
  };
  StringAttr kindAttr = str("cir.cfi.icall.kind");
  llvm::StringRef cfiKind = kindAttr ? kindAttr.getValue() : "abort";
  StringAttr testKindAttr = str("cir.cfi.icall.typetest_kind");
  bool hidden = testKindAttr && testKindAttr.getValue() == "hidden";
  bool minimal = op->hasAttr("cir.cfi.icall.minimal_runtime");
  bool preserveAllRegs = op->hasAttr("cir.cfi.icall.preserve_all_regs");
  StringAttr sourceFileAttr = str("cir.ubsan.source_file");
  IntegerAttr sourceLineAttr = integer("cir.ubsan.source_line");
  IntegerAttr sourceColumnAttr = integer("cir.ubsan.source_column");
  StringAttr typeNameAttr = str("cir.ubsan.type_name");
  IntegerAttr typeKindAttr = integer("cir.ubsan.type_kind");
  IntegerAttr typeInfoAttr = integer("cir.ubsan.type_info");
  IntegerAttr tckAttr = integer("cir.ubsan.type_check_kind");
  llvm::StringRef sourceFile = sourceFileAttr ? sourceFileAttr.getValue() : "";
  uint32_t sourceLine =
      sourceLineAttr ? static_cast<uint32_t>(sourceLineAttr.getInt()) : 0;
  uint32_t sourceColumn =
      sourceColumnAttr ? static_cast<uint32_t>(sourceColumnAttr.getInt()) : 0;
  llvm::StringRef typeName = typeNameAttr ? typeNameAttr.getValue() : "";
  uint16_t typeKind =
      typeKindAttr ? static_cast<uint16_t>(
                         typeKindAttr.getValue().zextOrTrunc(16).getZExtValue())
                   : 0xFFFF;
  uint16_t typeInfo =
      typeInfoAttr ? static_cast<uint16_t>(
                         typeInfoAttr.getValue().zextOrTrunc(16).getZExtValue())
                   : 0;
  uint8_t typeCheckKind =
      tckAttr ? static_cast<uint8_t>(
                    tckAttr.getValue().zextOrTrunc(8).getZExtValue())
              : 0;
  for (llvm::StringRef name :
       {"cir.cfi.icall.typeid", "cir.cfi.icall.kind",
        "cir.cfi.icall.typetest_kind", "cir.cfi.icall.minimal_runtime",
        "cir.cfi.icall.preserve_all_regs"})
    op->removeAttr(name);
  // LLVM IR named here the metadata kind it marked the call with, and the
  // bitcode lists the kinds in the order they were named.
  op->setAttr("cir.llvm_md_kind",
              StringAttr::get(ctx, "cir.cfi.icall.pending"));

  OpBuilder builder(call);
  Location loc = call->getLoc();
  Type ptrTy = LLVM::LLVMPointerType::get(ctx);
  Type i64Ty = IntegerType::get(ctx, 64);
  Type intptrTy = IntegerType::get(ctx, layout.getTypeSizeInBits(ptrTy));
  Type voidTy = LLVM::LLVMVoidType::get(ctx);
  // A call or an invoke: LLVM IR checked both alike.
  std::optional<llvm::StringRef> callee;
  Value calleeOperand;
  if (auto direct = dyn_cast<LLVM::CallOp>(call)) {
    callee = direct.getCallee();
    if (!callee)
      calleeOperand = direct.getCalleeOperands().front();
  } else {
    auto invoke = cast<LLVM::InvokeOp>(call);
    callee = invoke.getCallee();
    if (!callee)
      calleeOperand = invoke.getCalleeOperands().front();
  }
  Value calleePtr =
      callee ? LLVM::AddressOfOp::create(builder, loc, ptrTy, *callee)
             : calleeOperand;
  auto noSanitize = [&](Operation *made) {
    made->setAttr(LLVM::LLVMDialect::getNoSanitizeAttrName(),
                  UnitAttr::get(ctx));
    late.mark(made);
  };

  auto test = LLVM::TypeTestOp::create(builder, loc, builder.getI1Type(),
                                       calleePtr, typeIdAttr,
                                       /*constant_type_id=*/false);
  if (hidden)
    test->setAttr("cir.type_id_hidden", UnitAttr::get(ctx));
  noSanitize(test);
  // The call's `!nosanitize` moved to the check.
  op->removeAttr("cir.nosanitize");
  op->removeAttr(LLVM::LLVMDialect::getNoSanitizeAttrName());

  Block *origBlock = call->getBlock();
  Block *contBlock = origBlock->splitBlock(call);
  int64_t contName = late.next();
  // Match OGCG EmitCall: a function type with internal linkage has no
  // cross-DSO id, so its failed check is handled locally.
  bool crossDsoCFI = crossDsoModule && !hidden;
  llvm::StringRef failName =
      cfiKind == "trap"
          ? llvm::StringRef("trap")
          : (crossDsoCFI ? llvm::StringRef("cfi.slowpath")
                         : llvm::StringRef("handler.cfi_check_fail"));
  auto *failBlock = new Block();
  origBlock->getParent()->getBlocks().insert(Region::iterator(contBlock),
                                             failBlock);
  int64_t failNameAt = late.next();
  late.nameBlock(call, contName, "cont");

  builder.setInsertionPointToEnd(origBlock);
  auto branch = LLVM::CondBrOp::create(builder, loc, test, contBlock,
                                       ValueRange{}, failBlock, ValueRange{});
  branch.setBranchWeights(ArrayRef<int32_t>{1024 * 1024 - 1, 1});
  noSanitize(branch);

  builder.setInsertionPointToStart(failBlock);
  Operation *first = nullptr;
  auto keepFirst = [&](Operation *made) {
    if (!first)
      first = made;
  };
  if (cfiKind == "trap" && !crossDsoCFI) {
    auto trap = LLVM::UBSanTrap::create(
        builder, loc, TypeRange{}, ValueRange{},
        ArrayRef<NamedAttribute>{
            builder.getNamedAttr("failureKind", builder.getI8IntegerAttr(2))});
    SmallVector<Attribute> fnAttrs{StringAttr::get(ctx, "noreturn"),
                                   StringAttr::get(ctx, "nounwind")};
    if (icallTrapNoMerge)
      fnAttrs.push_back(StringAttr::get(ctx, "nomerge"));
    trap->setAttr(LLVM::LLVMDialect::getIntrinsicCallFnAttrsName(),
                  ArrayAttr::get(ctx, fnAttrs));
    noSanitize(trap);
    keepFirst(trap);
    noSanitize(LLVM::UnreachableOp::create(builder, loc));
    late.nameBlock(first, failNameAt, failName);
    return;
  }

  auto dataGlobals = [&]() {
    UBSanConst filename = UBSanConst::null();
    if (!sourceFile.empty())
      filename = UBSanConst::address(
          late.constant(UBSanConst::string(sourceFile), ".src"));
    UBSanConst srcLoc =
        UBSanConst::record({filename, UBSanConst::integer(32, sourceLine),
                            UBSanConst::integer(32, sourceColumn)});
    std::string typeDesc = late.constant(
        UBSanConst::record(
            {UBSanConst::integer(16, typeKind),
             UBSanConst::integer(16, typeInfo),
             UBSanConst::string(typeName.empty() ? llvm::StringRef("'unknown'")
                                                 : typeName)}),
        "");
    return late.makeGlobal(
        UBSanConst::record({UBSanConst::integer(8, typeCheckKind), srcLoc,
                            UBSanConst::address(typeDesc)}),
        /*isConstant=*/false, "");
  };

  if (crossDsoCFI) {
    llvm::StringRef typeIdStr = typeIdAttr.getValue();
    uint64_t crossDsoTypeId = llvm::MD5Hash(typeIdStr);
    LLVM::LLVMFuncOp fn;
    std::string info;
    if (cfiKind == "trap") {
      fn = late.function("__cfi_slowpath", voidTy, {i64Ty, ptrTy});
    } else {
      info = dataGlobals();
      fn = late.function("__cfi_slowpath_diag", voidTy, {i64Ty, ptrTy, ptrTy});
    }
    SmallVector<Value> args{
        LLVM::ConstantOp::create(
            builder, loc, i64Ty,
            builder.getI64IntegerAttr(static_cast<int64_t>(crossDsoTypeId))),
        calleePtr};
    if (!info.empty())
      args.push_back(LLVM::AddressOfOp::create(builder, loc, ptrTy, info));
    auto slowPath = LLVM::CallOp::create(builder, loc, fn, args);
    slowPath.setNoUnwind(true);
    noSanitize(slowPath);
    keepFirst(slowPath);
    noSanitize(LLVM::BrOp::create(builder, loc, ValueRange{}, contBlock));
    late.nameBlock(first, failNameAt, failName);
    return;
  }

  LLVM::LLVMFuncOp fn;
  SmallVector<Value> handlerArgs;
  bool abort = cfiKind == "abort";
  if (minimal) {
    llvm::StringRef name =
        abort ? "__ubsan_handle_cfi_check_fail_minimal_abort"
              : (preserveAllRegs
                     ? "__ubsan_handle_cfi_check_fail_minimal_preserve"
                     : "__ubsan_handle_cfi_check_fail_minimal");
    fn = late.function(name, voidTy, {});
  } else {
    std::string info = dataGlobals();
    fn = late.function(abort ? "__ubsan_handle_cfi_check_fail_abort"
                             : "__ubsan_handle_cfi_check_fail",
                       voidTy, {ptrTy, intptrTy, intptrTy});
    Value infoAddr = LLVM::AddressOfOp::create(builder, loc, ptrTy, info);
    auto calleeInt =
        LLVM::PtrToIntOp::create(builder, loc, intptrTy, calleePtr);
    noSanitize(calleeInt);
    keepFirst(calleeInt);
    Value undef = LLVM::UndefOp::create(builder, loc, intptrTy);
    handlerArgs = {infoAddr, calleeInt, undef};
  }
  addHandlerAttrs(fn, abort);
  auto handlerCall = LLVM::CallOp::create(builder, loc, fn, handlerArgs);
  if (preserveAllRegs && minimal && !abort)
    handlerCall.setCConv(LLVM::CConv::PreserveAll);
  handlerCall.setNoUnwind(true);
  handlerCall.setNoMerge(true);
  if (abort)
    handlerCall.setNoReturn(true);
  noSanitize(handlerCall);
  keepFirst(handlerCall);
  if (abort)
    noSanitize(LLVM::UnreachableOp::create(builder, loc));
  else
    noSanitize(LLVM::BrOp::create(builder, loc, ValueRange{}, contBlock));
  late.nameBlock(first, failNameAt, failName);
}

/// The check LLVM IR wrapped around a CFI virtual call after the module's
/// translation (and after the indirect calls'): a type test of the vtable,
/// or `llvm.type.checked.load` in place of the slot load, a branch on it,
/// and a block that traps or reports the failure.
void rewriteCFIVCall(Operation *call, LateRewrites &late,
                     const DataLayout &layout, bool crossDsoModule,
                     bool vcallTrapNoMerge, bool nvcallTrapNoMerge) {
  MLIRContext *ctx = call->getContext();
  Operation *op = call;
  auto typeIdAttr = op->getAttrOfType<StringAttr>("cir.virtual.typeid");
  auto kindAttr = op->getAttrOfType<StringAttr>("cir.virtual.cfi_vcall_kind");
  if (!typeIdAttr || !kindAttr)
    return;
  auto str = [&](llvm::StringRef name) {
    return op->getAttrOfType<StringAttr>(name);
  };
  auto integer = [&](llvm::StringRef name) {
    return op->getAttrOfType<IntegerAttr>(name);
  };
  bool useTypeCheckedLoad = op->hasAttr("cir.virtual.typecheckedload") ||
                            !op->hasAttr("cir.virtual.typetest_kind");
  bool hidden = op->hasAttr("cir.virtual.typeid_distinct");
  bool minimal = op->hasAttr("cir.virtual.cfi_minimal_runtime");
  bool preserveAllRegs = op->hasAttr("cir.virtual.cfi_preserve_all_regs");
  llvm::StringRef cfiKind = kindAttr.getValue();
  StringAttr sourceFileAttr = str("cir.ubsan.source_file");
  IntegerAttr sourceLineAttr = integer("cir.ubsan.source_line");
  IntegerAttr sourceColumnAttr = integer("cir.ubsan.source_column");
  StringAttr typeNameAttr = str("cir.ubsan.type_name");
  IntegerAttr typeKindAttr = integer("cir.ubsan.type_kind");
  IntegerAttr typeInfoAttr = integer("cir.ubsan.type_info");
  IntegerAttr tckAttr = integer("cir.ubsan.type_check_kind");
  llvm::StringRef sourceFile = sourceFileAttr ? sourceFileAttr.getValue() : "";
  uint32_t sourceLine =
      sourceLineAttr ? static_cast<uint32_t>(sourceLineAttr.getInt()) : 0;
  uint32_t sourceColumn =
      sourceColumnAttr ? static_cast<uint32_t>(sourceColumnAttr.getInt()) : 0;
  llvm::StringRef typeName = typeNameAttr ? typeNameAttr.getValue() : "";
  uint16_t typeKind =
      typeKindAttr ? static_cast<uint16_t>(
                         typeKindAttr.getValue().zextOrTrunc(16).getZExtValue())
                   : 0xFFFF;
  uint16_t typeInfo =
      typeInfoAttr ? static_cast<uint16_t>(
                         typeInfoAttr.getValue().zextOrTrunc(16).getZExtValue())
                   : 0;
  uint8_t typeCheckKind =
      tckAttr ? static_cast<uint8_t>(
                    tckAttr.getValue().zextOrTrunc(8).getZExtValue())
              : 0;
  // A call LLVM IR's pass passed over keeps its attributes, so the
  // translation marks it as it did.
  OperandRange args = callArgs(call);
  if (args.empty())
    return;
  unsigned thisIndex = 0;
  if (args.size() > 1)
    if (auto argAttrs = op->getAttrOfType<ArrayAttr>("arg_attrs"))
      if (auto first = dyn_cast_or_null<DictionaryAttr>(argAttrs[0]))
        if (first.contains(LLVM::LLVMDialect::getStructRetAttrName()))
          thisIndex = 1;
  Value thisArg = args[thisIndex];
  if (!isa<LLVM::LLVMPointerType>(thisArg.getType()))
    return;

  Value vtable;
  LLVM::GEPOp slotGEP;
  LLVM::LoadOp slotLoad;
  Operation *relativeSlotLoad = nullptr;
  Operation *insertPt = call;
  // A non-virtual call (cfi-nvcall) calls its function directly.
  Value calledOp = indirectCallee(call);
  if (calledOp)
    calledOp = underlying(calledOp);
  if (!calledOp) {
  } else if (auto vfnLoad = calledOp.getDefiningOp<LLVM::LoadOp>()) {
    slotLoad = vfnLoad;
    if (auto gep = underlying(vfnLoad.getAddr()).getDefiningOp<LLVM::GEPOp>()) {
      slotGEP = gep;
      if (auto vtLoad =
              underlying(gep.getBase()).getDefiningOp<LLVM::LoadOp>()) {
        vtable = vtLoad;
        insertPt = gep;
      }
    }
  } else if (auto relative = calledOp.getDefiningOp<LLVM::CallIntrinsicOp>();
             relative &&
             relative.getIntrin().starts_with("llvm.load.relative")) {
    vtable = relative.getArgs().front();
    insertPt = relative;
    relativeSlotLoad = relative;
  }

  // The type-checked load form needs the slot's constant offset, from an
  // absolute vtable's slot GEP or from a relative vtable's
  // llvm.load.relative, for which classic CodeGen uses
  // llvm.type.checked.load.relative. Any other callee takes the type-test
  // form instead of losing its check.
  std::optional<int64_t> slotOffset;
  bool relativeCheckedLoad = false;
  if (useTypeCheckedLoad) {
    if (slotGEP && slotLoad)
      slotOffset = constantOffset(slotGEP, layout);
    if (!slotOffset && relativeSlotLoad && relativeSlotLoad->hasOneUse())
      if (auto offset = cast<LLVM::CallIntrinsicOp>(relativeSlotLoad)
                            .getArgs()[1]
                            .getDefiningOp<LLVM::ConstantOp>())
        if (auto value = dyn_cast<IntegerAttr>(offset.getValue())) {
          slotOffset = static_cast<int64_t>(value.getValue().getZExtValue());
          relativeCheckedLoad = true;
        }
    if (!slotOffset)
      useTypeCheckedLoad = false;
  }
  for (llvm::StringRef name :
       {"cir.virtual.typeid", "cir.virtual.typeid_distinct",
        "cir.virtual.cfi_vcall_kind", "cir.virtual.cfi_minimal_runtime",
        "cir.virtual.cfi_preserve_all_regs", "cir.virtual.typecheckedload",
        "cir.virtual.typetest_kind"})
    op->removeAttr(name);
  // LLVM IR named here the metadata kind it marked the call with, and the
  // bitcode lists the kinds in the order they were named.
  op->setAttr("cir.llvm_md_kind",
              StringAttr::get(ctx, "cir.cfi.vcall.pending"));

  Location loc = call->getLoc();
  Type ptrTy = LLVM::LLVMPointerType::get(ctx);
  Type i1Ty = IntegerType::get(ctx, 1);
  Type i32Ty = IntegerType::get(ctx, 32);
  Type i64Ty = IntegerType::get(ctx, 64);
  Type intptrTy = IntegerType::get(ctx, layout.getTypeSizeInBits(ptrTy));
  Type voidTy = LLVM::LLVMVoidType::get(ctx);
  bool noSan = hasNoSanitize(op);
  auto made = [&](Operation *madeOp) {
    if (noSan)
      madeOp->setAttr(LLVM::LLVMDialect::getNoSanitizeAttrName(),
                      UnitAttr::get(ctx));
    late.mark(madeOp);
  };
  OpBuilder builder(insertPt);
  if (!vtable) {
    auto load = LLVM::LoadOp::create(builder, loc, ptrTy, thisArg);
    late.mark(load);
    Builder attrs(ctx);
    load->setAttr("cir.llvm_value_name",
                  attrs.getArrayAttr({attrs.getI64IntegerAttr(3),
                                      attrs.getI64IntegerAttr(late.next()),
                                      attrs.getI64IntegerAttr(0),
                                      attrs.getStringAttr("vtable")}));
    vtable = load;
  }
  auto typeTest = [&](StringAttr id, bool idHidden) {
    auto test = LLVM::TypeTestOp::create(builder, loc, i1Ty, vtable, id,
                                         /*constant_type_id=*/false);
    if (idHidden)
      test->setAttr("cir.type_id_hidden", UnitAttr::get(ctx));
    made(test);
    return test;
  };
  // A failed type-checked load is reported locally, as classic CodeGen's
  // EmitVTableTypeCheckedLoad does: never through the cross-DSO slow path.
  bool crossDsoCFI = crossDsoModule && !hidden && !useTypeCheckedLoad;
  llvm::StringRef failName =
      cfiKind == "trap"
          ? llvm::StringRef("trap")
          : (crossDsoCFI ? llvm::StringRef("cfi.slowpath")
                         : llvm::StringRef("handler.cfi_check_fail"));
  auto stripCallNoSanitize = [&] {
    op->removeAttr("cir.nosanitize");
    op->removeAttr(LLVM::LLVMDialect::getNoSanitizeAttrName());
  };

  Value checkedLoad, check, validVtable;
  if (useTypeCheckedLoad) {
    Value offsetValue = LLVM::ConstantOp::create(
        builder, loc, i32Ty,
        builder.getI32IntegerAttr(static_cast<int32_t>(*slotOffset)));
    auto resultTy = LLVM::LLVMStructType::getLiteral(ctx, {ptrTy, i1Ty});
    Operation *load =
        relativeCheckedLoad
            ? LLVM::TypeCheckedLoadRelativeOp::create(
                  builder, loc, resultTy, vtable, offsetValue, typeIdAttr,
                  /*constant_type_id=*/false)
                  .getOperation()
            : LLVM::TypeCheckedLoadOp::create(builder, loc, resultTy, vtable,
                                              offsetValue, typeIdAttr,
                                              /*constant_type_id=*/false)
                  .getOperation();
    if (hidden)
      load->setAttr("cir.type_id_hidden", UnitAttr::get(ctx));
    checkedLoad = load->getResult(0);
    auto ok = LLVM::ExtractValueOp::create(builder, loc, checkedLoad,
                                           ArrayRef<int64_t>{1});
    made(load);
    made(ok);
    check = ok;
  } else {
    check = typeTest(typeIdAttr, hidden);
    stripCallNoSanitize();
    if (cfiKind != "trap" && !crossDsoCFI)
      validVtable = typeTest(StringAttr::get(ctx, "all-vtables"), false);
  }

  Block *origBlock = call->getBlock();
  Block *contBlock = origBlock->splitBlock(call);
  int64_t contName = late.next();
  if (!useTypeCheckedLoad) {
    // The slot's address and load, or a relative vtable's llvm.load.relative,
    // run only on the success path.
    if (slotGEP)
      slotGEP->moveBefore(call);
    if (slotLoad)
      slotLoad->moveBefore(call);
    if (relativeSlotLoad && relativeSlotLoad->hasOneUse())
      relativeSlotLoad->moveBefore(call);
  }
  auto *failBlock = new Block();
  origBlock->getParent()->getBlocks().insert(Region::iterator(contBlock),
                                             failBlock);
  int64_t failNameAt = late.next();
  late.nameBlock(&contBlock->front(), contName, "cont");

  builder.setInsertionPointToEnd(origBlock);
  auto branch = LLVM::CondBrOp::create(builder, loc, check, contBlock,
                                       ValueRange{}, failBlock, ValueRange{});
  branch.setBranchWeights(ArrayRef<int32_t>{1024 * 1024 - 1, 1});
  made(branch);

  if (useTypeCheckedLoad) {
    builder.setInsertionPoint(call);
    auto checkedFn = LLVM::ExtractValueOp::create(builder, loc, checkedLoad,
                                                  ArrayRef<int64_t>{0});
    made(checkedFn);
    if (relativeCheckedLoad) {
      relativeSlotLoad->getResult(0).replaceAllUsesWith(checkedFn.getResult());
      relativeSlotLoad->erase();
    } else {
      slotLoad.getResult().replaceAllUsesWith(checkedFn.getResult());
      slotLoad->erase();
      if (slotGEP->use_empty())
        slotGEP->erase();
    }
    stripCallNoSanitize();
  }

  builder.setInsertionPointToStart(failBlock);
  Operation *first = nullptr;
  auto keepFirst = [&](Operation *madeOp) {
    if (!first)
      first = madeOp;
  };
  auto finish = [&] { late.nameBlock(first, failNameAt, failName); };
  if (cfiKind == "trap" && !crossDsoCFI) {
    auto trap = LLVM::UBSanTrap::create(
        builder, loc, TypeRange{}, ValueRange{},
        ArrayRef<NamedAttribute>{
            builder.getNamedAttr("failureKind", builder.getI8IntegerAttr(2))});
    SmallVector<Attribute> fnAttrs{StringAttr::get(ctx, "noreturn"),
                                   StringAttr::get(ctx, "nounwind")};
    if (typeCheckKind == 1 ? nvcallTrapNoMerge : vcallTrapNoMerge)
      fnAttrs.push_back(StringAttr::get(ctx, "nomerge"));
    trap->setAttr(LLVM::LLVMDialect::getIntrinsicCallFnAttrsName(),
                  ArrayAttr::get(ctx, fnAttrs));
    made(trap);
    keepFirst(trap);
    made(LLVM::UnreachableOp::create(builder, loc));
    finish();
    return;
  }

  UBSanConst filename = UBSanConst::null();
  if (!sourceFile.empty())
    filename = UBSanConst::address(
        late.constant(UBSanConst::string(sourceFile), ".src"));
  UBSanConst srcLoc =
      UBSanConst::record({filename, UBSanConst::integer(32, sourceLine),
                          UBSanConst::integer(32, sourceColumn)});
  std::string typeDesc = late.constant(
      UBSanConst::record(
          {UBSanConst::integer(16, typeKind), UBSanConst::integer(16, typeInfo),
           UBSanConst::string(typeName.empty() ? llvm::StringRef("'unknown'")
                                               : typeName)}),
      "");
  std::string info = late.makeGlobal(
      UBSanConst::record({UBSanConst::integer(8, typeCheckKind), srcLoc,
                          UBSanConst::address(typeDesc)}),
      /*isConstant=*/false, "");

  if (crossDsoCFI) {
    uint64_t crossDsoTypeId = llvm::MD5Hash(typeIdAttr.getValue());
    LLVM::LLVMFuncOp fn =
        cfiKind == "trap"
            ? late.function("__cfi_slowpath", voidTy, {i64Ty, ptrTy})
            : late.function("__cfi_slowpath_diag", voidTy,
                            {i64Ty, ptrTy, ptrTy});
    SmallVector<Value> args{
        LLVM::ConstantOp::create(
            builder, loc, i64Ty,
            builder.getI64IntegerAttr(static_cast<int64_t>(crossDsoTypeId))),
        vtable};
    if (cfiKind != "trap")
      args.push_back(LLVM::AddressOfOp::create(builder, loc, ptrTy, info));
    auto slowPath = LLVM::CallOp::create(builder, loc, fn, args);
    slowPath.setNoUnwind(true);
    made(slowPath);
    keepFirst(slowPath);
    made(LLVM::BrOp::create(builder, loc, ValueRange{}, contBlock));
    finish();
    return;
  }

  bool abort = cfiKind == "abort";
  LLVM::LLVMFuncOp fn;
  SmallVector<Value> handlerArgs;
  if (minimal) {
    fn = late.function(
        abort ? "__ubsan_handle_cfi_check_fail_minimal_abort"
              : (preserveAllRegs
                     ? "__ubsan_handle_cfi_check_fail_minimal_preserve"
                     : "__ubsan_handle_cfi_check_fail_minimal"),
        voidTy, {});
  } else {
    fn = late.function(abort ? "__ubsan_handle_cfi_check_fail_abort"
                             : "__ubsan_handle_cfi_check_fail",
                       voidTy, {ptrTy, intptrTy, intptrTy});
    if (!validVtable) {
      validVtable = typeTest(StringAttr::get(ctx, "all-vtables"), false);
      keepFirst(validVtable.getDefiningOp());
    }
    auto vtableInt = LLVM::PtrToIntOp::create(builder, loc, intptrTy, vtable);
    auto validInt = LLVM::ZExtOp::create(builder, loc, intptrTy, validVtable);
    made(vtableInt);
    made(validInt);
    keepFirst(vtableInt);
    handlerArgs = {LLVM::AddressOfOp::create(builder, loc, ptrTy, info),
                   vtableInt, validInt};
  }
  addHandlerAttrs(fn, abort);
  auto handlerCall = LLVM::CallOp::create(builder, loc, fn, handlerArgs);
  if (preserveAllRegs && minimal && !abort)
    handlerCall.setCConv(LLVM::CConv::PreserveAll);
  handlerCall.setNoUnwind(true);
  handlerCall.setNoMerge(true);
  if (abort)
    handlerCall.setNoReturn(true);
  made(handlerCall);
  keepFirst(handlerCall);
  if (abort)
    made(LLVM::UnreachableOp::create(builder, loc));
  else
    made(LLVM::BrOp::create(builder, loc, ValueRange{}, contBlock));
  finish();
}

/// The inline cache probe LLVM IR made of a UBSan vptr check
/// (`__cir_ubsan_vptr_check` with handler `dynamic_type_cache_miss`) after
/// the module's translation and the CFI checks: the vtable's hash looked up in
/// `__ubsan_vptr_type_cache`, and on a miss a trap or the handler's call.
void rewriteVptrCheck(LLVM::CallOp call, LateRewrites &late,
                      const DataLayout &layout) {
  MLIRContext *ctx = call.getContext();
  Operation *op = call;
  auto str = [&](llvm::StringRef name) {
    return op->getAttrOfType<StringAttr>(name);
  };
  auto integer = [&](llvm::StringRef name) {
    return op->getAttrOfType<IntegerAttr>(name);
  };
  StringAttr sourceFileAttr = str("cir.ubsan.source_file");
  IntegerAttr sourceLineAttr = integer("cir.ubsan.source_line");
  IntegerAttr sourceColumnAttr = integer("cir.ubsan.source_column");
  StringAttr typeNameAttr = str("cir.ubsan.type_name");
  IntegerAttr tckAttr = integer("cir.ubsan.type_check_kind");
  IntegerAttr typeHashAttr = integer("cir.ubsan.type_hash");
  StringAttr rttiNameAttr = str("cir.ubsan.rtti_name");
  StringAttr handlerKindAttr = str("cir.ubsan.handler_kind");
  llvm::StringRef sourceFile = sourceFileAttr ? sourceFileAttr.getValue() : "";
  uint32_t sourceLine =
      sourceLineAttr ? static_cast<uint32_t>(sourceLineAttr.getInt()) : 0;
  uint32_t sourceColumn =
      sourceColumnAttr ? static_cast<uint32_t>(sourceColumnAttr.getInt()) : 0;
  llvm::StringRef typeName = typeNameAttr ? typeNameAttr.getValue() : "";
  uint8_t tck = tckAttr ? static_cast<uint8_t>(tckAttr.getInt()) : 0;
  uint64_t typeHash =
      typeHashAttr ? static_cast<uint64_t>(typeHashAttr.getInt()) : 0;
  llvm::StringRef rttiName = rttiNameAttr ? rttiNameAttr.getValue() : "";
  llvm::StringRef handlerKind =
      handlerKindAttr ? handlerKindAttr.getValue() : "abort";
  ModuleOp module = late.module;

  Type ptrTy = LLVM::LLVMPointerType::get(ctx);
  unsigned ptrBits = layout.getTypeSizeInBits(ptrTy);
  Type intptrTy = IntegerType::get(ctx, ptrBits);
  Type i8Ty = IntegerType::get(ctx, 8);
  Type i32Ty = IntegerType::get(ctx, 32);
  Type i64Ty = IntegerType::get(ctx, 64);
  Type voidTy = LLVM::LLVMVoidType::get(ctx);

  UBSanConst rtti = UBSanConst::null();
  OperandRange args = call.getArgOperands();
  if (args.size() > 1) {
    Operation *def = args[1].getDefiningOp();
    if (auto address = dyn_cast_or_null<LLVM::AddressOfOp>(def))
      rtti = UBSanConst::address(address.getGlobalName());
  } else if (!rttiName.empty()) {
    if (module.lookupSymbol<LLVM::GlobalOp>(rttiName))
      rtti = UBSanConst::address(rttiName);
  }

  Location loc = call.getLoc();
  Block *origBlock = call->getBlock();
  Block *contBlock = origBlock->splitBlock(call);
  int64_t contName = late.next();
  auto *missBlock = new Block();
  origBlock->getParent()->getBlocks().insert(Region::iterator(contBlock),
                                             missBlock);
  int64_t missName = late.next();
  auto made = [&](Operation *madeOp) {
    madeOp->setAttr(LLVM::LLVMDialect::getNoSanitizeAttrName(),
                    UnitAttr::get(ctx));
    late.mark(madeOp);
    return madeOp;
  };
  OpBuilder builder(ctx);
  builder.setInsertionPointToEnd(origBlock);
  auto constant = [&](Type type, uint64_t value) -> Value {
    return LLVM::ConstantOp::create(
        builder, loc, type,
        builder.getIntegerAttr(
            type, llvm::APInt(type.getIntOrFloatBitWidth(), value)));
  };
  Value ptrAsInt = args[0];
  Value objPtr = ptrAsInt;
  if (ptrAsInt.getType() != ptrTy) {
    objPtr = LLVM::IntToPtrOp::create(builder, loc, ptrTy, ptrAsInt);
    made(objPtr.getDefiningOp());
  }
  auto vtablePtr = LLVM::LoadOp::create(builder, loc, ptrTy, objPtr);
  made(vtablePtr);
  // LLVM IR named, as it translated the check, the metadata kind it marked
  // it with; the bitcode lists kinds in the order they were named.
  (objPtr != ptrAsInt ? objPtr.getDefiningOp() : vtablePtr.getOperation())
      ->setAttr("cir.llvm_md_kind",
                StringAttr::get(ctx, "cir.ubsan.vptr.pending"));
  {
    Builder attrs(ctx);
    vtablePtr->setAttr("cir.llvm_value_name",
                       attrs.getArrayAttr({attrs.getI64IntegerAttr(3),
                                           attrs.getI64IntegerAttr(late.next()),
                                           attrs.getI64IntegerAttr(0),
                                           attrs.getStringAttr("vtable")}));
  }
  Value vtableInt =
      made(LLVM::PtrToIntOp::create(builder, loc, intptrTy, vtablePtr))
          ->getResult(0);
  Value vtable64 = vtableInt;
  if (intptrTy != i64Ty)
    vtable64 = made(LLVM::ZExtOp::create(builder, loc, i64Ty, vtableInt))
                   ->getResult(0);
  Value mixed =
      made(LLVM::MulOp::create(builder, loc, vtable64,
                               constant(i64Ty, 0xbf58476d1ce4e5b9ULL)))
          ->getResult(0);
  Value shifted =
      made(LLVM::LShrOp::create(builder, loc, mixed, constant(i64Ty, 31)))
          ->getResult(0);
  Value xored =
      made(LLVM::XOrOp::create(builder, loc, mixed, shifted))->getResult(0);
  Value hash64 =
      made(LLVM::XOrOp::create(builder, loc, constant(i64Ty, typeHash), xored))
          ->getResult(0);
  Value hash = hash64;
  if (intptrTy != i64Ty)
    hash = made(LLVM::TruncOp::create(builder, loc, intptrTy, hash64))
               ->getResult(0);

  constexpr uint64_t cacheSize = 128;
  auto hashTableTy = LLVM::LLVMArrayType::get(intptrTy, cacheSize);
  late.externalGlobal("__ubsan_vptr_type_cache", hashTableTy);
  Value slot = made(LLVM::AndOp::create(builder, loc, hash,
                                        constant(intptrTy, cacheSize - 1)))
                   ->getResult(0);
  Value cache =
      LLVM::AddressOfOp::create(builder, loc, ptrTy, "__ubsan_vptr_type_cache");
  auto slotPtr = LLVM::GEPOp::create(builder, loc, ptrTy, hashTableTy, cache,
                                     ArrayRef<LLVM::GEPArg>{0, slot},
                                     LLVM::GEPNoWrapFlags::inbounds);
  made(slotPtr);
  auto cacheVal = LLVM::LoadOp::create(builder, loc, intptrTy, slotPtr,
                                       layout.getTypeABIAlignment(ptrTy));
  made(cacheVal);
  Value equalHash =
      made(LLVM::ICmpOp::create(builder, loc, LLVM::ICmpPredicate::eq, cacheVal,
                                hash))
          ->getResult(0);
  auto branch = LLVM::CondBrOp::create(builder, loc, equalHash, contBlock,
                                       ValueRange{}, missBlock, ValueRange{});
  branch.setBranchWeights(ArrayRef<int32_t>{1024 * 1024 - 1, 1});
  made(branch);

  // The miss path has no location: LLVM IR built it with a new builder.
  Location none = UnknownLoc::get(ctx);
  builder.setInsertionPointToStart(missBlock);
  Operation *first = nullptr;
  if (handlerKind == "trap") {
    auto trap = LLVM::UBSanTrap::create(
        builder, none, TypeRange{}, ValueRange{},
        ArrayRef<NamedAttribute>{
            builder.getNamedAttr("failureKind", builder.getI8IntegerAttr(4))});
    trap->setAttr(LLVM::LLVMDialect::getIntrinsicCallFnAttrsName(),
                  ArrayAttr::get(ctx, {StringAttr::get(ctx, "nomerge"),
                                       StringAttr::get(ctx, "noreturn"),
                                       StringAttr::get(ctx, "nounwind")}));
    first = made(trap);
    made(LLVM::UnreachableOp::create(builder, none));
  } else {
    UBSanConst filename = UBSanConst::null();
    if (!sourceFile.empty())
      filename = UBSanConst::address(
          late.constant(UBSanConst::string(sourceFile), ".src"));
    UBSanConst srcLoc =
        UBSanConst::record({filename, UBSanConst::integer(32, sourceLine),
                            UBSanConst::integer(32, sourceColumn)});
    std::string typeDesc = late.constant(
        UBSanConst::record(
            {UBSanConst::integer(16, 0xFFFF), UBSanConst::integer(16, 0),
             UBSanConst::string(typeName.empty() ? llvm::StringRef("'unknown'")
                                                 : typeName)}),
        "");
    std::string info = late.makeGlobal(
        UBSanConst::record({srcLoc, UBSanConst::address(typeDesc), rtti,
                            UBSanConst::integer(8, tck)}),
        /*isConstant=*/false, "");
    LLVM::LLVMFuncOp fn = late.function(
        handlerKind == "abort" ? "__ubsan_handle_dynamic_type_cache_miss_abort"
                               : "__ubsan_handle_dynamic_type_cache_miss",
        voidTy, {ptrTy, intptrTy, intptrTy});
    // setAttributes: the handler has uwtable and nothing else.
    fn.setPassthroughAttr(ArrayAttr::get(
        ctx, {ArrayAttr::get(ctx, {StringAttr::get(ctx, "uwtable"),
                                   StringAttr::get(ctx, "2")})}));
    fn.removeArgAttrsAttr();
    fn.removeResAttrsAttr();
    Value infoAddr = LLVM::AddressOfOp::create(builder, none, ptrTy, info);
    auto handlerCall = LLVM::CallOp::create(
        builder, none, fn, ValueRange{infoAddr, ptrAsInt, hash});
    handlerCall.setNoMerge(true);
    handlerCall.setNoUnwind(true);
    first = made(handlerCall);
    made(LLVM::BrOp::create(builder, none, ValueRange{}, contBlock));
  }
  call->erase();
  late.nameBlock(&contBlock->front(), contName, "vptr.cont");
  late.nameBlock(first, missName, "handler.dynamic_type_cache_miss");
}

/// The CFI trap of a block that holds only it: `llvm.ubsantrap(2)` and
/// `unreachable`.
Operation *cfiTrapOf(Block &block) {
  if (block.getNumArguments() != 0)
    return nullptr;
  SmallVector<Operation *, 2> insts;
  for (Operation &op : block)
    if (isInstruction(&op)) {
      if (insts.size() == 2)
        return nullptr;
      insts.push_back(&op);
    }
  if (insts.size() != 2 || !isa<LLVM::UnreachableOp>(insts[1]))
    return nullptr;
  auto trap = dyn_cast<LLVM::UBSanTrap>(insts[0]);
  return trap && trap.getFailureKind() == 2 ? trap : nullptr;
}

bool hasNoMerge(Operation *trap) {
  if (trap->hasAttr("cir.call_nomerge"))
    return true;
  if (auto attrs = trap->getAttrOfType<ArrayAttr>(
          LLVM::LLVMDialect::getIntrinsicCallFnAttrsName()))
    for (Attribute attr : attrs)
      if (auto name = dyn_cast<StringAttr>(attr);
          name && name.getValue() == "nomerge")
        return true;
  return false;
}

/// OGCG keeps one CFI trap block per handler: a trap that may merge reuses it,
/// and any other trap starts a new one that later traps reuse. LLVM IR merged
/// them after the CFI checks; the locations of the traps merged into a trap
/// go with it (`cir.llvm_merged_trap_locs`), for the translation to merge as
/// LLVM IR did.
void mergeCFITraps(ModuleOp module) {
  for (auto func : module.getOps<LLVM::LLVMFuncOp>()) {
    if (func.isExternal())
      continue;
    SmallVector<Operation *> traps;
    for (Block &block : func.getBody())
      if (Operation *trap = cfiTrapOf(block))
        traps.push_back(trap);
    bool optimizeNone = func.getOptimizeNone().value_or(false);
    if (ArrayAttr passthrough = func.getPassthroughAttr())
      for (Attribute attr : passthrough)
        if (auto name = dyn_cast<StringAttr>(attr);
            name && name.getValue() == "optnone")
          optimizeNone = true;
    if (traps.empty() || optimizeNone)
      continue;
    MLIRContext *ctx = module.getContext();
    Builder builder(ctx);
    Operation *shared = nullptr;
    llvm::MapVector<Operation *, SmallVector<Attribute>> merged;
    // LLVM IR named a merged block before it erased it; its name still took
    // a number in the function's names (`cir.llvm_phantom_names`).
    SmallVector<Attribute> phantomNames;
    if (auto existing =
            func->getAttrOfType<ArrayAttr>("cir.llvm_phantom_names"))
      llvm::append_range(phantomNames, existing);
    int64_t mergeIndex = 0;
    for (Operation *trap : traps) {
      if (!shared || hasNoMerge(trap)) {
        shared = trap;
        continue;
      }
      merged[shared].push_back(LocationAttr(trap->getLoc()));
      Block *block = trap->getBlock();
      for (Operation &op : *block)
        if (auto name = op.getAttrOfType<ArrayAttr>("cir.llvm_block_name"))
          phantomNames.push_back(name);
      // Each use moved to the shared block went to the front of its use
      // list, in the order LLVM IR moved them (`cir.llvm_redirected`).
      ++mergeIndex;
      for (BlockOperand &use : llvm::make_early_inc_range(block->getUses())) {
        Operation *owner = use.getOwner();
        SmallVector<Attribute> records;
        if (auto existing =
                owner->getAttrOfType<ArrayAttr>("cir.llvm_redirected"))
          llvm::append_range(records, existing);
        records.push_back(builder.getDenseI64ArrayAttr(
            {static_cast<int64_t>(use.getOperandNumber()), mergeIndex}));
        owner->setAttr("cir.llvm_redirected", builder.getArrayAttr(records));
        use.set(shared->getBlock());
      }
      block->erase();
    }
    for (auto &[trap, locs] : merged)
      trap->setAttr("cir.llvm_merged_trap_locs", ArrayAttr::get(ctx, locs));
    if (!phantomNames.empty())
      func->setAttr("cir.llvm_phantom_names",
                    builder.getArrayAttr(phantomNames));
  }
}
} // namespace

/// Marks the ops whose LLVM IR calls an intrinsic (`cir.llvm_late_probe`):
/// where the translation reaches the first of them, LLVM IR declared an
/// intrinsic a late rewrite also calls.
static void markLateProbes(ModuleOp module) {
  UnitAttr unit = UnitAttr::get(module.getContext());
  module.walk([&](Operation *op) {
    bool callsIntrinsic =
        isa<LLVM::TypeTestOp, LLVM::UBSanTrap, LLVM::CallIntrinsicOp>(op);
    if (auto call = dyn_cast<LLVM::CallOp>(op))
      callsIntrinsic =
          call.getCallee() && call.getCallee()->starts_with("llvm.");
    if (callsIntrinsic && !op->hasAttr("cir.llvm_late"))
      op->setAttr("cir.llvm_late_probe", unit);
  });
}

void cir::direct::rewriteCFIAndVptrChecks(mlir::ModuleOp module) {
  LateRewrites late(module);
  bool crossDso = module->hasAttr("cir.cross_dso_cfi");
  bool icallTrapNoMerge = !module->hasAttr("cir.cfi.icall_merge");
  // In the order LLVM IR's pass found them: functions, then blocks and
  // calls in order. Calls and invokes alike, as classic CodeGen checks both.
  SmallVector<Operation *> calls;
  for (auto func : module.getOps<LLVM::LLVMFuncOp>())
    func.walk([&](Operation *call) {
      if (isa<LLVM::CallOp, LLVM::InvokeOp>(call) &&
          call->hasAttr("cir.cfi.icall.typeid"))
        calls.push_back(call);
    });
  // Then the virtual calls and invokes, in the same order.
  SmallVector<Operation *> vcalls;
  for (auto func : module.getOps<LLVM::LLVMFuncOp>())
    func.walk([&](Operation *call) {
      if (!isa<LLVM::CallOp, LLVM::InvokeOp>(call))
        return;
      if (call->hasAttr("cir.virtual.typeid") &&
          call->hasAttr("cir.virtual.cfi_vcall_kind") &&
          !isCallTo(call, "__cir_virtual_memptr_slot_load"))
        vcalls.push_back(call);
    });
  // Then the UBSan vptr checks, in the same order.
  SmallVector<LLVM::CallOp> vptrChecks;
  for (auto func : module.getOps<LLVM::LLVMFuncOp>())
    func.walk([&](LLVM::CallOp call) {
      auto handler = call->getAttrOfType<StringAttr>("cir.ubsan.handler_name");
      if (handler && handler.getValue() == "dynamic_type_cache_miss" &&
          isCallTo(call, "__cir_ubsan_vptr_check"))
        vptrChecks.push_back(call);
    });
  if (calls.empty() && vcalls.empty() && vptrChecks.empty()) {
    mergeCFITraps(module);
    return;
  }
  markLateProbes(module);
  DataLayout layout(module);
  for (Operation *call : calls)
    rewriteCFIICall(call, late, layout, crossDso, icallTrapNoMerge);
  bool vcallTrapNoMerge = !module->hasAttr("cir.cfi.vcall_merge");
  bool nvcallTrapNoMerge = !module->hasAttr("cir.cfi.nvcall_merge");
  for (Operation *call : vcalls)
    rewriteCFIVCall(call, late, layout, crossDso, vcallTrapNoMerge,
                    nvcallTrapNoMerge);
  mergeCFITraps(module);
  for (LLVM::CallOp call : vptrChecks)
    rewriteVptrCheck(call, late, layout);
  if (!vptrChecks.empty())
    if (auto stub =
            module.lookupSymbol<LLVM::LLVMFuncOp>("__cir_ubsan_vptr_check");
        stub && stub.isExternal() &&
        SymbolTable::symbolKnownUseEmpty(stub, module))
      stub->erase();
}

void cir::direct::rewriteTypeTestStubs(mlir::ModuleOp module) {
  SmallVector<LLVM::CallOp> stubCalls;
  module.walk([&](LLVM::CallOp call) {
    if (isCallTo(call, "__cir_type_test") &&
        call.getArgOperands().size() == 2 && call.getNumResults() == 1 &&
        call->hasAttr("cir.type_test_id"))
      stubCalls.push_back(call);
  });
  for (LLVM::CallOp call : stubCalls) {
    auto typeId = call->getAttrOfType<StringAttr>("cir.type_test_id");
    if (!typeId)
      continue;
    OpBuilder builder(call);
    // An internal type is tested against the distinct node its vtables carry
    // (`cir.type_id_hidden`); an empty identifier, with no type to share,
    // gets a distinct node of its own.
    bool hidden = call->hasAttr("cir.type_test_id_hidden");
    Attribute id = typeId;
    if (!hidden && typeId.getValue().empty())
      id = DistinctAttr::create(builder.getUnitAttr());
    // A class with forced public LTO visibility is tested with
    // `llvm.public.type.test` (`cir.type_test_public`), as classic codegen
    // does under -whole-program-vtables-test-all-calls.
    Operation *test;
    if (call->hasAttr("cir.type_test_public"))
      test = LLVM::PublicTypeTestOp::create(
          builder, call.getLoc(), builder.getI1Type(), call.getArgOperands()[0],
          id, /*constant_type_id=*/false);
    else
      test = LLVM::TypeTestOp::create(
          builder, call.getLoc(), builder.getI1Type(), call.getArgOperands()[0],
          id, /*constant_type_id=*/false);
    if (hidden)
      test->setAttr("cir.type_id_hidden", builder.getUnitAttr());
    // The stub call's argument attributes do not survive: its second
    // argument becomes the type identifier.
    // `!nosanitize` the dialect carries itself on an intrinsic op.
    for (NamedAttribute attr : call->getDiscardableAttrs()) {
      if (attr.getName() == "cir.type_test_id" ||
          attr.getName() == "cir.type_test_id_hidden" ||
          attr.getName() == "cir.type_test_public")
        continue;
      if (attr.getName() == "cir.nosanitize")
        test->setAttr(LLVM::LLVMDialect::getNoSanitizeAttrName(),
                      builder.getUnitAttr());
      else
        test->setAttr(attr.getName(), attr.getValue());
    }
    call.getResult().replaceAllUsesWith(test->getResult(0));
    call.erase();
  }
  // The translation dropped the unused stub declaration after it.
  if (auto stub = module.lookupSymbol<LLVM::LLVMFuncOp>("__cir_type_test"))
    if (stub.isExternal() && SymbolTable::symbolKnownUseEmpty(stub, module))
      stub.erase();
}

void cir::direct::rewriteInstrProfIncrements(mlir::ModuleOp module) {
  SmallVector<LLVM::CallOp> stubCalls;
  module.walk([&](LLVM::CallOp call) {
    // The translation rewrites the stub calls an OpenMP region holds, as it
    // outlines the region.
    for (Operation *parent = call->getParentOp(); parent;
         parent = parent->getParentOp())
      if (parent->getDialect() && parent->getDialect()->getNamespace() == "omp")
        return;
    if ((isCallTo(call, "__cir_instrprof_increment") ||
         isCallTo(call, "__cir_instrprof_increment_step")) &&
        call->hasAttr("cir.instrprof_func_name"))
      stubCalls.push_back(call);
  });
  for (LLVM::CallOp call : stubCalls) {
    bool isStep = isCallTo(call, "__cir_instrprof_increment_step");
    OpBuilder builder(call);
    auto increment = LLVM::CallIntrinsicOp::create(
        builder, call.getLoc(),
        builder.getStringAttr(isStep ? "llvm.instrprof.increment.step"
                                     : "llvm.instrprof.increment"),
        call.getArgOperands());
    // The call keeps the stub call's argument attributes, as
    // setCalledFunction kept them.
    if (ArrayAttr argAttrs = call.getArgAttrsAttr())
      increment.setArgAttrsAttr(argAttrs);
    if (ArrayAttr resAttrs = call.getResAttrsAttr())
      increment.setResAttrsAttr(resAttrs);
    for (NamedAttribute attr : call->getDiscardableAttrs())
      increment->setAttr(attr.getName(), attr.getValue());
    call.erase();
  }
  // The translation dropped the unused `__cir_instrprof_increment`
  // declaration after it; the `_step` one it kept.
  if (auto stub =
          module.lookupSymbol<LLVM::LLVMFuncOp>("__cir_instrprof_increment"))
    if (stub.isExternal() && SymbolTable::symbolKnownUseEmpty(stub, module))
      stub.erase();
}

void cir::direct::nameIntrinsicCalls(mlir::ModuleOp module) {
  SmallVector<LLVM::CallIntrinsicOp> calls;
  module.walk([&](LLVM::CallIntrinsicOp call) { calls.push_back(call); });
  for (LLVM::CallIntrinsicOp call : calls)
    nameIntrinsicCall(call);
}

void cir::direct::rewriteVirtualCalls(mlir::ModuleOp module) {
  DataLayout layout(module);
  for (auto func : module.getOps<LLVM::LLVMFuncOp>()) {
    SmallVector<Operation *> calls;
    func.walk([&](Operation *op) {
      if (isa<LLVM::CallOp, LLVM::InvokeOp>(op) &&
          op->hasAttr("cir.virtual.typeid"))
        calls.push_back(op);
    });
    if (calls.empty())
      continue;
    AnchoredRewrites anchored("cir.virtual.typeid_anchor");
    for (Operation *call : calls)
      rewriteVirtualCall(call, layout, anchored);
    if (anchored.nextId != 0)
      func->setAttr(kRewritesAttr, UnitAttr::get(module.getContext()));
  }
}

void cir::direct::rewriteEndCatchCleanups(mlir::ModuleOp module) {
  SymbolCacheScope symbols;
  for (auto func : module.getOps<LLVM::LLVMFuncOp>()) {
    if (!func->hasAttr(kEndCatchCleanupAttr))
      continue;
    func->removeAttr(kEndCatchCleanupAttr);
    LocalNames names;
    // Blocks a rewrite adds, before the current block's normal successor, are
    // visited too, as LLVM IR's walk of the function visits them.
    for (Block &block : func.getBody()) {
      SmallVector<LLVM::CallOp, 2> endCatchCalls;
      for (Operation &op : block)
        if (auto call = dyn_cast<LLVM::CallOp>(op);
            call && isCallTo(call, "__cxa_end_catch"))
          endCatchCalls.push_back(call);
      for (LLVM::CallOp call : endCatchCalls)
        rewriteEndCatchWithCleanupInvoke(call, names);
    }
    names.attach(func);
  }
}

/// Whether `op` calls llvm.objc.autoreleaseReturnValue.
static bool isAutoreleaseReturnValue(Operation *op) {
  constexpr llvm::StringLiteral name = "llvm.objc.autoreleaseReturnValue";
  if (auto call = dyn_cast<LLVM::CallIntrinsicOp>(op))
    return call.getIntrin() == name;
  if (auto call = dyn_cast<LLVM::CallOp>(op))
    return call.getCallee() == name;
  return false;
}

/// Points the debug records among `users` that describe `value` at poison, as
/// LLVM IR does to a record whose value is erased.
static void killDebugUses(Value value, ArrayRef<Operation *> users) {
  for (Operation *user : users) {
    if (!isDebugRecord(user))
      continue;
    for (OpOperand &operand : user->getOpOperands()) {
      if (underlying(operand.get()) != value)
        continue;
      OpBuilder builder(user);
      operand.set(LLVM::PoisonOp::create(builder, user->getLoc(),
                                         operand.get().getType()));
    }
  }
}

void cir::direct::elideReturnSlots(mlir::ModuleOp module) {
  for (auto func : module.getOps<LLVM::LLVMFuncOp>()) {
    if (func.isExternal() ||
        isa<LLVM::LLVMVoidType>(func.getFunctionType().getReturnType()))
      continue;
    Block &entry = func.getBody().front();
    // The entry block's allocas, contiguous at its top in LLVM IR, where
    // constants are no instructions.
    auto entryAllocas = [&] {
      SmallVector<LLVM::AllocaOp> allocas;
      for (Operation &op : entry) {
        if (auto alloca = dyn_cast<LLVM::AllocaOp>(op))
          allocas.push_back(alloca);
        else if (isInstruction(&op))
          break;
      }
      return allocas;
    };
    auto eraseAlloca = [](LLVM::AllocaOp alloca) {
      Operation *size = alloca.getArraySize().getDefiningOp();
      alloca.erase();
      if (size && size->use_empty())
        size->erase();
    };
    // Direct lowering can leave unused entry allocas when a scalar return is
    // threaded straight to the return.
    auto eraseWithCasts = [&](LLVM::AllocaOp alloca,
                              ArrayRef<Operation *> casts) {
      for (Operation *op : llvm::reverse(casts))
        op->erase();
      eraseAlloca(alloca);
    };
    for (LLVM::AllocaOp alloca : entryAllocas()) {
      SmallVector<Operation *> casts;
      SmallVector<Operation *> users = usersOf(alloca.getResult(), &casts);
      // A debug record is no use of the alloca in LLVM IR.
      if (llvm::all_of(users, isDebugRecord)) {
        killDebugUses(alloca.getResult(), users);
        eraseWithCasts(alloca, casts);
      }
    }
    // A return slot with one store and one load that feeds the return: return
    // the stored value instead, as classic codegen's
    // findDominatingStoreToReturnValue does.
    for (auto [index, alloca] : llvm::enumerate(entryAllocas())) {
      if (!alloca->getBlock())
        continue;
      LLVM::StoreOp store;
      LLVM::LoadOp load;
      bool canElide = true;
      SmallVector<Operation *> casts;
      SmallVector<Operation *> users = usersOf(alloca.getResult(), &casts);
      for (Operation *user : users) {
        if (isDebugRecord(user))
          continue;
        if (auto s = dyn_cast<LLVM::StoreOp>(user)) {
          if (underlying(s.getAddr()) != alloca.getResult() || store ||
              s.getVolatile_()) {
            canElide = false;
            break;
          }
          store = s;
        } else if (auto l = dyn_cast<LLVM::LoadOp>(user)) {
          if (load || l.getVolatile_()) {
            canElide = false;
            break;
          }
          load = l;
        } else {
          canElide = false;
          break;
        }
      }
      if (!canElide || !store || !load)
        continue;
      Value stored = underlying(store.getValue());
      if (index != 0 && !stored.getDefiningOp<LLVM::LoadOp>())
        continue;
      if (stored.getType() != load.getType())
        continue;
      // The load feeds the return, or the ARC autorelease-return-value call
      // that feeds it.
      SmallVector<Operation *> loadCasts;
      SmallVector<Operation *> loadUsers =
          usersOf(load.getResult(), &loadCasts);
      if (loadUsers.size() != 1)
        continue;
      Operation *autorelease = nullptr;
      auto ret = dyn_cast<LLVM::ReturnOp>(loadUsers.front());
      if (!ret) {
        autorelease = loadUsers.front();
        if (!isAutoreleaseReturnValue(autorelease) ||
            autorelease->getNumOperands() != 1)
          continue;
        SmallVector<Operation *> callUsers = usersOf(autorelease->getResult(0));
        if (callUsers.size() != 1)
          continue;
        ret = dyn_cast<LLVM::ReturnOp>(callUsers.front());
        if (!ret)
          continue;
      }
      // A phi, a block argument here, is an instruction of its block; a
      // function argument and a constant are no instruction.
      Block *valueBlock = nullptr;
      if (Operation *def = stored.getDefiningOp()) {
        if (isInstruction(def))
          valueBlock = def->getBlock();
      } else if (!cast<BlockArgument>(stored).getOwner()->isEntryBlock()) {
        valueBlock = cast<BlockArgument>(stored).getOwner();
      }
      if (valueBlock) {
        Block *block = ret->getBlock();
        llvm::SmallPtrSet<Block *, 4> seen;
        bool dominates = false;
        while (block) {
          if (block == valueBlock) {
            dominates = true;
            break;
          }
          if (!seen.insert(block).second)
            break;
          block = block->getSinglePredecessor();
        }
        if (!dominates)
          continue;
      }
      if (autorelease)
        autorelease->setOperand(0, store.getValue());
      else
        ret->setOperand(0, store.getValue());
      // `users` holds the load and the store: read it before they are erased.
      killDebugUses(alloca.getResult(), users);
      for (Operation *op : llvm::reverse(loadCasts))
        op->erase();
      load.erase();
      store.erase();
      eraseWithCasts(alloca, casts);
    }
  }
}

void cir::direct::placeCoroutinePromises(mlir::ModuleOp module) {
  // In each block, the first `llvm.coro.id` names the promise; CoroFrame
  // lays out the frame in alloca order, so the promise's alloca goes first in
  // the entry block.
  for (auto func : module.getOps<LLVM::LLVMFuncOp>()) {
    if (func.isExternal())
      continue;
    Block &entry = func.getBody().front();
    for (Block &block : func.getBody())
      for (Operation &op : block)
        if (auto coroId = dyn_cast<LLVM::CoroIdOp>(op)) {
          if (auto promise = underlying(coroId.getPromise())
                                 .getDefiningOp<LLVM::AllocaOp>()) {
            promise->moveBefore(&entry, entry.begin());
            // Its size is a constant in LLVM IR; the op that makes it comes
            // first too.
            if (Operation *size = promise.getArraySize().getDefiningOp())
              size->moveBefore(promise);
          }
          break;
        }
  }
}

void cir::direct::rewriteNamedRegisters(mlir::ModuleOp module) {
  SmallVector<LLVM::InlineAsmOp> placeholders;
  for (auto func : module.getOps<LLVM::LLVMFuncOp>())
    func.walk([&](LLVM::InlineAsmOp op) {
      llvm::StringRef text = op.getAsmString();
      if (text.starts_with("__cir_reg_read_volatile:") ||
          text.starts_with("__cir_reg_read:") ||
          text.starts_with("__cir_reg_write:"))
        placeholders.push_back(op);
    });
  if (placeholders.empty())
    return;
  LateRewrites late(module);
  for (LLVM::InlineAsmOp op : placeholders) {
    llvm::StringRef text = op.getAsmString();
    bool isVolatileRead = text.starts_with("__cir_reg_read_volatile:");
    bool isRead = isVolatileRead || text.starts_with("__cir_reg_read:");
    StringAttr reg = StringAttr::get(op.getContext(), text.split(':').second);
    OpBuilder builder(op);
    Operation *made;
    if (isRead) {
      Type type = op.getRes().getType();
      made = isVolatileRead
                 ? LLVM::ReadVolatileRegisterOp::create(builder, op.getLoc(),
                                                        type, reg)
                       .getOperation()
                 : LLVM::ReadRegisterOp::create(builder, op.getLoc(), type, reg)
                       .getOperation();
      op.getRes().replaceAllUsesWith(made->getResult(0));
      late.markReplacement(made);
    } else {
      made = LLVM::WriteRegisterOp::create(builder, op.getLoc(), reg,
                                           op.getOperands().front());
    }
    late.mark(made);
    // LLVM IR named the register's metadata in the module then.
    made->setAttr("cir.llvm_named_register", UnitAttr::get(op.getContext()));
    op->erase();
  }
}

namespace {
/// Value::stripPointerCasts: through bitcasts, address space casts and
/// all-zero GEPs.
Value stripPointerCasts(Value value) {
  while (Operation *def = value.getDefiningOp()) {
    if (isa<LLVM::BitcastOp, LLVM::AddrSpaceCastOp>(def)) {
      value = def->getOperand(0);
      continue;
    }
    if (auto gep = dyn_cast<LLVM::GEPOp>(def)) {
      bool allZero = gep.getDynamicIndices().empty();
      for (int32_t index : gep.getRawConstantIndices())
        if (index != 0 && index != LLVM::GEPOp::kDynamicIndex)
          allZero = false;
      if (allZero) {
        value = gep.getBase();
        continue;
      }
    }
    break;
  }
  return value;
}

/// What a value is in LLVM IR, so that ops that give the same LLVM IR value
/// (two `llvm.mlir.addressof` of a symbol, two equal constants) compare equal.
const void *llvmValueKey(Value value) {
  if (Operation *def = value.getDefiningOp()) {
    if (auto address = dyn_cast<LLVM::AddressOfOp>(def))
      return address.getGlobalNameAttr().getAsOpaquePointer();
    if (auto constant = dyn_cast<LLVM::ConstantOp>(def))
      return constant.getValue().getAsOpaquePointer();
    if (isa<LLVM::ZeroOp>(def))
      return value.getType().getAsOpaquePointer();
  }
  return value.getAsOpaquePointer();
}

bool isDebugOp(Operation *op) {
  return op->getName().getStringRef().starts_with("llvm.intr.dbg.");
}

/// rewriteCleanupAttrEarlyExitDispatch, which LLVM IR ran after the module:
/// the cleanup calls of a function's early exits that call the same function
/// with the same argument become one call in a shared `cleanup.dispatch`
/// block, which a `cleanup.dest.slot` switch sends on to each exit's
/// destination.
class CleanupDispatch {
public:
  CleanupDispatch(LateRewrites &late, bool useDeferCandidateID)
      : late(late), ctx(late.ctx), useDeferCandidateID(useDeferCandidateID) {}

  struct Site {
    LLVM::CallOp call;
    Operation *terminator = nullptr; // a br, or a return for _Defer
    Block *block = nullptr;
    Block *dest = nullptr;
    Value baseArg;
    Value baseCallee;
    std::optional<Location> branchLoc;
    Operation *oldBranch = nullptr;
  };

  void run(LLVM::LLVMFuncOp func) {
    llvm::StringRef attrName = useDeferCandidateID
                                   ? "cir.defer_cleanup_dispatch_candidate"
                                   : "cir.cleanup_attr_early_exit";
    llvm::StringRef kind = useDeferCandidateID
                               ? "cir.defer_cleanup_dispatch_candidate.pending"
                               : "cir.cleanup_attr_early_exit.pending";
    using Group = llvm::SmallVector<Site, 4>;
    llvm::MapVector<const void *, llvm::MapVector<const void *, Group>> oneArg;
    llvm::MapVector<const void *, Group> zeroArg;
    llvm::MapVector<
        uint64_t,
        llvm::MapVector<const void *, llvm::MapVector<const void *, Group>>>
        oneArgByID;
    llvm::MapVector<uint64_t, llvm::MapVector<const void *, Group>> zeroArgByID;
    for (Block &block : func.getBody())
      for (Operation &op : block) {
        Attribute mark = op.getAttr(attrName);
        if (!mark)
          continue;
        op.removeAttr(attrName);
        // LLVM IR named the metadata kind when it translated the call.
        op.setAttr("cir.llvm_md_kind", StringAttr::get(ctx, kind));
        std::optional<uint64_t> candidateID;
        if (useDeferCandidateID) {
          auto id = dyn_cast<IntegerAttr>(mark);
          if (!id)
            continue;
          candidateID = id.getValue().getZExtValue();
        }
        auto call = dyn_cast<LLVM::CallOp>(op);
        if (!call || call.getNumResults() != 0 ||
            call.getArgOperands().size() > 1)
          continue;
        Operation *terminator = block.getTerminator();
        auto branch = dyn_cast<LLVM::BrOp>(terminator);
        auto ret = useDeferCandidateID ? dyn_cast<LLVM::ReturnOp>(terminator)
                                       : LLVM::ReturnOp();
        if (!branch && !ret)
          continue;
        if (branch && branch.getDest()->getNumArguments() != 0)
          continue;
        if (branch) {
          bool unsupported = false;
          for (Operation *next = call->getNextNode(); next != terminator;
               next = next->getNextNode())
            if (isInstruction(next) && !isDebugOp(next) &&
                !isa<LLVM::BitcastOp, LLVM::AddrSpaceCastOp>(next)) {
              unsupported = true;
              break;
            }
          if (unsupported)
            continue;
        }
        Site site;
        site.call = call;
        site.terminator = terminator;
        site.block = &block;
        site.dest = branch ? branch.getDest() : nullptr;
        if (!call.getCallee())
          site.baseCallee = stripPointerCasts(call.getCalleeOperands().front());
        if (!call.getArgOperands().empty())
          site.baseArg = stripPointerCasts(call.getArgOperands().front());
        const void *calleeKey =
            call.getCallee()
                ? call.getCalleeAttr().getAttr().getAsOpaquePointer()
                : llvmValueKey(site.baseCallee);
        if (candidateID) {
          if (site.baseArg)
            oneArgByID[*candidateID][calleeKey][llvmValueKey(site.baseArg)]
                .push_back(site);
          else
            zeroArgByID[*candidateID][calleeKey].push_back(site);
        } else if (site.baseArg) {
          oneArg[calleeKey][llvmValueKey(site.baseArg)].push_back(site);
        } else {
          zeroArg[calleeKey].push_back(site);
        }
      }
    for (auto &entry : zeroArg)
      rewrite(func, entry.second);
    for (auto &entry : oneArg)
      for (auto &argEntry : entry.second)
        rewrite(func, argEntry.second);
    for (auto &idEntry : zeroArgByID)
      for (auto &entry : idEntry.second)
        rewrite(func, entry.second);
    for (auto &idEntry : oneArgByID)
      for (auto &entry : idEntry.second)
        for (auto &argEntry : entry.second)
          rewrite(func, argEntry.second);
  }

private:
  /// The call's attributes, as setAttributes copies them.
  static DictionaryAttr callAttributes(LLVM::CallOp call) {
    SmallVector<NamedAttribute> attrs;
    if (auto props =
            dyn_cast_or_null<DictionaryAttr>(call->getPropertiesAsAttribute()))
      for (NamedAttribute attr : props)
        if (attr.getName() != "callee" &&
            attr.getName() != "operandSegmentSizes" &&
            attr.getName() != "op_bundle_sizes")
          attrs.push_back(attr);
    return DictionaryAttr::get(call.getContext(), attrs);
  }

  bool refresh(Site &site) {
    site.block = site.call->getBlock();
    // An earlier group's rewrite may have given the call a copy of its
    // operands and erased the originals.
    LLVM::CallOp call = site.call;
    if (!call.getCallee())
      site.baseCallee = stripPointerCasts(call.getCalleeOperands().front());
    if (!call.getArgOperands().empty())
      site.baseArg = stripPointerCasts(call.getArgOperands().front());
    Operation *terminator = site.block->getTerminator();
    auto branch = dyn_cast<LLVM::BrOp>(terminator);
    auto ret = useDeferCandidateID ? dyn_cast<LLVM::ReturnOp>(terminator)
                                   : LLVM::ReturnOp();
    if (!branch && !ret)
      return false;
    site.terminator = terminator;
    if (branch) {
      if (branch.getDest()->getNumArguments() != 0)
        return false;
      site.dest = branch.getDest();
      site.branchLoc = branch.getLoc();
      site.oldBranch = branch;
    } else {
      site.dest = nullptr;
    }
    return true;
  }

  /// What the rewrite needs so that every value a destination or the shared
  /// call reads still dominates its uses once the exits reach their
  /// destinations through one shared block: the sites' nearest common
  /// dominator (over the sites the entry block reaches), and the values that
  /// would no longer dominate a use, which the rewrite clones there.
  struct Plan {
    Block *common = nullptr;
    Operation *insertBefore = nullptr;
    llvm::SetVector<Value> crossing;
    // Crossing values defined where the common dominator does not dominate,
    // computed from constants alone: the copy goes to a block that dominates
    // both the original and the common dominator.
    llvm::SetVector<Value> hoisted;
    // Values that only debug records read after the exits: a record they no
    // longer dominate gets a copy of a chain of constants, or `poison`.
    llvm::SetVector<Value> debugOnly;
    IRMapping clones;
  };

  DominanceInfo &dominance(LLVM::LLVMFuncOp func) {
    if (!dominanceInfo)
      dominanceInfo.emplace(func);
    return *dominanceInfo;
  }

  /// Whether `value` is available where `plan` clones values: defined in a
  /// reached block that dominates the common dominator, before the clones.
  bool isAvailable(DominanceInfo &dom, const Plan &plan, Value value) {
    Block *def = value.getParentBlock();
    if (!def || !dom.isReachableFromEntry(def) ||
        !dom.dominates(def, plan.common))
      return false;
    if (def != plan.common)
      return true;
    Operation *op = value.getDefiningOp();
    return !op || op->isBeforeInBlock(plan.insertBefore);
  }

  /// Whether `value` can be computed again at the common dominator: its op
  /// and those of its unavailable operands have no side effects and cannot
  /// trap there (a division only by a non-zero constant), and the rest of
  /// its operands are available. Constants and global addresses always can,
  /// and the translation folds a chain of them into the constant it folded
  /// before.
  bool isClonable(DominanceInfo &dom, const Plan &plan, Value value,
                  unsigned depth) {
    Operation *op = value.getDefiningOp();
    if (!op || depth > 16 || !isCopyable(op))
      return false;
    if (!isSafeToSpeculate(op))
      return false;
    return llvm::all_of(op->getOperands(), [&](Value operand) {
      return isAvailable(dom, plan, operand) ||
             isClonable(dom, plan, operand, depth + 1);
    });
  }

  bool planSharedBlock(LLVM::LLVMFuncOp func, llvm::ArrayRef<Site> sites,
                       Plan &plan) {
    DominanceInfo &dom = dominance(func);
    for (const Site &site : sites) {
      if (!dom.isReachableFromEntry(site.block))
        continue;
      plan.common =
          plan.common ? dom.findNearestCommonDominator(plan.common, site.block)
                      : site.block;
      if (!plan.common)
        return false;
    }
    // No site is reached, so neither is the shared block.
    if (!plan.common)
      return true;
    plan.insertBefore = plan.common->getTerminator();
    for (const Site &site : sites)
      if (site.block == plan.common)
        plan.insertBefore = site.call;
    // The copy replaces every use of the original, so it must dominate
    // them: at the common dominator only a value it dominates; a chain of
    // constants can go to a block that dominates both.
    auto need = [&](Value value) {
      if (plan.crossing.contains(value) || plan.hoisted.contains(value) ||
          isAvailable(dom, plan, value))
        return true;
      if (!isClonable(dom, plan, value, 0))
        return false;
      Block *def = value.getParentBlock();
      if (!dom.isReachableFromEntry(def) || dom.dominates(plan.common, def)) {
        plan.crossing.insert(value);
        return true;
      }
      if (!isConstantChain(value, 0))
        return false;
      plan.hoisted.insert(value);
      return true;
    };
    // A value that only debug records read keeps no exits apart, and is not
    // moved: the records it no longer dominates are fixed after the rewrite.
    auto needForDebug = [&](Value value) {
      if (plan.crossing.contains(value) || plan.hoisted.contains(value) ||
          isAvailable(dom, plan, value))
        return;
      plan.debugOnly.insert(value);
    };
    llvm::SmallPtrSet<Block *, 8> dests;
    auto check = [&](Value value, Block *def) {
      switch (readAfterExits(value, def, dests)) {
      case Read::None:
        return true;
      case Read::ByDebugRecords:
        needForDebug(value);
        return true;
      case Read::ByCode:
        return need(value);
      }
      return false;
    };
    for (const Site &site : sites) {
      if (site.baseArg && !need(site.baseArg))
        return false;
      if (site.baseCallee && !need(site.baseCallee))
        return false;
      if (!isa<LLVM::ReturnOp>(site.terminator)) {
        dests.insert(site.dest);
        continue;
      }
      for (Operation *op = site.call->getNextNode(); op; op = op->getNextNode())
        for (Value operand : op->getOperands()) {
          Operation *def = operand.getDefiningOp();
          if (def && def->getBlock() == site.block &&
              site.call->isBeforeInBlock(def))
            continue;
          if (isDebugOp(op))
            needForDebug(operand);
          else if (!need(operand))
            return false;
        }
    }
    // The blocks on a dominator chain below the first block that dominates
    // the common dominator: a value defined in one of them does not dominate
    // the shared block.
    llvm::SmallPtrSet<Block *, 16> chains;
    SmallVector<Block *, 16> chainOrder;
    auto addChain = [&](Block *start) {
      for (DominanceInfoNode *node = dom.getNode(start);
           node && !dom.dominates(node->getBlock(), plan.common);
           node = node->getIDom()) {
        if (!chains.insert(node->getBlock()).second)
          break;
        chainOrder.push_back(node->getBlock());
      }
    };
    std::optional<Liveness> liveness;
    for (const Site &site : sites) {
      if (isa<LLVM::ReturnOp>(site.terminator))
        continue;
      // A value read in a reached destination is defined in a block that
      // dominates it, and so the site's block.
      if (dom.isReachableFromEntry(site.block)) {
        addChain(site.block);
        continue;
      }
      // A site the entry block does not reach adds no path to its
      // destination, but the shared block will: the values the destination
      // reads are on the destination's own dominator chain.
      if (dom.isReachableFromEntry(site.dest)) {
        addChain(site.dest);
        continue;
      }
      // Rare: only blocks the entry does not reach lead to the destination.
      // Its live-in values come from whole-function liveness.
      if (!liveness)
        liveness.emplace(func);
      for (Value value : liveness->getLiveIn(site.dest))
        if (!check(value, value.getParentBlock()))
          return false;
    }
    // Once every exit goes through the shared block, it reaches every
    // destination; a value read on a path from one of them is crossing.
    for (Block *def : chainOrder) {
      for (Value value : def->getArguments())
        if (!check(value, def))
          return false;
      for (Operation &op : *def)
        for (Value value : op.getResults())
          if (!check(value, def))
            return false;
    }
    return true;
  }

  /// Whether a copy of `op` computes the value `op` does wherever the copy
  /// dominates its uses: a constant, an address, or arithmetic that neither
  /// has side effects nor traps where it does not run now. An op with an
  /// identity of its own, such as inline asm, a call or a freeze, is never
  /// copied.
  static bool isCopyable(Operation *op) {
    if (op->getNumResults() != 1 || op->getNumRegions() != 0 || !isPure(op))
      return false;
    if (!isa<LLVM::ConstantOp, LLVM::ZeroOp, LLVM::UndefOp, LLVM::PoisonOp,
             LLVM::AddressOfOp, LLVM::BlockAddressOp,
             LLVM::DSOLocalEquivalentOp, LLVM::GEPOp, LLVM::BitcastOp,
             LLVM::AddrSpaceCastOp, LLVM::IntToPtrOp, LLVM::PtrToIntOp,
             LLVM::SExtOp, LLVM::ZExtOp, LLVM::TruncOp, LLVM::FPExtOp,
             LLVM::FPTruncOp, LLVM::SIToFPOp, LLVM::UIToFPOp, LLVM::FPToSIOp,
             LLVM::FPToUIOp, LLVM::AddOp, LLVM::SubOp, LLVM::MulOp, LLVM::AndOp,
             LLVM::OrOp, LLVM::XOrOp, LLVM::ShlOp, LLVM::LShrOp, LLVM::AShrOp,
             LLVM::UDivOp, LLVM::SDivOp, LLVM::URemOp, LLVM::SRemOp,
             LLVM::FAddOp, LLVM::FSubOp, LLVM::FMulOp, LLVM::FDivOp,
             LLVM::FRemOp, LLVM::FNegOp, LLVM::ICmpOp, LLVM::FCmpOp,
             LLVM::SelectOp, LLVM::ExtractValueOp, LLVM::InsertValueOp,
             LLVM::ExtractElementOp, LLVM::InsertElementOp,
             LLVM::ShuffleVectorOp>(op))
      return false;
    return isSafeToSpeculate(op);
  }

  /// Whether `value` is computed, without side effects or traps, from
  /// constants and global addresses alone, so that a copy of its chain can
  /// go anywhere.
  static bool isConstantChain(Value value, unsigned depth) {
    Operation *op = value.getDefiningOp();
    if (!op || depth > 16 || !isCopyable(op))
      return false;
    if (op->getNumOperands() == 0)
      return true;
    return llvm::all_of(op->getOperands(), [&](Value operand) {
      return isConstantChain(operand, depth + 1);
    });
  }

  /// Whether `op`, which has no side effects, cannot trap where it does not
  /// run now, as llvm::isSafeToSpeculativelyExecute decides for a division:
  /// the divisor is a non-zero integer constant, and not -1 for a signed
  /// division.
  static bool isSafeToSpeculate(Operation *op) {
    if (!isa<LLVM::UDivOp, LLVM::SDivOp, LLVM::URemOp, LLVM::SRemOp>(op))
      return true;
    std::optional<llvm::APInt> divisor = integerConstant(op->getOperand(1), 0);
    if (!divisor || divisor->isZero())
      return false;
    return isa<LLVM::UDivOp, LLVM::URemOp>(op) || !divisor->isAllOnes();
  }

  /// The integer `value` is, if it is a constant or an extension or
  /// truncation of one.
  static std::optional<llvm::APInt> integerConstant(Value value,
                                                    unsigned depth) {
    auto type = dyn_cast<IntegerType>(value.getType());
    Operation *op = value.getDefiningOp();
    if (!type || !op || depth > 8)
      return std::nullopt;
    if (auto constant = dyn_cast<LLVM::ConstantOp>(op)) {
      auto attr = dyn_cast<IntegerAttr>(constant.getValue());
      if (!attr || attr.getValue().getBitWidth() != type.getWidth())
        return std::nullopt;
      return attr.getValue();
    }
    if (isa<LLVM::ZeroOp>(op))
      return llvm::APInt(type.getWidth(), 0);
    if (!isa<LLVM::ZExtOp, LLVM::SExtOp, LLVM::TruncOp>(op))
      return std::nullopt;
    std::optional<llvm::APInt> operand =
        integerConstant(op->getOperand(0), depth + 1);
    if (!operand)
      return std::nullopt;
    if (isa<LLVM::ZExtOp>(op))
      return operand->zext(type.getWidth());
    if (isa<LLVM::SExtOp>(op))
      return operand->sext(type.getWidth());
    return operand->trunc(type.getWidth());
  }

  /// Copies `value`'s whole chain of constants at `builder`'s point.
  static Value cloneConstantChain(Value value, OpBuilder &builder,
                                  IRMapping &mapping,
                                  llvm::SetVector<Operation *> *originals) {
    if (Value copy = mapping.lookupOrNull(value))
      return copy;
    Operation *op = value.getDefiningOp();
    for (Value operand : op->getOperands())
      cloneConstantChain(operand, builder, mapping, originals);
    builder.clone(*op, mapping);
    if (originals)
      originals->insert(op);
    return mapping.lookup(value);
  }

  enum class Read { None, ByDebugRecords, ByCode };

  /// How `value`, defined in `def`, is read on a path from one of `dests`
  /// that does not pass `def`: by code, only by debug records, or not at all.
  /// The walk goes backwards from its uses and stops at `def`; the blocks the
  /// first walk saw reach no destination, so the second skips them.
  static Read readAfterExits(Value value, Block *def,
                             const llvm::SmallPtrSetImpl<Block *> &dests) {
    llvm::SmallPtrSet<Block *, 16> seen;
    auto reaches = [&](bool debugUsers) {
      SmallVector<Block *, 8> worklist;
      for (Operation *user : value.getUsers()) {
        if (isDebugOp(user) != debugUsers)
          continue;
        Block *block = user->getBlock();
        if (block != def && seen.insert(block).second)
          worklist.push_back(block);
      }
      while (!worklist.empty()) {
        Block *block = worklist.pop_back_val();
        if (dests.contains(block))
          return true;
        for (Block *pred : block->getPredecessors())
          if (pred != def && seen.insert(pred).second)
            worklist.push_back(pred);
      }
      return false;
    };
    if (reaches(/*debugUsers=*/false))
      return Read::ByCode;
    return reaches(/*debugUsers=*/true) ? Read::ByDebugRecords : Read::None;
  }

  /// Clones the crossing values at the common dominator and gives every use
  /// the clone; the originals that are left unused are erased.
  void cloneCrossingValues(LLVM::LLVMFuncOp func, Plan &plan,
                           llvm::MutableArrayRef<Site> sites) {
    if (plan.crossing.empty() && plan.hoisted.empty())
      return;
    DominanceInfo &dom = dominance(func);
    OpBuilder builder(plan.insertBefore);
    IRMapping mapping;
    llvm::SetVector<Operation *> originals;
    std::function<void(Value)> cloneValue = [&](Value value) {
      if (mapping.contains(value) || isAvailable(dom, plan, value))
        return;
      Operation *op = value.getDefiningOp();
      for (Value operand : op->getOperands())
        cloneValue(operand);
      builder.clone(*op, mapping);
      originals.insert(op);
    };
    for (Value value : plan.crossing) {
      cloneValue(value);
      plan.clones.map(value, mapping.lookup(value));
    }
    // Each hoisted chain goes to the nearest block that dominates both the
    // common dominator and the original, with a copy of its own.
    for (Value value : plan.hoisted) {
      Block *at =
          dom.findNearestCommonDominator(plan.common, value.getParentBlock());
      OpBuilder hoistBuilder(at->getTerminator());
      IRMapping hoistMapping;
      plan.clones.map(value, cloneConstantChain(value, hoistBuilder,
                                                hoistMapping, &originals));
    }
    for (Value value : plan.crossing)
      value.replaceAllUsesWith(plan.clones.lookup(value));
    for (Value value : plan.hoisted)
      value.replaceAllUsesWith(plan.clones.lookup(value));
    for (Site &site : sites) {
      if (site.baseArg)
        site.baseArg = plan.clones.lookupOrDefault(site.baseArg);
      if (site.baseCallee)
        site.baseCallee = plan.clones.lookupOrDefault(site.baseCallee);
    }
    for (Operation *op : llvm::reverse(originals))
      if (op->use_empty())
        op->erase();
  }

  struct ReturnTail {
    LLVM::LoadOp load;
    bool valid = false;
  };

  static ReturnTail returnTail(Block *block) {
    SmallVector<Operation *, 2> insts;
    for (Operation &op : *block)
      if (isInstruction(&op) && !isDebugOp(&op))
        insts.push_back(&op);
    if (insts.empty())
      return {};
    if (auto ret = dyn_cast<LLVM::ReturnOp>(insts[0])) {
      if (ret.getNumOperands() != 0)
        return {};
      return {LLVM::LoadOp(), true};
    }
    auto load = dyn_cast<LLVM::LoadOp>(insts[0]);
    if (!load || load.getVolatile_() ||
        load.getOrdering() != LLVM::AtomicOrdering::not_atomic)
      return {};
    if (insts.size() < 2)
      return {};
    auto ret = dyn_cast<LLVM::ReturnOp>(insts[1]);
    if (!ret || ret.getNumOperands() != 1 || ret.getOperand(0) != load.getRes())
      return {};
    return {load, true};
  }

  static bool sameReturnTails(Block *a, Block *b) {
    ReturnTail lhs = returnTail(a), rhs = returnTail(b);
    if (!lhs.valid || !rhs.valid)
      return false;
    if (static_cast<bool>(lhs.load) != static_cast<bool>(rhs.load))
      return false;
    if (!lhs.load)
      return true;
    return lhs.load.getType() == rhs.load.getType() &&
           llvmValueKey(stripPointerCasts(lhs.load.getAddr())) ==
               llvmValueKey(stripPointerCasts(rhs.load.getAddr())) &&
           lhs.load.getAlignment() == rhs.load.getAlignment() &&
           lhs.load.getOrdering() == rhs.load.getOrdering() &&
           lhs.load.getSyncscope() == rhs.load.getSyncscope();
  }

  void name(Operation *op, llvm::StringRef attr, int64_t when,
            llvm::StringRef text) {
    Builder b(ctx);
    op->setAttr(
        attr, b.getArrayAttr({b.getI64IntegerAttr(3), b.getI64IntegerAttr(when),
                              b.getI64IntegerAttr(0), b.getStringAttr(text)}));
  }

  void rewrite(LLVM::LLVMFuncOp func, llvm::SmallVectorImpl<Site> &sites) {
    if (sites.size() < 2)
      return;
    LLVM::CallOp repCall = sites.front().call;
    DictionaryAttr repAttrs = callAttributes(repCall);
    LLVM::LLVMFunctionType fnType = repCall.getCalleeFunctionType();
    for (Site &site : sites)
      if (site.call.getArgOperands().size() !=
              repCall.getArgOperands().size() ||
          site.call.getCalleeFunctionType() != fnType ||
          site.call.getCConv() != repCall.getCConv() ||
          callAttributes(site.call) != repAttrs ||
          (!repCall.getArgOperands().empty() &&
           site.call.getArgOperands().front().getType() !=
               repCall.getArgOperands().front().getType()))
        return;
    for (Site &site : sites)
      if (!refresh(site))
        return;
    Plan plan;
    if (!planSharedBlock(func, sites, plan))
      return;
    plan.debugOnly.remove_if([&](Value value) {
      return plan.crossing.contains(value) || plan.hoisted.contains(value);
    });
    cloneCrossingValues(func, plan, sites);

    // Each returning site's tail becomes a block of its own.
    for (Site &site : sites) {
      if (!isa<LLVM::ReturnOp>(site.terminator))
        continue;
      Operation *splitPoint = site.call->getNextNode();
      site.branchLoc = splitPoint->getLoc();
      site.oldBranch = nullptr;
      int64_t when = late.next();
      site.dest = site.block->splitBlock(splitPoint);
      Operation *first = &site.dest->front();
      name(first, "cir.llvm_block_name", when, "cleanup.return");
      // The split's branch, which the rewrite replaces below.
      OpBuilder builder = OpBuilder::atBlockEnd(site.block);
      site.terminator =
          LLVM::BrOp::create(builder, *site.branchLoc, ValueRange{}, site.dest);
    }

    Block *sharedReturnDest = nullptr;
    if (useDeferCandidateID && llvm::all_of(sites, [](const Site &site) {
          return site.oldBranch == nullptr;
        })) {
      Block *repDest = sites.front().dest;
      if (llvm::all_of(llvm::drop_begin(sites), [&](const Site &site) {
            return sameReturnTails(repDest, site.dest);
          }))
        sharedReturnDest = repDest;
    }

    Type i32Ty = IntegerType::get(ctx, 32);
    Location none = UnknownLoc::get(ctx);
    llvm::MapVector<Block *, unsigned> destIDs;
    Value destSlot;
    Block *unreachableBlock = nullptr;
    Region &body = func.getBody();
    if (!sharedReturnDest) {
      for (const Site &site : sites)
        destIDs.try_emplace(site.dest, destIDs.size());
      // getFirstNonPHIOrDbgOrAlloca of the entry block.
      Block &entry = body.front();
      Operation *insertBefore = entry.getTerminator();
      for (Operation &op : entry) {
        if (!isInstruction(&op) || isDebugOp(&op))
          continue;
        if (auto alloca = dyn_cast<LLVM::AllocaOp>(op))
          if (alloca.getArraySize().getDefiningOp<LLVM::ConstantOp>())
            continue;
        insertBefore = &op;
        break;
      }
      OpBuilder builder(insertBefore);
      Value one = LLVM::ConstantOp::create(builder, none, i32Ty,
                                           builder.getI32IntegerAttr(1));
      auto alloca = LLVM::AllocaOp::create(
          builder, none, LLVM::LLVMPointerType::get(ctx), i32Ty, one, 4);
      late.mark(alloca);
      name(alloca, "cir.llvm_value_name", late.next(), "cleanup.dest.slot");
      destSlot = alloca;

      unreachableBlock = new Block();
      body.push_back(unreachableBlock);
      builder.setInsertionPointToStart(unreachableBlock);
      int64_t when = late.next();
      auto unreachable = LLVM::UnreachableOp::create(builder, none);
      late.mark(unreachable);
      name(unreachable, "cir.llvm_block_name", when, "cleanup.unreachable");
    }

    auto *cleanupBlock = new Block();
    body.getBlocks().insert(Region::iterator(sharedReturnDest
                                                 ? sharedReturnDest
                                                 : unreachableBlock),
                            cleanupBlock);
    int64_t cleanupName = late.next();
    OpBuilder builder = OpBuilder::atBlockBegin(cleanupBlock);
    auto sharedCall = cast<LLVM::CallOp>(builder.clone(*repCall));
    // A new call: it has no name, anchor or time of its own.
    SmallVector<StringAttr> dropped;
    for (NamedAttribute attr : sharedCall->getDiscardableAttrs())
      if (attr.getName().getValue().starts_with("cir.llvm_") ||
          attr.getName() == "cir.virtual.typeid_anchor")
        dropped.push_back(attr.getName());
    for (StringAttr attr : dropped)
      sharedCall->removeAttr(attr);
    if (!repCall.getCallee())
      sharedCall->setOperand(0, sites.front().baseCallee);
    if (!repCall.getArgOperands().empty())
      sharedCall.getArgOperandsMutable()[0].set(sites.front().baseArg);
    late.mark(sharedCall);
    name(sharedCall, "cir.llvm_block_name", cleanupName, "cleanup.dispatch");
    if (sharedReturnDest) {
      late.mark(LLVM::BrOp::create(builder, repCall.getLoc(), ValueRange{},
                                   sharedReturnDest));
    } else {
      int64_t when = late.next();
      auto destValue = LLVM::LoadOp::create(builder, none, i32Ty, destSlot, 4);
      late.mark(destValue);
      name(destValue, "cir.llvm_value_name", when, "cleanup.dest");
      SmallVector<int32_t> caseValues;
      SmallVector<Block *> caseDests;
      SmallVector<ValueRange> caseOperands;
      for (auto &[dest, id] : destIDs) {
        caseValues.push_back(static_cast<int32_t>(id));
        caseDests.push_back(dest);
        caseOperands.push_back(ValueRange{});
      }
      late.mark(LLVM::SwitchOp::create(builder, none, destValue,
                                       unreachableBlock, ValueRange{},
                                       caseValues, caseDests, caseOperands));
    }

    for (Site &site : sites) {
      Location branchLoc = site.branchLoc ? *site.branchLoc : none;
      LLVM::LoopAnnotationAttr loop;
      if (auto oldBranch = dyn_cast_or_null<LLVM::BrOp>(site.oldBranch))
        loop = oldBranch.getLoopAnnotationAttr();
      while (&site.block->back() != site.call.getOperation())
        site.block->back().erase();
      site.call->erase();
      OpBuilder blockBuilder = OpBuilder::atBlockEnd(site.block);
      if (destSlot) {
        Value id = LLVM::ConstantOp::create(
            blockBuilder, none, i32Ty,
            blockBuilder.getI32IntegerAttr(
                static_cast<int32_t>(destIDs.lookup(site.dest))));
        late.mark(LLVM::StoreOp::create(blockBuilder, none, id, destSlot, 4));
      }
      auto newBranch = LLVM::BrOp::create(blockBuilder, branchLoc, ValueRange{},
                                          cleanupBlock);
      if (loop)
        newBranch.setLoopAnnotationAttr(loop);
      late.mark(newBranch);
    }

    // The next group sees this one's shared block. MLIR keeps the
    // construction of its dominator trees to itself: building one here would
    // instantiate a second copy of it in clang's link.
    dominance(func).invalidate(&body);

    // A debug record that its value no longer dominates takes a copy of the
    // value's chain of constants right before it, which the translation folds
    // as it folded the original, or loses the value, as LLVM's own passes do.
    for (Value value : plan.debugOnly)
      for (OpOperand &use : llvm::make_early_inc_range(value.getUses())) {
        Operation *user = use.getOwner();
        if (!isDebugOp(user) || dominance(func).dominates(value, user))
          continue;
        OpBuilder recordBuilder(user);
        Value replacement;
        if (isConstantChain(value, 0)) {
          IRMapping recordMapping;
          replacement = cloneConstantChain(value, recordBuilder, recordMapping,
                                           /*originals=*/nullptr);
        } else {
          replacement = LLVM::PoisonOp::create(recordBuilder, user->getLoc(),
                                               value.getType());
        }
        use.set(replacement);
      }

    if (sharedReturnDest)
      for (Site &site : llvm::drop_begin(sites))
        if (site.dest->use_empty()) {
          late.phantom(func, site.dest);
          site.dest->erase();
        }
  }

  LateRewrites &late;
  MLIRContext *ctx;
  bool useDeferCandidateID;
  // The function's dominance, kept current across the groups' rewrites.
  std::optional<DominanceInfo> dominanceInfo;
};
} // namespace

void cir::direct::foldCleanupDispatches(mlir::ModuleOp module) {
  bool any = false;
  module.walk([&](Operation *op) {
    if (op->hasAttr("cir.cleanup_attr_early_exit") ||
        op->hasAttr("cir.defer_cleanup_dispatch_candidate"))
      any = true;
  });
  if (!any)
    return;
  LateRewrites late(module);
  for (bool useDeferCandidateID : {false, true})
    for (auto func : module.getOps<LLVM::LLVMFuncOp>())
      if (!func.isExternal())
        CleanupDispatch(late, useDeferCandidateID).run(func);
}

//===----------------------------------------------------------------------===//
// lowerExpectToBranchWeights
//===----------------------------------------------------------------------===//

namespace {

std::optional<llvm::APInt> constantIntOf(Value value);

/// The floating-point constant `value` is in LLVM IR, if it is one: a
/// constant, or a negation or conversion that IRBuilder's constant folder
/// folds into one.
std::optional<llvm::APFloat> constantFloatOf(Value value) {
  value = underlying(value);
  Operation *def = value.getDefiningOp();
  auto type = dyn_cast<FloatType>(value.getType());
  if (!def || !type || !foldsToConstant(def))
    return std::nullopt;
  if (auto constant = dyn_cast<LLVM::ConstantOp>(def)) {
    auto attr = dyn_cast<FloatAttr>(constant.getValue());
    if (!attr || attr.getType() != type)
      return std::nullopt;
    return attr.getValue();
  }
  if (isa<LLVM::FNegOp>(def)) {
    std::optional<llvm::APFloat> operand = constantFloatOf(def->getOperand(0));
    if (operand)
      operand->changeSign();
    return operand;
  }
  if (isa<LLVM::FPExtOp, LLVM::FPTruncOp>(def)) {
    std::optional<llvm::APFloat> operand = constantFloatOf(def->getOperand(0));
    if (!operand)
      return std::nullopt;
    bool losesInfo;
    operand->convert(type.getFloatSemantics(),
                     llvm::APFloat::rmNearestTiesToEven, &losesInfo);
    return operand;
  }
  if (isa<LLVM::SIToFPOp, LLVM::UIToFPOp>(def)) {
    std::optional<llvm::APInt> operand = constantIntOf(def->getOperand(0));
    if (!operand)
      return std::nullopt;
    llvm::APFloat result(type.getFloatSemantics());
    result.convertFromAPInt(*operand, isa<LLVM::SIToFPOp>(def),
                            llvm::APFloat::rmNearestTiesToEven);
    return result;
  }
  return std::nullopt;
}

/// The integer constant `value` is in LLVM IR, if it is one: a constant, or
/// arithmetic or a conversion that IRBuilder's constant folder folds into one.
/// What folds to poison is no constant integer.
std::optional<llvm::APInt> constantIntOf(Value value) {
  value = underlying(value);
  Operation *def = value.getDefiningOp();
  auto type = dyn_cast<IntegerType>(value.getType());
  if (!def || !type || !foldsToConstant(def))
    return std::nullopt;
  unsigned width = type.getWidth();
  if (auto constant = dyn_cast<LLVM::ConstantOp>(def)) {
    auto attr = dyn_cast<IntegerAttr>(constant.getValue());
    if (!attr || attr.getValue().getBitWidth() != width)
      return std::nullopt;
    return attr.getValue();
  }
  if (isa<LLVM::ZeroOp>(def))
    return llvm::APInt(width, 0);
  if (isa<LLVM::PtrToIntOp>(def)) {
    if (!underlying(def->getOperand(0)).getDefiningOp<LLVM::ZeroOp>())
      return std::nullopt;
    return llvm::APInt(width, 0);
  }
  if (isa<LLVM::FPToSIOp, LLVM::FPToUIOp>(def)) {
    std::optional<llvm::APFloat> operand = constantFloatOf(def->getOperand(0));
    if (!operand)
      return std::nullopt;
    llvm::APSInt result(width, isa<LLVM::FPToUIOp>(def));
    bool isExact;
    if (operand->convertToInteger(result, llvm::APFloat::rmTowardZero,
                                  &isExact) == llvm::APFloat::opInvalidOp)
      return std::nullopt;
    return llvm::APInt(result);
  }
  if (isa<LLVM::ZExtOp, LLVM::SExtOp, LLVM::TruncOp>(def)) {
    std::optional<llvm::APInt> operand = constantIntOf(def->getOperand(0));
    if (!operand)
      return std::nullopt;
    if (isa<LLVM::ZExtOp>(def))
      return operand->zext(width);
    if (isa<LLVM::SExtOp>(def))
      return operand->sext(width);
    return operand->trunc(width);
  }
  if (auto select = dyn_cast<LLVM::SelectOp>(def)) {
    std::optional<llvm::APInt> condition = constantIntOf(select.getCondition());
    if (!condition)
      return std::nullopt;
    return constantIntOf(condition->isOne() ? select.getTrueValue()
                                            : select.getFalseValue());
  }
  if (auto cmp = dyn_cast<LLVM::FCmpOp>(def)) {
    std::optional<llvm::APFloat> lhs = constantFloatOf(cmp.getLhs());
    std::optional<llvm::APFloat> rhs = constantFloatOf(cmp.getRhs());
    if (!lhs || !rhs)
      return std::nullopt;
    // The LLVM dialect numbers the predicates as LLVM does.
    auto predicate = static_cast<llvm::CmpInst::Predicate>(
        static_cast<uint64_t>(cmp.getPredicate()));
    return llvm::APInt(1, llvm::FCmpInst::compare(*lhs, *rhs, predicate));
  }
  if (def->getNumOperands() != 2)
    return std::nullopt;
  std::optional<llvm::APInt> lhs = constantIntOf(def->getOperand(0));
  std::optional<llvm::APInt> rhs = constantIntOf(def->getOperand(1));
  if (!lhs || !rhs || lhs->getBitWidth() != rhs->getBitWidth())
    return std::nullopt;
  if (auto cmp = dyn_cast<LLVM::ICmpOp>(def)) {
    bool result;
    switch (cmp.getPredicate()) {
    case LLVM::ICmpPredicate::eq:
      result = *lhs == *rhs;
      break;
    case LLVM::ICmpPredicate::ne:
      result = *lhs != *rhs;
      break;
    case LLVM::ICmpPredicate::slt:
      result = lhs->slt(*rhs);
      break;
    case LLVM::ICmpPredicate::sle:
      result = lhs->sle(*rhs);
      break;
    case LLVM::ICmpPredicate::sgt:
      result = lhs->sgt(*rhs);
      break;
    case LLVM::ICmpPredicate::sge:
      result = lhs->sge(*rhs);
      break;
    case LLVM::ICmpPredicate::ult:
      result = lhs->ult(*rhs);
      break;
    case LLVM::ICmpPredicate::ule:
      result = lhs->ule(*rhs);
      break;
    case LLVM::ICmpPredicate::ugt:
      result = lhs->ugt(*rhs);
      break;
    case LLVM::ICmpPredicate::uge:
      result = lhs->uge(*rhs);
      break;
    }
    return llvm::APInt(1, result);
  }
  if (lhs->getBitWidth() != width)
    return std::nullopt;
  if (isa<LLVM::AddOp>(def))
    return *lhs + *rhs;
  if (isa<LLVM::SubOp>(def))
    return *lhs - *rhs;
  if (isa<LLVM::MulOp>(def))
    return *lhs * *rhs;
  if (isa<LLVM::AndOp>(def))
    return *lhs & *rhs;
  if (isa<LLVM::OrOp>(def))
    return *lhs | *rhs;
  if (isa<LLVM::XOrOp>(def))
    return *lhs ^ *rhs;
  if (isa<LLVM::ShlOp, LLVM::LShrOp, LLVM::AShrOp>(def)) {
    if (rhs->uge(width))
      return std::nullopt;
    unsigned amount = rhs->getZExtValue();
    if (isa<LLVM::ShlOp>(def))
      return lhs->shl(amount);
    if (isa<LLVM::LShrOp>(def))
      return lhs->lshr(amount);
    return lhs->ashr(amount);
  }
  if (isa<LLVM::UDivOp, LLVM::URemOp>(def)) {
    if (rhs->isZero())
      return std::nullopt;
    return isa<LLVM::UDivOp>(def) ? lhs->udiv(*rhs) : lhs->urem(*rhs);
  }
  if (isa<LLVM::SDivOp, LLVM::SRemOp>(def)) {
    if (rhs->isZero() || (lhs->isMinSignedValue() && rhs->isAllOnes()))
      return std::nullopt;
    return isa<LLVM::SDivOp>(def) ? lhs->sdiv(*rhs) : lhs->srem(*rhs);
  }
  return std::nullopt;
}

/// A call of `llvm.expect` or `llvm.expect.with.probability`.
struct ExpectCall {
  Operation *op;
  Value value;
  Value expected;
  std::optional<double> probability;
};

std::optional<ExpectCall> asExpectCall(Operation *op) {
  if (auto expect = dyn_cast_or_null<LLVM::ExpectOp>(op))
    return ExpectCall{op, expect.getVal(), expect.getExpected(), std::nullopt};
  if (auto expect = dyn_cast_or_null<LLVM::ExpectWithProbabilityOp>(op))
    return ExpectCall{op, expect.getVal(), expect.getExpected(),
                      expect.getProb().convertToDouble()};
  return std::nullopt;
}

/// The expect call `value` is in LLVM IR, if it is one.
std::optional<ExpectCall> expectCallOf(Value value) {
  return asExpectCall(underlying(value).getDefiningOp());
}

/// The value of LowerExpectIntrinsic's option `name`, a `cl::opt<uint32_t>`,
/// where it is linked in.
uint32_t lowerExpectOption(llvm::StringRef name, uint32_t defaultValue) {
  auto &options = llvm::cl::getRegisteredOptions();
  auto it = options.find(name);
  if (it == options.end())
    return defaultValue;
  return static_cast<llvm::cl::opt<uint32_t> *>(it->second)->getValue();
}

/// LowerExpectIntrinsic's weights of the likely and the unlikely successor of
/// a branch with `branchCount` successors.
std::pair<uint32_t, uint32_t> expectWeights(const ExpectCall &call,
                                            int branchCount) {
  if (!call.probability)
    return {lowerExpectOption("likely-branch-weight", 2000),
            lowerExpectOption("unlikely-branch-weight", 1)};
  double trueProb = *call.probability;
  double falseProb = (1.0 - trueProb) / (branchCount - 1);
  auto likely = static_cast<uint32_t>(
      std::ceil((trueProb * (double)(INT32_MAX - 1)) + 1.0));
  auto unlikely = static_cast<uint32_t>(
      std::ceil((falseProb * (double)(INT32_MAX - 1)) + 1.0));
  return {likely, unlikely};
}

/// Sets the `!prof` weights of a branch, switch or select.
void setExpectWeights(Operation *op, llvm::ArrayRef<uint32_t> weights) {
  SmallVector<int32_t> values;
  for (uint32_t weight : weights)
    values.push_back(static_cast<int32_t>(weight));
  auto attr = DenseI32ArrayAttr::get(op->getContext(), values);
  if (auto branch = dyn_cast<LLVM::CondBrOp>(op))
    branch.setBranchWeightsAttr(attr);
  else if (auto switchOp = dyn_cast<LLVM::SwitchOp>(op))
    switchOp.setBranchWeightsAttr(attr);
  else
    cast<LLVM::SelectOp>(op).setBranchWeightsAttr(attr);
}

/// `ExpectedValue->getZExtValue()` of a release build of LLVM: the low 64
/// bits.
uint64_t zextValue(const llvm::APInt &value) {
  return value.getBitWidth() <= 64 ? value.getZExtValue()
                                   : value.extractBitsAsZExtValue(64, 0);
}

bool handleSwitchExpect(LLVM::SwitchOp switchOp) {
  std::optional<ExpectCall> call = expectCallOf(switchOp.getValue());
  if (!call)
    return false;
  std::optional<llvm::APInt> expected = constantIntOf(call->expected);
  if (!expected)
    return false;
  unsigned numCases = switchOp.getCaseDestinations().size();
  auto [likely, unlikely] = expectWeights(*call, numCases + 1);
  SmallVector<uint32_t, 16> weights(numCases + 1, unlikely);
  unsigned index = 0;
  if (auto caseValues = switchOp.getCaseValuesAttr())
    for (auto [i, caseValue] :
         llvm::enumerate(caseValues.getValues<llvm::APInt>()))
      if (caseValue.getBitWidth() == expected->getBitWidth() &&
          caseValue == *expected) {
        index = i + 1;
        break;
      }
  weights[index] = likely;
  switchOp.getValueMutable().assign(call->value);
  setExpectWeights(switchOp, weights);
  return true;
}

/// A conditional branch or select on an expect call, or on an equality
/// comparison of one with a constant.
bool handleBrSelExpect(Operation *op, OpOperand &condition) {
  Value conditionValue = underlying(condition.get());
  auto cmp = conditionValue.getDefiningOp<LLVM::ICmpOp>();
  std::optional<ExpectCall> call;
  bool predicateIsEq = false;
  std::optional<llvm::APInt> cmpConstant;
  if (!cmp) {
    call = expectCallOf(conditionValue);
  } else {
    LLVM::ICmpPredicate predicate = cmp.getPredicate();
    if (predicate != LLVM::ICmpPredicate::ne &&
        predicate != LLVM::ICmpPredicate::eq)
      return false;
    predicateIsEq = predicate == LLVM::ICmpPredicate::eq;
    cmpConstant = constantIntOf(cmp.getRhs());
    if (!cmpConstant)
      return false;
    call = expectCallOf(cmp.getLhs());
  }
  if (!call)
    return false;

  uint64_t valueComparedTo = 0;
  if (cmpConstant) {
    if (cmpConstant->getBitWidth() > 64)
      return false;
    valueComparedTo = cmpConstant->getZExtValue();
  }

  std::optional<llvm::APInt> expected = constantIntOf(call->expected);
  if (!expected)
    return false;

  auto [likely, unlikely] = expectWeights(*call, 2);
  SmallVector<uint32_t, 2> weights;
  if ((zextValue(*expected) == valueComparedTo) == predicateIsEq)
    weights = {likely, unlikely};
  else
    weights = {unlikely, likely};

  if (cmp)
    cmp.getLhsMutable().assign(call->value);
  else
    condition.set(call->value);
  setExpectWeights(op, weights);
  return true;
}

/// Whether the translation gives edge `successor` of `terminator` a block of
/// its own (ensureDistinctSuccessors): its block has arguments, and an
/// earlier successor of the terminator goes to the same block.
bool isForwardedEdge(Operation *terminator, unsigned successor) {
  Block *block = terminator->getSuccessor(successor);
  if (block->getNumArguments() == 0)
    return false;
  for (unsigned i = 0; i < successor; ++i)
    if (terminator->getSuccessor(i) == block)
      return true;
  return false;
}

/// An incoming edge of a phi from the terminator of `pred`, and the value it
/// passes. The block the translation gives a forwarded edge passes the value
/// on through a phi of its own.
struct PhiEdge {
  Block *pred;
  bool forwarded;
  Value value;
};

/// The value that edge `successor` of `terminator` passes to argument `index`
/// of its block, as the translation finds it for the phi.
Value phiSourceValue(Operation *terminator, unsigned successor,
                     unsigned index) {
  auto branch = dyn_cast<BranchOpInterface>(terminator);
  if (!branch)
    return {};
  SuccessorOperands operands = branch.getSuccessorOperands(successor);
  if (operands.size() <= index || operands.isOperandProduced(index))
    return index < terminator->getNumResults() ? terminator->getResult(index)
                                               : Value();
  return operands[index];
}

/// The incoming edges of the phi of `arg`, in the order the translation
/// gives them (connectPHINodes): by `llvm.phi_positions`, then in reverse
/// block order, each terminator's successors last to first; or by
/// `llvm.phi_arg_positions` where every edge gives this phi a position.
/// `blockIndex` numbers the blocks of the region once.
SmallVector<PhiEdge>
phiIncoming(BlockArgument arg, llvm::DenseMap<Block *, unsigned> &blockIndex) {
  Block *block = arg.getOwner();
  unsigned index = arg.getArgNumber();
  struct Edge {
    Operation *owner;
    unsigned blockIndex;
    unsigned successor;
    int64_t position;
    DenseI32ArrayAttr argPositions;
  };
  SmallVector<Edge> edges;
  for (BlockOperand &use : block->getUses()) {
    Operation *owner = use.getOwner();
    int64_t position = std::numeric_limits<int64_t>::max();
    if (auto attr = owner->getAttrOfType<DenseI32ArrayAttr>(
            LLVM::LLVMDialect::getPhiPositionsAttrName());
        attr && use.getOperandNumber() < attr.size() &&
        attr[use.getOperandNumber()] >= 0)
      position = attr[use.getOperandNumber()];
    DenseI32ArrayAttr argPositions;
    if (auto attr = owner->getAttrOfType<ArrayAttr>(
            LLVM::LLVMDialect::getPhiArgPositionsAttrName());
        attr && use.getOperandNumber() < attr.size())
      argPositions = dyn_cast<DenseI32ArrayAttr>(attr[use.getOperandNumber()]);
    edges.push_back({owner, 0, use.getOperandNumber(), position, argPositions});
  }
  if (edges.size() > 1) {
    if (blockIndex.empty())
      for (auto [i, regionBlock] : llvm::enumerate(*block->getParent()))
        blockIndex[&regionBlock] = i;
    for (Edge &edge : edges)
      edge.blockIndex = blockIndex.lookup(edge.owner->getBlock());
    llvm::stable_sort(edges, [](const Edge &a, const Edge &b) {
      if (a.position != b.position)
        return a.position < b.position;
      return std::make_pair(a.blockIndex, a.successor) >
             std::make_pair(b.blockIndex, b.successor);
    });
  }
  SmallVector<std::pair<int32_t, const Edge *>> own;
  for (const Edge &edge : edges) {
    if (!edge.argPositions || index >= edge.argPositions.size() ||
        edge.argPositions[index] < 0)
      break;
    own.emplace_back(edge.argPositions[index], &edge);
  }
  SmallVector<const Edge *> order;
  if (own.size() == edges.size() && !own.empty()) {
    llvm::stable_sort(own, llvm::less_first());
    for (auto &entry : own)
      order.push_back(entry.second);
  } else {
    for (const Edge &edge : edges)
      order.push_back(&edge);
  }
  SmallVector<PhiEdge> incoming;
  for (const Edge *edge : order)
    incoming.push_back({edge->owner->getBlock(),
                        isForwardedEdge(edge->owner, edge->successor),
                        phiSourceValue(edge->owner, edge->successor, index)});
  return incoming;
}

/// The conditional branch that ends `block`, or else the one that ends its
/// single predecessor.
LLVM::CondBrOp dominatingConditional(Block *block) {
  if (auto branch = dyn_cast<LLVM::CondBrOp>(block->getTerminator()))
    return branch;
  block = block->getSinglePredecessor();
  if (!block)
    return {};
  return dyn_cast<LLVM::CondBrOp>(block->getTerminator());
}

/// Where the value an expect call expects comes from a phi, through zext,
/// sext and xor with a constant: weights the branch that leads to each
/// incoming constant that contradicts the expected value as unlikely.
void handlePhiDef(const ExpectCall &call,
                  llvm::DenseMap<Block *, unsigned> &blockIndex) {
  std::optional<llvm::APInt> expectedPhiValue = constantIntOf(call.expected);
  if (!expectedPhiValue)
    return;
  bool expectedValueIsLikely = true;
  if (call.probability)
    expectedValueIsLikely = *call.probability > 0.5;

  Value value = underlying(call.value);
  SmallVector<Operation *, 4> operations;
  while (true) {
    if (auto arg = dyn_cast<BlockArgument>(value);
        arg && !arg.getOwner()->isEntryBlock())
      break;
    Operation *def = value.getDefiningOp();
    if (!def || foldsToConstant(def))
      return;
    if (isa<LLVM::ZExtOp, LLVM::SExtOp>(def)) {
      operations.push_back(def);
      value = underlying(def->getOperand(0));
      continue;
    }
    auto xorOp = dyn_cast<LLVM::XOrOp>(def);
    if (!xorOp || !constantIntOf(xorOp.getRhs()))
      return;
    operations.push_back(def);
    value = underlying(xorOp.getLhs());
  }

  auto applyOperations = [&](llvm::APInt result) -> std::optional<llvm::APInt> {
    for (Operation *op : llvm::reverse(operations)) {
      auto type = dyn_cast<IntegerType>(op->getResult(0).getType());
      if (!type)
        return std::nullopt;
      if (auto xorOp = dyn_cast<LLVM::XOrOp>(op)) {
        llvm::APInt mask = *constantIntOf(xorOp.getRhs());
        if (mask.getBitWidth() != result.getBitWidth())
          return std::nullopt;
        result ^= mask;
      } else if (isa<LLVM::ZExtOp>(op)) {
        result = result.zext(type.getWidth());
      } else {
        result = result.sext(type.getWidth());
      }
    }
    return result;
  };

  auto phi = cast<BlockArgument>(value);
  auto phiType = dyn_cast<IntegerType>(phi.getType());
  if (!phiType)
    return;
  Block *phiBlock = phi.getOwner();
  for (const PhiEdge &edge : phiIncoming(phi, blockIndex)) {
    if (edge.forwarded || !edge.value)
      continue;
    std::optional<llvm::APInt> constant = constantIntOf(edge.value);
    if (!constant)
      continue;
    // The translation zero-extends or truncates an incoming value whose type
    // is not the phi's.
    std::optional<llvm::APInt> currentPhiValue =
        applyOperations(constant->zextOrTrunc(phiType.getWidth()));
    if (!currentPhiValue ||
        currentPhiValue->getBitWidth() != expectedPhiValue->getBitWidth())
      continue;
    if (expectedValueIsLikely == (*expectedPhiValue == *currentPhiValue))
      continue;

    LLVM::CondBrOp branch = dominatingConditional(edge.pred);
    if (!branch)
      continue;

    // Whether the edge comes through successor `succ` of the branch. No
    // other edge comes through a forwarded successor's block.
    auto isOpndComingFromSuccessor = [&](unsigned succ) {
      if (isForwardedEdge(branch, succ))
        return false;
      Block *succBlock = branch->getSuccessor(succ);
      return edge.pred == succBlock ||
             (edge.pred == branch->getBlock() && succBlock == phiBlock);
    };
    auto [likely, unlikely] = expectWeights(call, 2);
    if (!expectedValueIsLikely)
      std::swap(likely, unlikely);

    if (isOpndComingFromSuccessor(1))
      setExpectWeights(branch, {likely, unlikely});
    else if (isOpndComingFromSuccessor(0))
      setExpectWeights(branch, {unlikely, likely});
  }
}

/// Whether `from` reaches `to` through unconditional branches alone, each to
/// a block without arguments that has no other predecessor.
bool fallsInto(Block *from, Block *to) {
  llvm::SmallPtrSet<Block *, 4> seen;
  while (from != to) {
    auto branch = dyn_cast<LLVM::BrOp>(from->getTerminator());
    if (!branch)
      return false;
    Block *next = branch.getDest();
    if (next->getNumArguments() != 0 || next->getSinglePredecessor() != from ||
        !seen.insert(next).second)
      return false;
    from = next;
  }
  return true;
}

/// LowerExpectIntrinsic on one function.
void lowerExpectIntrinsics(LLVM::LLVMFuncOp func) {
  // ClangIR's flattening puts a switch in a block of its own, which the block
  // that computes its condition branches to. Classic codegen emits both in
  // one block, where LowerExpectIntrinsic sees the expect call before it
  // removes it. Handle those switches first, and only there, as
  // LowerExpectIntrinsic handles each terminator once.
  llvm::SmallPtrSet<Operation *, 4> handledSwitches;
  for (Block &block : func.getBody()) {
    auto switchOp = dyn_cast<LLVM::SwitchOp>(block.getTerminator());
    if (!switchOp)
      continue;
    std::optional<ExpectCall> call = expectCallOf(switchOp.getValue());
    if (call && call->op->getBlock() != &block &&
        call->op->getParentRegion() == block.getParent() &&
        fallsInto(call->op->getBlock(), &block) && handleSwitchExpect(switchOp))
      handledSwitches.insert(switchOp);
  }

  llvm::SetVector<Operation *> expectedValues;
  llvm::DenseMap<Block *, unsigned> blockIndex;
  for (Block &block : func.getBody()) {
    Operation *terminator = block.getTerminator();
    if (auto branch = dyn_cast<LLVM::CondBrOp>(terminator))
      handleBrSelExpect(branch, branch->getOpOperand(0));
    else if (auto switchOp = dyn_cast<LLVM::SwitchOp>(terminator);
             switchOp && !handledSwitches.contains(switchOp))
      handleSwitchExpect(switchOp);

    // Backwards, so that a select sees the expect call it uses before the
    // call is removed.
    for (Operation &op : llvm::make_early_inc_range(llvm::reverse(block))) {
      if (auto select = dyn_cast<LLVM::SelectOp>(op)) {
        handleBrSelExpect(select, select->getOpOperand(0));
        continue;
      }
      std::optional<ExpectCall> call = asExpectCall(&op);
      if (!call)
        continue;
      handlePhiDef(*call, blockIndex);
      if (Operation *def = call->expected.getDefiningOp();
          def && foldsToConstant(def))
        expectedValues.insert(def);
      op.getResult(0).replaceAllUsesWith(call->value);
      op.erase();
    }
  }

  // The expected values are constants in LLVM IR, which leave nothing behind
  // when their last use goes. Here they are ops.
  SmallVector<Operation *> worklist(expectedValues.begin(),
                                    expectedValues.end());
  llvm::SmallPtrSet<Operation *, 8> erased;
  while (!worklist.empty()) {
    Operation *op = worklist.pop_back_val();
    if (erased.contains(op) || !op->use_empty() || !foldsToConstant(op))
      continue;
    for (Value operand : op->getOperands())
      if (Operation *def = operand.getDefiningOp())
        worklist.push_back(def);
    erased.insert(op);
    op->erase();
  }
}

} // namespace

void cir::direct::lowerExpectToBranchWeights(mlir::ModuleOp module) {
  for (auto func : module.getOps<LLVM::LLVMFuncOp>())
    if (!func.isExternal())
      lowerExpectIntrinsics(func);
}

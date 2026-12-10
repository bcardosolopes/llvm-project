//===- ContainerStateAnalysis.cpp - Facts about string and vector objects -===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ContainerStateAnalysis.h"
#include "StdLibraryModel.h"

#include "mlir/Analysis/DataFlow/ConstantPropagationAnalysis.h"
#include "mlir/Analysis/DataFlow/DeadCodeAnalysis.h"
#include "mlir/Analysis/DataFlow/DenseAnalysis.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclCXX.h"
#include "clang/CIR/Interfaces/CIRLoopOpInterface.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"

#define DEBUG_TYPE "cir-container-state"

using namespace mlir;
using namespace mlir::dataflow;

namespace cir::stdlib {

/// The families whose objects the analysis tracks: strings and growable
/// sequences, of a model the passes may rely on (isAudited).
static bool isTrackedKind(StdFamily family) {
  StdKind kind = getKind(family);
  return (kind == StdKind::String || kind == StdKind::Sequence) &&
         isAudited(family);
}

//===----------------------------------------------------------------------===//
// Structure helpers
//===----------------------------------------------------------------------===//

bool ContainerStateAnalysis::isInExceptionRegion(mlir::Operation *op) {
  for (mlir::Region *r = op->getParentRegion(); r;
       r = r->getParentOp()->getParentRegion()) {
    mlir::Operation *parent = r->getParentOp();
    if (auto call = mlir::dyn_cast<cir::CallOp>(parent))
      if (&call.getCleanup() == r)
        return true;
    if (auto tryOp = mlir::dyn_cast<cir::TryOp>(parent))
      if (r != &tryOp.getTryRegion())
        return true;
    if (auto scope = mlir::dyn_cast<cir::CleanupScopeOp>(parent))
      if (r == &scope.getCleanup())
        return true;
    if (mlir::isa<cir::FuncOp>(parent))
      return false;
  }
  return false;
}

//===----------------------------------------------------------------------===//
// Break and continue
//===----------------------------------------------------------------------===//

/// A case that is a direct child of a switch whose region is one block of
/// cases and its yield (as `cir::hasUnmodeledControlFlow` requires).
static bool isCaseOfFlatSwitch(cir::CaseOp caseOp) {
  auto sw = mlir::dyn_cast_or_null<cir::SwitchOp>(caseOp->getParentOp());
  if (!sw || !llvm::hasSingleElement(sw.getBody()))
    return false;
  return llvm::all_of(sw.getBody().front(), [](mlir::Operation &op) {
    return mlir::isa<cir::CaseOp, cir::YieldOp>(op);
  });
}

mlir::Operation *getContainerJumpTarget(mlir::Operation *jump) {
  if (!mlir::isa<cir::BreakOp, cir::ContinueOp>(jump))
    return nullptr;
  bool isBreak = mlir::isa<cir::BreakOp>(jump);
  mlir::Operation *child = jump;
  mlir::Operation *parent = jump->getParentOp();
  // Leaving these runs nothing: a cir.scope without a cleanup region, the
  // arms of an if or a ternary, and the body of a cir.cleanup.scope. CIRGen
  // emits the normal-path cleanups inline before the jump
  // (emitCleanupsForEarlyExit); the cleanup region of a cir.cleanup.scope
  // runs only on unwinding (FlattenCFG reaches it from the landing pad
  // alone). A scope's own cleanup region runs on every exit: not modeled.
  for (; parent; child = parent, parent = parent->getParentOp()) {
    if (auto scope = mlir::dyn_cast<cir::ScopeOp>(parent)) {
      if (!scope.getCleanupRegion().empty())
        return nullptr;
      continue;
    }
    if (auto cleanup = mlir::dyn_cast<cir::CleanupScopeOp>(parent)) {
      if (child->getParentRegion() != &cleanup.getBody())
        return nullptr;
      continue;
    }
    if (mlir::isa<cir::IfOp, cir::TernaryOp>(parent))
      continue;
    break;
  }
  if (!parent)
    return nullptr;
  if (auto loop = mlir::dyn_cast<cir::LoopOpInterface>(parent)) {
    if (child->getParentRegion() != &loop.getBody())
      return nullptr;
    // A continue goes to the step region, or to the condition when the loop
    // has none; a region without a block has no entry to go to.
    mlir::Region *next =
        loop.maybeGetStep() ? loop.maybeGetStep() : &loop.getCond();
    if (!isBreak && next->empty())
      return nullptr;
    return parent;
  }
  if (!isBreak)
    return nullptr;
  if (auto caseOp = mlir::dyn_cast<cir::CaseOp>(parent))
    return isCaseOfFlatSwitch(caseOp) ? caseOp->getParentOp() : nullptr;
  // Directly in a switch region, as the dialect models it.
  if (mlir::isa<cir::SwitchOp>(parent) && child == jump)
    return parent;
  return nullptr;
}

static bool hasExtraAttr(mlir::Operation *op, llvm::StringRef name) {
  auto extra = op->getAttrOfType<cir::ExtraFuncAttributesAttr>("extra_attrs");
  return extra && extra.getElements().contains(name);
}

bool hasUnmodeledControlFlowForContainers(mlir::Operation *op) {
  mlir::WalkResult result = op->walk([](mlir::Operation *inner) {
    if (mlir::isa<cir::GotoOp, cir::LabelOp, cir::IndirectBrOp, cir::EhSetjmpOp,
                  cir::EhLongjmpOp>(inner))
      return mlir::WalkResult::interrupt();
    if (auto call = mlir::dyn_cast<cir::CallOp>(inner)) {
      if (hasExtraAttr(call, "returns_twice"))
        return mlir::WalkResult::interrupt();
      if (!call.isIndirect())
        if (auto callee =
                mlir::SymbolTable::lookupNearestSymbolFrom<cir::FuncOp>(
                    call, call.getCalleeAttr()))
          if (hasExtraAttr(callee, "returns_twice"))
            return mlir::WalkResult::interrupt();
    }
    if (auto sw = mlir::dyn_cast<cir::SwitchOp>(inner)) {
      llvm::SmallVector<cir::CaseOp> cases;
      sw.collectCases(cases);
      for (cir::CaseOp c : cases)
        if (!isCaseOfFlatSwitch(c))
          return mlir::WalkResult::interrupt();
    }
    if (mlir::isa<cir::BreakOp, cir::ContinueOp>(inner) &&
        !getContainerJumpTarget(inner))
      return mlir::WalkResult::interrupt();
    return mlir::WalkResult::advance();
  });
  return result.wasInterrupted();
}

namespace {

/// Every block is live, and the predecessors of region entries and region
/// branch results are exactly what the region-branch interfaces name, plus
/// the edge that skips a cir.if without an else region (cir::IfOp does not
/// name it), plus the edges of nested breaks and continues: from a break to
/// the point after its loop or switch, and from a continue to the entry of
/// its loop's step region, or of its condition when the loop has no step.
/// Replaces MLIR's dead code analysis, which would also enter successor
/// regions that have no block (an empty cir.scope).
class StructuralLiveness : public mlir::DataFlowAnalysis {
public:
  explicit StructuralLiveness(mlir::DataFlowSolver &solver)
      : DataFlowAnalysis(solver) {
    // Like DeadCodeAnalysis: the solver must know the anchor kind before a
    // CFG edge between blocks of a multi-block region is created.
    registerAnchorKind<CFGEdge>();
  }

  LogicalResult initialize(mlir::Operation *top) override {
    top->walk([&](mlir::Operation *op) {
      // A break or continue nested in a scope, if, ternary or cleanup scope
      // body of its loop or switch: the interfaces give it no successor (the
      // jump leaves several ops at once). Route it to where it goes; the
      // driver accepts only functions whose jumps getContainerJumpTarget
      // resolves. The edge goes straight to the target: the cleanup region
      // of a cir.cleanup.scope is not on a normal path.
      if (mlir::isa<cir::BreakOp, cir::ContinueOp>(op) &&
          mlir::isa<cir::ScopeOp, cir::IfOp, cir::TernaryOp,
                    cir::CleanupScopeOp>(op->getParentOp())) {
        mlir::Operation *target = getContainerJumpTarget(op);
        assert(target && "unmodeled jump in an analyzed function");
        mlir::ProgramPoint *to;
        if (mlir::isa<cir::BreakOp>(op)) {
          to = getProgramPointAfter(target);
        } else {
          auto loop = mlir::cast<cir::LoopOpInterface>(target);
          mlir::Region *next =
              loop.maybeGetStep() ? loop.maybeGetStep() : &loop.getCond();
          to = getProgramPointBefore(&next->front());
        }
        auto *preds = getOrCreate<PredecessorState>(to);
        propagateIfChanged(preds, preds->join(op));
      }
      for (mlir::Region &region : op->getRegions())
        for (mlir::Block &block : region) {
          auto *exec = getOrCreate<Executable>(getProgramPointBefore(&block));
          propagateIfChanged(exec, exec->setToLive());
          for (mlir::Block *succ : block.getSuccessors()) {
            auto *edge = getOrCreate<Executable>(
                getLatticeAnchor<CFGEdge>(&block, succ));
            propagateIfChanged(edge, edge->setToLive());
          }
        }
      auto branch = mlir::dyn_cast<mlir::RegionBranchOpInterface>(op);
      if (!branch)
        return;
      auto addEdges = [&](mlir::Operation *from,
                          llvm::ArrayRef<mlir::RegionSuccessor> succs) {
        for (const mlir::RegionSuccessor &succ : succs) {
          mlir::ProgramPoint *to;
          if (succ.isParent())
            to = getProgramPointAfter(op);
          else if (succ.getSuccessor()->empty())
            continue;
          else
            to = getProgramPointBefore(&succ.getSuccessor()->front());
          auto *preds = getOrCreate<PredecessorState>(to);
          propagateIfChanged(preds, preds->join(from));
        }
      };
      llvm::SmallVector<mlir::RegionSuccessor> entry;
      branch.getSuccessorRegions(mlir::RegionBranchPoint::parent(), entry);
      addEdges(op, entry);
      if (auto ifOp = mlir::dyn_cast<cir::IfOp>(op))
        if (ifOp.getElseRegion().empty()) {
          auto *preds = getOrCreate<PredecessorState>(getProgramPointAfter(op));
          propagateIfChanged(preds, preds->join(op));
        }
      for (mlir::Region &region : op->getRegions())
        for (mlir::Block &block : region)
          if (auto term = mlir::dyn_cast_if_present<
                  mlir::RegionBranchTerminatorOpInterface>(
                  block.getTerminator())) {
            // A resume continues unwinding; it never reaches the parent.
            if (mlir::isa<cir::ResumeOp>(term.getOperation()))
              continue;
            llvm::SmallVector<mlir::RegionSuccessor> succs;
            branch.getSuccessorRegions(mlir::RegionBranchPoint(term), succs);
            addEdges(term, succs);
          }
    });
    return success();
  }

  LogicalResult visit(mlir::ProgramPoint *point) override { return success(); }
};

} // namespace

//===----------------------------------------------------------------------===//
// Driver
//===----------------------------------------------------------------------===//

struct ContainerStateAnalysisImplCtx {
  FunctionContext ctx;
};

ContainerStateAnalysis::ContainerStateAnalysis(
    cir::FuncOp fn, mlir::SymbolTableCollection &symbols,
    ContainerAnalysisOptions options)
    : fn(fn), symbols(symbols), options(options) {
  if (fn.isDeclaration() || fn.getAliasee())
    return;
  mlir::ModuleOp module = fn->getParentOfType<mlir::ModuleOp>();

  // The dataflow follows the region-branch interfaces, plus the edges
  // StructuralLiveness adds for a break or continue nested in a scope, if,
  // ternary or cleanup scope body of its loop or switch. Where neither
  // describes the control flow (a goto, a switch entered in the middle of a
  // region, a jump out of a try), the analysis is invalid.
  if (hasUnmodeledControlFlowForContainers(fn))
    return;
  fn.walk([&](cir::CallOp call) {
    if (auto info = classifyStdCall(call, symbols))
      stdCalls[call] = *info;
  });

  // Tracked objects: local containers whose address only reaches calls,
  // lifetime markers, std::move and friends, and reference slots (a local
  // pointer slot that holds only its address and is only reloaded).
  fn.walk([&](cir::AllocaOp alloca) {
    auto info = classifyStdRecord(alloca.getAllocaType(), module);
    if (!info || !isTrackedKind(info->family))
      return;
    llvm::SmallVector<mlir::Value> values{alloca.getResult()};
    llvm::DenseSet<mlir::Value> seen{alloca.getResult()};
    llvm::DenseSet<mlir::Operation *> slots;
    bool ok = true;
    auto add = [&](mlir::Value v) {
      if (seen.insert(v).second)
        values.push_back(v);
    };
    for (unsigned i = 0; i < values.size() && ok; ++i) {
      for (mlir::OpOperand &use : values[i].getUses()) {
        mlir::Operation *user = use.getOwner();
        if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp,
                      cir::PrefetchOp>(user) ||
            isAutoInitFill(user))
          continue;
        // A cast of the object that only feeds auto-init fills: the fill
        // runs before the constructor.
        if (i == 0 && mlir::isa<cir::CastOp>(user) && !user->use_empty() &&
            llvm::all_of(user->getUsers(), [](mlir::Operation *x) {
              return isAutoInitFill(x) || mlir::isa<cir::PrefetchOp>(x);
            }))
          continue;
        if (auto call = mlir::dyn_cast<cir::CallOp>(user)) {
          if (call.isIndirect() && use.getOperandNumber() == 0) {
            ok = false;
            break;
          }
          if (isIdentityCall(call, symbols))
            add(call.getResult());
          // A library member called on the object that returns a pointer
          // to its record returns the object itself (`*this`).
          else if (auto it = stdCalls.find(call.getOperation());
                   it != stdCalls.end() && call.getNumResults() == 1 &&
                   use.getOperandNumber() == it->second.objectOperand &&
                   call.getResult().getType() == alloca.getResult().getType())
            add(call.getResult());
          continue;
        }
        // Returning the object by value (the named return value's slot):
        // a load of the whole object that only feeds cir.return. The object
        // leaves with the function; nothing after it reads the facts.
        if (auto load = mlir::dyn_cast<cir::LoadOp>(user)) {
          if (load.getAddr() == values[i] &&
              llvm::all_of(load.getResult().getUsers(), [](mlir::Operation *u) {
                return mlir::isa<cir::ReturnOp>(u);
              }))
            continue;
          ok = false;
          break;
        }
        auto store = mlir::dyn_cast<cir::StoreOp>(user);
        auto slot = store && store.getValue() == values[i]
                        ? store.getAddr().getDefiningOp<cir::AllocaOp>()
                        : cir::AllocaOp();
        if (!slot) {
          ok = false;
          break;
        }
        if (!slots.insert(slot).second)
          continue;
        for (mlir::OpOperand &slotUse : slot.getResult().getUses()) {
          mlir::Operation *u = slotUse.getOwner();
          if (mlir::isa<cir::LifetimeStartOp, cir::LifetimeEndOp>(u))
            continue;
          if (auto load = mlir::dyn_cast<cir::LoadOp>(u)) {
            add(load.getResult());
            continue;
          }
          auto s2 = mlir::dyn_cast<cir::StoreOp>(u);
          if (s2 && s2.getAddr() == slot.getResult() &&
              (seen.count(s2.getValue()) || isAutoInitFill(s2)))
            continue;
          if (isAutoInitFill(u) ||
              (mlir::isa<cir::CastOp>(u) && !u->use_empty() &&
               llvm::all_of(u->getUsers(), [](mlir::Operation *x) {
                 return isAutoInitFill(x);
               })))
            continue;
          ok = false;
          break;
        }
      }
    }
    if (!ok)
      return;
    for (mlir::Value v : values)
      if (v != alloca.getResult())
        aliases[v] = alloca.getResult();
    tracked.push_back({alloca.getResult(), *info});
  });
  // Calls on an alias act on the object.
  for (auto &[op, info] : stdCalls) {
    if (auto it = aliases.find(info.object); it != aliases.end())
      info.object = it->second;
    if (info.otherObject)
      if (auto it = aliases.find(info.otherObject); it != aliases.end())
        info.otherObject = it->second;
  }
  if (tracked.empty())
    return;

  auto ctxHolder = std::make_unique<ContainerStateAnalysisImplCtx>();
  FunctionContext &ctx = ctxHolder->ctx;
  ctx.fn = fn;
  ctx.symbols = &symbols;
  ctx.options = options;
  ctx.stdCalls = &stdCalls;
  ctx.alias = &aliases;
  for (const TrackedObject &t : tracked)
    ctx.tracked[t.alloca] = t.record;

  // Switches with breaks: their exits are modeled, but conservatively (a
  // break directly in a case flows into the following cases), so the objects
  // they mention are reset on their edges.
  auto markIrregular = [&](mlir::Operation *target) {
    if (!target || ctx.irregular.count(target))
      return;
    FunctionContext::Irregular info;
    for (const TrackedObject &t : tracked) {
      bool found = false, mayEscape = false;
      auto check = [&](mlir::Value v) {
        for (mlir::OpOperand &use : v.getUses()) {
          mlir::Operation *user = use.getOwner();
          if (!target->isProperAncestor(user))
            continue;
          found = true;
          auto call = mlir::dyn_cast<cir::CallOp>(user);
          if (!call || isIdentityCall(call, symbols))
            continue;
          auto it = stdCalls.find(call);
          bool modeled =
              it != stdCalls.end() &&
              (use.getOperandNumber() == it->second.objectOperand ||
               (it->second.otherObjectOperand &&
                use.getOperandNumber() == *it->second.otherObjectOperand));
          if (!modeled)
            mayEscape = true;
        }
      };
      check(t.alloca);
      for (auto &[v, obj] : aliases)
        if (obj == t.alloca)
          check(v);
      if (found)
        info.mentioned.push_back({t.alloca, mayEscape});
    }
    target->walk([&](mlir::Operation *inner) {
      if (mlir::isa<cir::CallOp, cir::StoreOp, cir::CopyOp>(inner))
        info.writes = true;
    });
    ctx.irregular[target] = std::move(info);
  };
  // The exits of a loop are exact: break and continue go where the
  // interfaces or StructuralLiveness send them.
  fn.walk([&](mlir::Operation *op) {
    if (mlir::isa<cir::BreakOp>(op)) {
      mlir::Operation *target = getContainerJumpTarget(op);
      if (mlir::isa_and_present<cir::SwitchOp>(target))
        markIrregular(target);
    } else if (mlir::isa<cir::SwitchOp, cir::CaseOp>(op)) {
      markIrregular(op);
    }
  });

  solver = std::make_unique<mlir::DataFlowSolver>(
      mlir::DataFlowConfig().setInterprocedural(false));
  solver->load<StructuralLiveness>();
  solver->load<ContainerStateDataFlow>(ctx);
  if (mlir::failed(solver->initializeAndRun(fn))) {
    solver.reset();
    return;
  }
  // Keep the context alive as long as the solver.
  implCtx = std::move(ctxHolder);
  valid = true;
}

ContainerStateAnalysis::~ContainerStateAnalysis() = default;

mlir::Value ContainerStateAnalysis::canonical(mlir::Value v) const {
  auto it = aliases.find(v);
  return it == aliases.end() ? v : it->second;
}

llvm::SmallVector<mlir::Value>
ContainerStateAnalysis::valuesOf(mlir::Value object) const {
  object = canonical(object);
  llvm::SmallVector<mlir::Value> values{object};
  for (auto &[v, obj] : aliases)
    if (obj == object)
      values.push_back(v);
  return values;
}

const TrackedObject *
ContainerStateAnalysis::lookupTracked(mlir::Value object) const {
  object = canonical(object);
  for (const TrackedObject &t : tracked)
    if (t.alloca == object)
      return &t;
  return nullptr;
}

ContainerFacts
ContainerStateAnalysis::getFactsBefore(mlir::Operation *op,
                                       mlir::Value object) const {
  if (!valid || !lookupTracked(object) || isInExceptionRegion(op))
    return ContainerFacts::unknown(true);
  const auto *lattice =
      solver->lookupState<ContainerLattice>(solver->getProgramPointBefore(op));
  if (!lattice || !lattice->isReachable())
    return ContainerFacts::unknown(true);
  return lattice->get(canonical(object));
}

ContainerFacts ContainerStateAnalysis::getFactsAfter(mlir::Operation *op,
                                                     mlir::Value object) const {
  if (!valid || !lookupTracked(object) || isInExceptionRegion(op))
    return ContainerFacts::unknown(true);
  const auto *lattice =
      solver->lookupState<ContainerLattice>(solver->getProgramPointAfter(op));
  if (!lattice || !lattice->isReachable())
    return ContainerFacts::unknown(true);
  return lattice->get(canonical(object));
}

bool ContainerStateAnalysis::isEscapedBefore(mlir::Operation *op,
                                             mlir::Value object) const {
  return getFactsBefore(op, object).escaped;
}

bool ContainerStateAnalysis::mayEscapeIn(mlir::Value object,
                                         mlir::Region &region) const {
  if (!lookupTracked(object))
    return true;
  object = canonical(object);
  bool escapes = false;
  region.walk([&](cir::CallOp call) {
    if (isIdentityCall(call, symbols))
      return;
    for (mlir::Value operand : call.getArgOperands())
      if (canonical(operand) == object) {
        auto it = stdCalls.find(call);
        if (it == stdCalls.end() ||
            (it->second.object != object && it->second.otherObject != object))
          escapes = true;
      }
  });
  return escapes;
}

} // namespace cir::stdlib

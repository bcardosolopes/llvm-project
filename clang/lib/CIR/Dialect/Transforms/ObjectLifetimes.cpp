//===- ObjectLifetimes.cpp - Object operations and their verifier ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Two passes over CIRGen's object lifetime operations (`cir.obj.destroy`):
//
// - cir-expand-object-ops replaces each operation with its body, the code
//   CIRGen emits without -cir-object-ops.
//
// - cir-verify-object-lifetimes checks the lifetime of every stack slot that
//   holds a C++ object with a destructor: on every path, including exception
//   paths, the object is initialized before it is used, destroyed exactly once
//   before the function returns or unwinds, and not used after it is
//   destroyed. A moved-from object stays alive. The check runs on a flattened
//   copy of the module, so exception paths are exactly the ones lowering
//   builds; the module itself is not changed. It reads destructor operations
//   and also plain calls to destructors, constructors and assignment
//   operators (through the callee's special-member attribute), so it works
//   with or without the operations.
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"

#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/SymbolTable.h"
#include "mlir/Pass/PassManager.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Interfaces/CIROpInterfaces.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <chrono>

using namespace mlir;
using namespace cir;

namespace mlir {
#define GEN_PASS_DEF_EXPANDOBJECTOPS
#define GEN_PASS_DEF_VERIFYOBJECTLIFETIMES
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

static llvm::cl::opt<cir::ObjectLifetimeCheck> clCheckMode(
    "cir-object-lifetime-check", llvm::cl::Hidden,
    llvm::cl::desc("ClangIR: check the lifetimes of C++ objects in stack "
                   "slots in the CIR pipeline"),
    llvm::cl::init(cir::ObjectLifetimeCheck::Default),
    llvm::cl::values(clEnumValN(cir::ObjectLifetimeCheck::Off, "off",
                                "do not check"),
                     clEnumValN(cir::ObjectLifetimeCheck::Report, "report",
                                "check and record the results, never fail"),
                     clEnumValN(cir::ObjectLifetimeCheck::Error, "error",
                                "check and fail the compile on a violation")));

static llvm::cl::opt<bool> clCheckEach(
    "cir-object-lifetime-check-each", llvm::cl::Hidden,
    llvm::cl::desc("ClangIR: check object lifetimes after every pass of the "
                   "CIR pipeline, not only on CIRGen's output"),
    llvm::cl::init(false));

static llvm::cl::opt<std::string> clStatsDir(
    "cir-object-lifetime-check-stats", llvm::cl::Hidden,
    llvm::cl::desc("ClangIR: directory that receives one JSON-lines file per "
                   "compile with the object lifetime results; `-` writes "
                   "the lines to stderr"),
    llvm::cl::init(""));

static llvm::cl::opt<bool>
    clDebug("cir-object-lifetime-check-debug", llvm::cl::Hidden,
            llvm::cl::desc("ClangIR: print every checked slot and its result"),
            llvm::cl::init(false));

static llvm::cl::opt<unsigned> clStateCap(
    "cir-object-lifetime-check-state-cap", llvm::cl::Hidden,
    llvm::cl::desc("ClangIR: path states kept per block before they are "
                   "merged"),
    llvm::cl::init(32));

cir::ObjectLifetimeCheck cir::objectLifetimeCheckMode(bool objectOpsEnabled) {
  if (clCheckMode != cir::ObjectLifetimeCheck::Default)
    return clCheckMode;
#ifndef NDEBUG
  // An assertions build that emits the operations checks them.
  if (objectOpsEnabled)
    return cir::ObjectLifetimeCheck::Error;
#endif
  (void)objectOpsEnabled;
  return cir::ObjectLifetimeCheck::Off;
}

bool cir::objectLifetimeCheckAfterEachPass(bool objectOpsEnabled) {
  if (clCheckEach.getNumOccurrences())
    return clCheckEach;
#ifndef NDEBUG
  return objectOpsEnabled;
#else
  (void)objectOpsEnabled;
  return false;
#endif
}

namespace {
// On a slot CIRGen made for an argument the callee destroys (a type with a
// trivial ABI): passing the object by value hands it over. The same name as
// cir::kObjCalleeDestroyedAttr in clang/CIR/ObjectOps.h.
constexpr llvm::StringLiteral kCalleeDestroyedAttr = "cir.obj_callee_destroyed";
} // namespace

//===----------------------------------------------------------------------===//
// cir-expand-object-ops
//===----------------------------------------------------------------------===//

LogicalResult cir::expandObjectOps(Operation *root) {
  root->walk(
      [](cir::AllocaOp alloca) { alloca->removeAttr(kCalleeDestroyedAttr); });
  llvm::SmallVector<Operation *> ops;
  root->walk([&](Operation *op) {
    if (mlir::isa<cir::ObjDestroyOp, cir::ObjInitOp>(op))
      ops.push_back(op);
  });
  for (Operation *op : ops) {
    Region &body = op->getRegion(0);
    if (body.empty())
      return op->emitOpError() << "has an empty body and cannot be expanded";
    Block &block = body.front();
    Operation *yield = block.getTerminator();
    Block *parent = op->getBlock();
    parent->getOperations().splice(op->getIterator(), block.getOperations(),
                                   block.begin(), yield->getIterator());
    op->erase();
  }
  return success();
}

namespace {
struct ExpandObjectOpsPass
    : public impl::ExpandObjectOpsBase<ExpandObjectOpsPass> {
  void runOnOperation() override {
    if (failed(cir::expandObjectOps(getOperation())))
      signalPassFailure();
  }
};
} // namespace

std::unique_ptr<Pass> mlir::createExpandObjectOpsPass() {
  return std::make_unique<ExpandObjectOpsPass>();
}

//===----------------------------------------------------------------------===//
// Object lifetime verifier
//===----------------------------------------------------------------------===//

namespace {

constexpr llvm::StringLiteral kSlotIdAttr = "cir.object_lifetime_slot";
// Marks, in the copy, a slot whose object CIRGen destroyed: it is checked
// even when no destroy is left (a pass may have removed them all).
constexpr llvm::StringLiteral kRequiredAttr = "cir.object_lifetime_required";
// Marks, in the copy, a required slot whose object CIRGen initialized with a
// visible constructor call or store.
constexpr llvm::StringLiteral kHadInitAttr = "cir.object_lifetime_had_init";
// On every operation the copy moved out of a cir.obj.init body: the number
// of the slot under construction. Its uses there are the construction.
constexpr llvm::StringLiteral kInInitAttr = "cir.object_lifetime_in_init";
constexpr llvm::StringLiteral kInDestroyAttr = "cir.object_lifetime_in_destroy";
// On a required slot in the copy, after an inlining pass: how many destroy
// sites CIRGen emitted for it.
constexpr llvm::StringLiteral kDestroySitesAttr =
    "cir.object_lifetime_destroy_sites";
// The name CIRGen gives a function's return-value slot. Target lowering
// finds the slot by this name.
constexpr llvm::StringLiteral kReturnSlotName = "__retval";

/// CIRGen's return-value slot. A source variable of that name carries the
/// `init` flag of a declared variable.
static bool isReturnSlot(cir::AllocaOp alloca) {
  return alloca.getName() == kReturnSlotName && !alloca.getInit();
}

/// The state of an object slot on one path.
enum Status : uint8_t {
  Uninit,    // no object yet, or storage only filled
  Live,      // an object lives in the slot
  MovedFrom, // live, and its last use was as the source of a move
  Destroyed, // the object was destroyed
  Returned,  // the object was handed to the caller by the return
  Unknown,   // paths with different states were merged
};

/// One path class through the function: a status per slot and a value per
/// tracked boolean flag (cleanup-active and NRVO flags).
struct PathState {
  llvm::SmallVector<uint8_t> slots;
  llvm::SmallVector<int8_t> flags; // -1 unknown, 0 false, 1 true
  // The path branched on a cleanup flag whose value was not known (after a
  // merge or a store of a computed value), so it may not be feasible.
  bool guessed = false;

  bool operator==(const PathState &o) const {
    return slots == o.slots && flags == o.flags && guessed == o.guessed;
  }
};

/// What happened to a slot over the whole function.
struct SlotResult {
  cir::AllocaOp alloca;
  std::string cls = "unknown";
  // Set when the slot cannot be checked; the first reason wins.
  std::string unproved;
  // Violation kinds, each with its first location.
  llvm::SmallVector<std::pair<std::string, Location>> violations;
  bool relocated = false; // a moved-from object reached an exit undestroyed
  // CIRGen's return-value slot (`__retval`): checked only for a read on a
  // path where nothing was stored, and for being the function's one return
  // slot.
  bool returnSlot = false;
  // A constructor call or store initializes the object (it is not vacuously
  // initialized).
  bool visibleInit = false;
  // A placement new constructs an object in the slot. If its constructor
  // throws after the slot's object was destroyed, the unwind path destroys
  // the slot again, which the program avoids only when that constructor does
  // not throw: unprovable here, not a violation.
  bool placementInit = false;
  unsigned destroySites = 0;
};

/// Where a pointer value points, relative to a tracked slot.
struct SlotRef {
  int slot = -1;
  bool whole = false; // the slot itself, not a member or element of it
  // The address went through `void *`, as the operand of a placement new
  // does.
  bool throughVoid = false;
  explicit operator bool() const { return slot >= 0; }
};

class FunctionChecker {
public:
  FunctionChecker(cir::FuncOp func, mlir::SymbolTable &symbols,
                  unsigned stateCap,
                  const llvm::DenseMap<int64_t, std::string> &preUnproved)
      : func(func), symbols(symbols), stateCap(stateCap),
        preUnproved(preUnproved) {}

  /// Runs the check; results are per slot, keyed by the original slot id.
  void run(llvm::DenseMap<int64_t, SlotResult> &out);

private:
  // Setup.
  void collectSlots();
  void collectFlags();
  SlotRef rootOf(Value v) const;
  int flagOf(Value addr) const;
  cir::FuncOp calleeOf(Operation *op) const;

  // Results.
  void giveUp(int slot, llvm::StringRef reason) {
    if (results[slot].unproved.empty())
      results[slot].unproved = reason.str();
  }
  // Whether the path being transferred is a guessed one.
  bool curGuessed = false;
  void violation(int slot, llvm::StringRef kind, Location loc) {
    if (curGuessed) {
      giveUp(slot, "a cleanup flag whose value is not known on the path");
      return;
    }
    auto &v = results[slot].violations;
    for (auto &e : v)
      if (e.first == kind)
        return;
    v.push_back({kind.str(), loc});
  }

  // Transfer.
  void init(PathState &s, SlotRef r, Location loc);
  void destroy(PathState &s, SlotRef r, Location loc);
  void use(PathState &s, SlotRef r, Location loc, bool moveSource = false);
  void assign(PathState &s, SlotRef r, Location loc);
  void exitCheck(PathState &s, bool unwinding, Location loc);
  void transferOp(Operation &op, PathState &s);
  void transferCall(Operation &op, PathState &s, bool &initsOnNormalEdge,
                    SlotRef &initSlot);
  bool addState(Block *b, PathState s);

  cir::FuncOp func;
  mlir::SymbolTable &symbols;
  unsigned stateCap;
  // Slots found unprovable while preparing the copy, by slot number.
  const llvm::DenseMap<int64_t, std::string> &preUnproved;

  llvm::DenseMap<Operation *, int> slotOf; // alloca -> slot index
  // While transferring an operation moved out of a cir.obj.init or
  // cir.obj.destroy body: the slot under construction or destruction, whose
  // uses there rootOf does not report.
  int skipSlot = -1;
  void setSkip(Operation &op) {
    skipSlot = -1;
    auto id = op.getAttrOfType<IntegerAttr>(kInInitAttr);
    if (!id)
      id = op.getAttrOfType<IntegerAttr>(kInDestroyAttr);
    if (id)
      for (unsigned i = 0, e = slotIds.size(); i < e; ++i)
        if (slotIds[i] == id.getInt())
          skipSlot = i;
  }
  // Slots no constructor or store initializes: objects whose default
  // initialization is vacuous. Their lifetime starts at the slot's
  // lifetime.start marker.
  llvm::SmallVector<bool> vacuous; // by slot index
  // Vacuous slots with a constant store of the whole object: the object is
  // value-initialized there rather than at the lifetime marker.
  llvm::SmallVector<bool> constInit;        // by slot index
  llvm::SmallVector<SlotResult> results;    // by slot index
  llvm::SmallVector<int64_t> slotIds;       // by slot index
  llvm::DenseMap<Operation *, int> flagIdx; // bool alloca -> flag index

  // The module is C++ (not C): a scalar return value must be stored before
  // it is read.
  bool isCxx = true;

  // Per block: the path states that reach it.
  llvm::DenseMap<Block *, llvm::SmallVector<PathState>> inStates;
  llvm::DenseSet<Block *> merged;
};

} // namespace

/// Strips address computations that stay inside one object.
SlotRef FunctionChecker::rootOf(Value v) const {
  bool whole = true;
  bool throughVoid = false;
  for (unsigned depth = 0; depth < 32 && v; ++depth) {
    Operation *def = v.getDefiningOp();
    if (!def)
      return {};
    if (auto alloca = mlir::dyn_cast<cir::AllocaOp>(def)) {
      auto it = slotOf.find(def);
      if (it == slotOf.end() || it->second == skipSlot)
        return {};
      SlotRef r;
      r.slot = it->second;
      r.whole = whole;
      r.throughVoid = throughVoid;
      return r;
    }
    if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
      if (cast.getKind() == cir::CastKind::bitcast ||
          cast.getKind() == cir::CastKind::address_space) {
        if (auto ptrTy =
                mlir::dyn_cast<cir::PointerType>(cast.getSrc().getType()))
          if (mlir::isa<cir::VoidType>(ptrTy.getPointee()))
            throughVoid = true;
        v = cast.getSrc();
        continue;
      }
      if (cast.getKind() == cir::CastKind::array_to_ptrdecay) {
        whole = false;
        v = cast.getSrc();
        continue;
      }
      return {};
    }
    if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def)) {
      whole = false;
      v = member.getAddr();
      continue;
    }
    if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(def)) {
      whole = false;
      v = stride.getBase();
      continue;
    }
    if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def)) {
      whole = false;
      v = base.getDerivedAddr();
      continue;
    }
    if (mlir::isa<cir::GetElementOp>(def)) {
      whole = false;
      v = def->getOperand(0);
      continue;
    }
    return {};
  }
  return {};
}

int FunctionChecker::flagOf(Value addr) const {
  if (Operation *def = addr.getDefiningOp()) {
    auto it = flagIdx.find(def);
    if (it != flagIdx.end())
      return it->second;
  }
  return -1;
}

cir::FuncOp FunctionChecker::calleeOf(Operation *op) const {
  auto call = mlir::dyn_cast<cir::CIRCallOpInterface>(op);
  if (!call)
    return {};
  auto calleeAttr = op->getAttrOfType<FlatSymbolRefAttr>("callee");
  if (!calleeAttr)
    return {};
  return symbols.lookup<cir::FuncOp>(calleeAttr.getValue());
}

namespace {
enum class Special { None, Ctor, CopyCtor, MoveCtor, Dtor, Assign };
} // namespace

static Special specialOf(cir::FuncOp callee) {
  if (!callee)
    return Special::None;
  auto attr = callee.getCxxSpecialMemberAttr();
  if (!attr)
    return Special::None;
  if (auto ctor = mlir::dyn_cast<cir::CXXCtorAttr>(attr)) {
    switch (ctor.getCtorKind()) {
    case cir::CtorKind::Copy:
      return Special::CopyCtor;
    case cir::CtorKind::Move:
      return Special::MoveCtor;
    default:
      return Special::Ctor;
    }
  }
  if (auto dtor = mlir::dyn_cast<cir::CXXDtorAttr>(attr))
    return Special::Dtor;
  if (mlir::isa<cir::CXXAssignAttr>(attr))
    return Special::Assign;
  return Special::None;
}

void FunctionChecker::collectSlots() {
  // Candidates: slots that are destroyed, and slots whose object CIRGen
  // destroyed (a pass may have removed every destroy of one).
  llvm::DenseSet<Operation *> candidates;
  func.walk([&](cir::AllocaOp a) {
    if (a->hasAttr(kRequiredAttr) || isReturnSlot(a))
      candidates.insert(a);
  });
  auto allocaOf = [](Value v) -> Operation * {
    for (unsigned depth = 0; depth < 32 && v; ++depth) {
      Operation *def = v.getDefiningOp();
      if (!def)
        return nullptr;
      if (mlir::isa<cir::AllocaOp>(def))
        return def;
      if (auto cast = mlir::dyn_cast<cir::CastOp>(def)) {
        v = cast.getSrc();
        continue;
      }
      if (auto member = mlir::dyn_cast<cir::GetMemberOp>(def)) {
        v = member.getAddr();
        continue;
      }
      if (auto stride = mlir::dyn_cast<cir::PtrStrideOp>(def)) {
        v = stride.getBase();
        continue;
      }
      if (auto base = mlir::dyn_cast<cir::BaseClassAddrOp>(def)) {
        v = base.getDerivedAddr();
        continue;
      }
      if (mlir::isa<cir::GetElementOp>(def)) {
        v = def->getOperand(0);
        continue;
      }
      return nullptr;
    }
    return nullptr;
  };
  func.walk([&](Operation *op) {
    if (auto destroy = mlir::dyn_cast<cir::ObjDestroyOp>(op)) {
      if (Operation *a = allocaOf(destroy.getAddr()))
        candidates.insert(a);
      return;
    }
    Special sp = specialOf(calleeOf(op));
    if (sp == Special::None)
      return;
    auto call = mlir::cast<cir::CIRCallOpInterface>(op);
    if (call.getNumArgOperands() == 0)
      return;
    Operation *a = allocaOf(call.getArgOperand(0));
    if (!a)
      return;
    if (sp == Special::Dtor)
      candidates.insert(a);
  });

  func.walk([&](cir::AllocaOp alloca) {
    if (!candidates.contains(alloca))
      return;
    auto id = alloca->getAttrOfType<IntegerAttr>(kSlotIdAttr);
    if (!id)
      return;
    slotOf[alloca] = results.size();
    SlotResult r;
    r.alloca = alloca;
    if (isReturnSlot(alloca)) {
      r.returnSlot = true;
      r.cls = "return_slot";
    }
    auto pre = preUnproved.find(id.getInt());
    if (pre != preUnproved.end())
      r.unproved = pre->second;
    results.push_back(std::move(r));
    slotIds.push_back(id.getInt());
  });
}

void FunctionChecker::collectFlags() {
  // A flag is a bool slot whose every store stores a constant.
  func.walk([&](cir::AllocaOp alloca) {
    if (!mlir::isa<cir::BoolType>(alloca.getAllocaType()))
      return;
    bool ok = true;
    for (Operation *user : alloca->getUsers()) {
      if (auto store = mlir::dyn_cast<cir::StoreOp>(user)) {
        if (store.getAddr() != alloca.getResult() ||
            !store.getValue().getDefiningOp<cir::ConstantOp>()) {
          ok = false;
          break;
        }
        continue;
      }
      if (auto load = mlir::dyn_cast<cir::LoadOp>(user))
        continue;
      ok = false;
      break;
    }
    if (ok) {
      int idx = flagIdx.size();
      flagIdx[alloca] = idx;
    }
  });
}

void FunctionChecker::init(PathState &s, SlotRef r, Location loc) {
  if (!r || !results[r.slot].unproved.empty())
    return;
  uint8_t &st = s.slots[r.slot];
  if (results[r.slot].returnSlot) {
    st = Live;
    return;
  }
  switch (st) {
  case Uninit:
  case Destroyed:
    st = Live;
    return;
  case Live:
  case MovedFrom:
    // A placement new may reuse the storage of a live object, which ends
    // that object's lifetime without its destructor ([basic.life]).
    if (!r.throughVoid)
      violation(r.slot, "initialized while an object lives in the slot", loc);
    st = Live;
    return;
  case Returned:
    // A slot whose object a callee took over is free storage again, as on
    // the next iteration of a loop.
    if (!results[r.slot].alloca->hasAttr(kCalleeDestroyedAttr))
      violation(r.slot, "initialized after the object was returned", loc);
    st = Live;
    return;
  default:
    giveUp(r.slot, "merged paths disagree at an initialization");
    return;
  }
}

void FunctionChecker::destroy(PathState &s, SlotRef r, Location loc) {
  if (!r || !results[r.slot].unproved.empty())
    return;
  uint8_t &st = s.slots[r.slot];
  if (results[r.slot].returnSlot)
    return;
  switch (st) {
  case Live:
  case MovedFrom:
    st = Destroyed;
    return;
  case Uninit:
    violation(r.slot, "destroyed before it was initialized", loc);
    st = Destroyed;
    return;
  case Destroyed:
    if (results[r.slot].placementInit) {
      giveUp(r.slot, "destroyed again where a placement new into the slot "
                     "may not have completed");
      return;
    }
    violation(r.slot, "destroyed twice", loc);
    return;
  case Returned:
    violation(r.slot, "destroyed after it was returned", loc);
    return;
  default:
    giveUp(r.slot, "merged paths disagree at a destruction");
    return;
  }
}

void FunctionChecker::use(PathState &s, SlotRef r, Location loc,
                          bool moveSource) {
  if (!r || !results[r.slot].unproved.empty())
    return;
  uint8_t &st = s.slots[r.slot];
  if (results[r.slot].returnSlot) {
    // The address escapes or is written through: count it as stored.
    st = Live;
    return;
  }
  switch (st) {
  case Live:
  case MovedFrom:
    if (moveSource)
      st = MovedFrom;
    return;
  case Uninit:
    // A pointer to storage with no object yet: something we do not see
    // constructs it (an out-parameter, a placement new in a callee).
    giveUp(r.slot, "used before a visible initialization");
    return;
  case Destroyed:
    violation(r.slot, "used after it was destroyed", loc);
    return;
  case Returned:
    violation(r.slot, "used after it was returned", loc);
    return;
  default:
    giveUp(r.slot, "merged paths disagree at a use");
    return;
  }
}

void FunctionChecker::assign(PathState &s, SlotRef r, Location loc) {
  if (!r || !results[r.slot].unproved.empty())
    return;
  uint8_t &st = s.slots[r.slot];
  if (st == MovedFrom) {
    st = Live;
    return;
  }
  use(s, r, loc);
}

void FunctionChecker::exitCheck(PathState &s, bool unwinding, Location loc) {
  for (unsigned i = 0, e = s.slots.size(); i < e; ++i) {
    if (!results[i].unproved.empty() || results[i].returnSlot)
      continue;
    switch (s.slots[i]) {
    case Live:
      violation(i,
                unwinding ? "not destroyed on an exception path"
                          : "not destroyed before the return",
                loc);
      break;
    case MovedFrom:
      // A pass that removes the destructor of a moved-from object (it proved
      // the destructor does nothing) leaves this; it is reported apart.
      results[i].relocated = true;
      break;
    case Unknown:
      giveUp(i, "merged paths disagree at a function exit");
      break;
    default:
      break;
    }
  }
}

void FunctionChecker::transferCall(Operation &op, PathState &s,
                                   bool &initsOnNormalEdge, SlotRef &initSlot) {
  auto call = mlir::cast<cir::CIRCallOpInterface>(op);
  cir::FuncOp callee = calleeOf(&op);
  Special sp = specialOf(callee);
  Location loc = op.getLoc();
  unsigned n = call.getNumArgOperands();
  unsigned firstOther = 0;
  if (sp != Special::None && n > 0) {
    SlotRef self = rootOf(call.getArgOperand(0));
    firstOther = 1;
    switch (sp) {
    case Special::Ctor:
    case Special::CopyCtor:
    case Special::MoveCtor:
      if (self && !self.whole) {
        if (s.slots[self.slot] == Uninit)
          giveUp(self.slot, "member-wise initialization");
        else
          use(s, self, loc);
      } else if (self) {
        // The object exists only once the constructor returns.
        initsOnNormalEdge = true;
        initSlot = self;
      }
      // Only a copy or a move constructor has a source object; any other
      // constructor's arguments are ordinary arguments, including ones it
      // destroys.
      if (n > 1 && sp != Special::Ctor) {
        SlotRef src = rootOf(call.getArgOperand(1));
        if (src)
          use(s, src, loc, /*moveSource=*/sp == Special::MoveCtor && src.whole);
        firstOther = 2;
      }
      break;
    case Special::Dtor:
      if (self && !self.whole) {
        cir::AllocaOp alloca = results[self.slot].alloca;
        if (mlir::isa<cir::ArrayType>(alloca.getAllocaType()))
          giveUp(self.slot, "array of objects");
        else
          giveUp(self.slot, "member or base destroyed on its own");
      } else {
        destroy(s, self, loc);
      }
      break;
    case Special::Assign:
      assign(s, self, loc);
      if (n > 1) {
        SlotRef src = rootOf(call.getArgOperand(1));
        if (src)
          use(s, src, loc, /*moveSource=*/false);
        firstOther = 2;
      }
      break;
    case Special::None:
      break;
    }
  }
  for (unsigned i = firstOther; i < n; ++i) {
    Value arg = call.getArgOperand(i);
    if (SlotRef r = rootOf(arg)) {
      use(s, r, loc);
      continue;
    }
    // An argument the callee destroys belongs to the callee once the call
    // starts, on its normal and its exception edge.
    if (auto load = arg.getDefiningOp<cir::LoadOp>())
      if (SlotRef r = rootOf(load.getAddr()))
        if (r.whole && results[r.slot].unproved.empty() &&
            results[r.slot].alloca->hasAttr(kCalleeDestroyedAttr) &&
            (s.slots[r.slot] == Live || s.slots[r.slot] == MovedFrom))
          s.slots[r.slot] = Returned;
  }
}

void FunctionChecker::transferOp(Operation &op, PathState &s) {
  Location loc = op.getLoc();
  if (auto initOp = mlir::dyn_cast<cir::ObjInitOp>(op)) {
    // Reached only when the construction completed normally.
    SlotRef r = rootOf(initOp.getAddr());
    if (r && !r.whole) {
      if (s.slots[r.slot] == Uninit)
        giveUp(r.slot, "member-wise initialization");
      else
        use(s, r, loc);
    } else if (r) {
      init(s, r, loc);
    }
    if (initOp.getSource())
      if (SlotRef src = rootOf(initOp.getSource()))
        use(s, src, loc,
            /*moveSource=*/initOp.getKind() == cir::ObjInitKind::Move &&
                src.whole);
    return;
  }
  if (auto destroyOp = mlir::dyn_cast<cir::ObjDestroyOp>(op)) {
    SlotRef r = rootOf(destroyOp.getAddr());
    if (r && (destroyOp.getArray() || !r.whole))
      giveUp(r.slot, "array of objects");
    else
      destroy(s, r, loc);
    return;
  }
  if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
    int f = flagOf(store.getAddr());
    if (f >= 0) {
      auto c = store.getValue().getDefiningOp<cir::ConstantOp>();
      auto b = c ? mlir::dyn_cast<cir::BoolAttr>(c.getValue()) : nullptr;
      s.flags[f] = b ? (b.getValue() ? 1 : 0) : -1;
      return;
    }
    // A store of -ftrivial-auto-var-init fills the storage of a variable
    // before its initialization, like its memset: not a use of an object.
    if (store->hasAttr("cir.auto_init")) {
      if (SlotRef r = rootOf(store.getAddr()))
        if (s.slots[r.slot] != Uninit && s.slots[r.slot] != Destroyed)
          use(s, r, loc);
      return;
    }
    if (SlotRef r = rootOf(store.getAddr())) {
      if (results[r.slot].returnSlot) {
        init(s, r, loc);
      } else if (!r.whole) {
        if (s.slots[r.slot] == Uninit)
          giveUp(r.slot, "member-wise initialization");
        else
          use(s, r, loc);
      } else if (store.getValue().getDefiningOp<cir::ConstantOp>()) {
        if (vacuous[r.slot] && constInit[r.slot]) {
          // Value-initialization of an object with no constructor call.
          init(s, r, loc);
        } else if (s.slots[r.slot] != Uninit && s.slots[r.slot] != Destroyed) {
          // Otherwise a constant fill of the storage
          // (-ftrivial-auto-var-init) creates no object.
          use(s, r, loc);
        }
      } else {
        init(s, r, loc);
      }
    }
    // A slot whose address is stored to memory can still be checked for
    // its initialization and destruction; uses through the stored pointer
    // are not seen.
    return;
  }
  if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
    // -fextend-variable-liveness (on at -Og) reads each variable for a
    // `fake.use` at the end of its scope, after its destructor, as classic
    // clang does; that read is not a use of the object.
    if (!load->use_empty() &&
        llvm::all_of(load->getUsers(), [](mlir::Operation *user) {
          auto call = mlir::dyn_cast<cir::LLVMIntrinsicCallOp>(user);
          return call && call.getIntrinsicName() == "fake.use";
        }))
      return;
    SlotRef r = rootOf(load.getAddr());
    if (r && results[r.slot].returnSlot) {
      if (!results[r.slot].unproved.empty())
        return;
      // A record may be built with no store at all (an empty class, a
      // trivial default constructor); only scalars must be stored first.
      // C lets a function fall off its end when the caller does not use the
      // value, so only C++ requires the store.
      if (mlir::isa<cir::RecordType>(results[r.slot].alloca.getAllocaType()) ||
          !isCxx)
        return;
      uint8_t st = s.slots[r.slot];
      if (st == Uninit)
        violation(r.slot, "return value read before it was stored", loc);
      else if (st == Unknown)
        giveUp(r.slot, "merged paths disagree at a read");
      return;
    }
  }
  // -ftrivial-auto-var-init fills a variable's storage with a pattern
  // before its initialization; that fill is not a use of an object.
  if (auto copy = mlir::dyn_cast<cir::CopyOp>(op)) {
    if (op.hasAttr("cir.auto_init"))
      if (SlotRef r = rootOf(copy.getDst())) {
        if (s.slots[r.slot] != Uninit && s.slots[r.slot] != Destroyed)
          use(s, r, loc);
        return;
      }
  }
  if (auto memset = mlir::dyn_cast<cir::MemSetOp>(op)) {
    if (SlotRef r = rootOf(memset.getDst()))
      if (s.slots[r.slot] != Uninit && s.slots[r.slot] != Destroyed)
        use(s, r, loc);
    return;
  }
  if (auto start = mlir::dyn_cast<cir::LifetimeStartOp>(op)) {
    SlotRef r = rootOf(start->getOperand(0));
    if (r && r.whole && vacuous[r.slot] && !constInit[r.slot])
      init(s, r, loc);
    return;
  }
  if (mlir::isa<cir::LifetimeEndOp>(op))
    return;
  if (mlir::isa<cir::CIRCallOpInterface>(op)) {
    bool initsOnNormalEdge = false;
    SlotRef initSlot;
    transferCall(op, s, initsOnNormalEdge, initSlot);
    // For a cir.call the initialization happens here; for cir.try_call only
    // on the normal edge (handled by the caller of transferOp).
    if (initsOnNormalEdge && !mlir::isa<cir::TryCallOp>(op))
      init(s, initSlot, loc);
    return;
  }
  if (mlir::isa<cir::GetMemberOp, cir::PtrStrideOp, cir::CastOp,
                cir::BaseClassAddrOp, cir::GetElementOp, cir::AllocaOp>(op))
    return;
  // Any other operation that reads or writes through a slot's address uses
  // the object. Unflattened regions are walked as uses too.
  for (Value operand : op.getOperands())
    if (SlotRef r = rootOf(operand))
      use(s, r, loc);
  for (Region &region : op.getRegions())
    region.walk([&](Operation *nested) {
      for (Value operand : nested->getOperands())
        if (SlotRef r = rootOf(operand))
          giveUp(r.slot, "used inside an unflattened region");
    });
}

bool FunctionChecker::addState(Block *b, PathState s) {
  auto &states = inStates[b];
  if (merged.contains(b)) {
    // Join into the single merged state.
    PathState &m = states.front();
    bool changed = false;
    for (unsigned i = 0, e = s.slots.size(); i < e; ++i)
      if (m.slots[i] != s.slots[i] && m.slots[i] != Unknown) {
        m.slots[i] = Unknown;
        changed = true;
      }
    for (unsigned i = 0, e = s.flags.size(); i < e; ++i)
      if (m.flags[i] != s.flags[i] && m.flags[i] != -1) {
        m.flags[i] = -1;
        changed = true;
      }
    if (s.guessed && !m.guessed) {
      m.guessed = true;
      changed = true;
    }
    return changed;
  }
  for (const PathState &existing : states)
    if (existing == s)
      return false;
  states.push_back(std::move(s));
  if (states.size() > stateCap) {
    PathState m = states.front();
    for (const PathState &o : states) {
      for (unsigned i = 0, e = m.slots.size(); i < e; ++i)
        if (m.slots[i] != o.slots[i])
          m.slots[i] = Unknown;
      for (unsigned i = 0, e = m.flags.size(); i < e; ++i)
        if (m.flags[i] != o.flags[i])
          m.flags[i] = -1;
      m.guessed |= o.guessed;
    }
    states.clear();
    states.push_back(std::move(m));
    merged.insert(b);
  }
  return true;
}

void FunctionChecker::run(llvm::DenseMap<int64_t, SlotResult> &out) {
  if (auto module = func->getParentOfType<ModuleOp>())
    if (auto lang = module->getAttrOfType<cir::SourceLanguageAttr>(
            cir::CIRDialect::getSourceLanguageAttrName()))
      isCxx = lang.isCXX();
  collectSlots();
  if (results.empty())
    return;
  if (func.getCoroutine()) {
    // A coroutine's objects outlive its suspensions; its body is split into
    // other functions later.
    for (unsigned i = 0, e = results.size(); i < e; ++i) {
      giveUp(i, "coroutine");
      out[slotIds[i]] = std::move(results[i]);
    }
    return;
  }
  collectFlags();
  // Placement news: a construction, or after object operations are
  // expanded a constructor call, whose address reaches the slot through
  // `void *`.
  func.walk([&](Operation *op) {
    Value addr;
    if (auto initOp = mlir::dyn_cast<cir::ObjInitOp>(op)) {
      addr = initOp.getAddr();
    } else if (mlir::isa<cir::CallOp, cir::TryCallOp>(op) &&
               op->getNumOperands() > 0) {
      cir::FuncOp callee = calleeOf(op);
      if (callee && mlir::isa_and_nonnull<cir::CXXCtorAttr>(
                        callee.getCxxSpecialMemberAttr()))
        addr = op->getOperand(0);
    }
    if (!addr)
      return;
    if (SlotRef r = rootOf(addr); r && r.throughVoid)
      results[r.slot].placementInit = true;
  });

  // A slot whose address flows through a block argument or a select cannot
  // be followed: its destruction may happen through the merged pointer.
  for (unsigned i = 0, e = results.size(); i < e; ++i) {
    llvm::SmallVector<Value> work{results[i].alloca.getResult()};
    llvm::DenseSet<Value> seen;
    while (!work.empty()) {
      Value v = work.pop_back_val();
      if (!seen.insert(v).second)
        continue;
      for (OpOperand &use : v.getUses()) {
        Operation *user = use.getOwner();
        if (user->hasTrait<OpTrait::IsTerminator>() &&
            !mlir::isa<cir::TryCallOp, cir::ReturnOp>(user)) {
          giveUp(i, "address flows through a block argument");
          continue;
        }
        if (mlir::isa<cir::SelectOp>(user)) {
          giveUp(i, "address flows through a select");
          continue;
        }
        if (mlir::isa<cir::CastOp, cir::GetMemberOp, cir::PtrStrideOp,
                      cir::BaseClassAddrOp, cir::GetElementOp>(user))
          for (Value r : user->getResults())
            work.push_back(r);
      }
    }
  }

  // Structural properties, decided before the dataflow so that no path
  // reports a violation the model cannot represent.
  for (unsigned i = 0, e = results.size(); i < e; ++i)
    if (mlir::isa<cir::ArrayType>(results[i].alloca.getAllocaType()))
      giveUp(i, "array of objects");

  // A function has at most one return-value slot, and none when it returns
  // nothing: target lowering takes the first slot of that name for the
  // function's own and rewrites its stores.
  {
    unsigned returnSlots = 0;
    for (const SlotResult &r : results)
      returnSlots += r.returnSlot;
    bool returnsNothing = func.getFunctionType().hasVoidReturn();
    for (unsigned i = 0, e = results.size(); i < e; ++i) {
      if (!results[i].returnSlot)
        continue;
      if (returnSlots > 1)
        violation(i, "one of several return-value slots",
                  results[i].alloca.getLoc());
      if (returnsNothing)
        violation(i, "return-value slot in a function that returns nothing",
                  results[i].alloca.getLoc());
    }
  }

  // Which slots have a visible initialization, and which are built member by
  // member (aggregate initialization).
  vacuous.assign(results.size(), true);
  constInit.assign(results.size(), false);
  func.walk([&](Operation *op) {
    Value addr;
    if (auto destroyOp = mlir::dyn_cast<cir::ObjDestroyOp>(op)) {
      addr = destroyOp.getAddr();
    } else if (specialOf(calleeOf(op)) == Special::Dtor) {
      auto call = mlir::cast<cir::CIRCallOpInterface>(op);
      if (call.getNumArgOperands() > 0)
        addr = call.getArgOperand(0);
    }
    if (addr)
      if (SlotRef r = rootOf(addr))
        ++results[r.slot].destroySites;
  });
  for (unsigned i = 0, e = results.size(); i < e; ++i)
    if (auto sites =
            results[i].alloca->getAttrOfType<IntegerAttr>(kDestroySitesAttr))
      if (results[i].destroySites < sites.getInt())
        giveUp(i, "destructor call no longer visible");
  llvm::SmallVector<bool> hasLifetimeStart(results.size(), false);
  llvm::SmallVector<bool> memberInit(results.size(), false);
  // Built member by member by a cir.obj.init of kind aggregate; once the
  // operation is expanded, the member-by-member code is all that is left.
  llvm::SmallVector<bool> aggregateInit(results.size(), false);
  func.walk([&](Operation *op) {
    // Operations of a construction body build the object under
    // construction; they do not initialize it on their own.
    setSkip(*op);
    auto clearSkip = llvm::make_scope_exit([&] { skipSlot = -1; });
    if (auto initOp = mlir::dyn_cast<cir::ObjInitOp>(op)) {
      if (SlotRef r = rootOf(initOp.getAddr())) {
        if (r.whole)
          vacuous[r.slot] = false;
        else
          memberInit[r.slot] = true;
        if (r.whole && initOp.getKind() == cir::ObjInitKind::Aggregate)
          aggregateInit[r.slot] = true;
      }
      return;
    }
    if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
      // -ftrivial-auto-var-init fills the storage, member by member where
      // the record has members it does not cover with a memset; that fill
      // creates no object.
      if (store->hasAttr("cir.auto_init"))
        return;
      if (SlotRef r = rootOf(store.getAddr())) {
        bool constant = store.getValue().getDefiningOp<cir::ConstantOp>();
        if (r.whole && !constant)
          vacuous[r.slot] = false;
        if (r.whole && constant)
          constInit[r.slot] = true;
        if (!r.whole)
          memberInit[r.slot] = true;
      }
      return;
    }
    if (auto start = mlir::dyn_cast<cir::LifetimeStartOp>(op)) {
      if (SlotRef r = rootOf(start->getOperand(0)))
        if (r.whole)
          hasLifetimeStart[r.slot] = true;
      return;
    }
    Special sp = specialOf(calleeOf(op));
    if (sp == Special::Ctor || sp == Special::CopyCtor ||
        sp == Special::MoveCtor) {
      auto call = mlir::cast<cir::CIRCallOpInterface>(op);
      if (call.getNumArgOperands() > 0)
        if (SlotRef r = rootOf(call.getArgOperand(0))) {
          if (r.whole)
            vacuous[r.slot] = false;
          else
            memberInit[r.slot] = true;
        }
      return;
    }
    // Any other call that takes the slot's address may construct it.
    if (auto call = mlir::dyn_cast<cir::CIRCallOpInterface>(op))
      for (unsigned i = 0, e = call.getNumArgOperands(); i < e; ++i)
        if (SlotRef r = rootOf(call.getArgOperand(i)))
          if (r.whole && sp == Special::None)
            (void)r; // a use; decided by the dataflow
  });
  for (unsigned i = 0, e = results.size(); i < e; ++i) {
    if (results[i].returnSlot) {
      vacuous[i] = false;
      continue;
    }
    if (vacuous[i] && results[i].alloca->hasAttr(kHadInitAttr)) {
      // CIRGen's constructor call is gone (inlined or removed): the
      // object's start is no longer visible.
      giveUp(i, "constructor no longer visible");
      vacuous[i] = false;
      continue;
    }
    results[i].visibleInit = !vacuous[i] && !aggregateInit[i];
    if (vacuous[i] && memberInit[i]) {
      giveUp(i, "member-wise initialization");
      vacuous[i] = false;
    } else if (vacuous[i] && !hasLifetimeStart[i] && !constInit[i]) {
      giveUp(i, "no visible initialization and no lifetime marker");
    }
  }

  Region &body = func.getBody();
  if (body.empty())
    return;

  PathState entry;
  entry.slots.assign(results.size(), Uninit);
  entry.flags.assign(flagIdx.size(), -1);
  addState(&body.front(), entry);

  llvm::SmallVector<Block *> worklist{&body.front()};
  llvm::DenseMap<Block *, unsigned> processed; // states already walked
  unsigned steps = 0;
  const unsigned maxSteps = 200 * (1 + std::distance(body.begin(), body.end()));

  while (!worklist.empty()) {
    if (++steps > maxSteps) {
      for (unsigned i = 0, e = results.size(); i < e; ++i)
        giveUp(i, "dataflow did not converge in its step limit");
      break;
    }
    Block *b = worklist.pop_back_val();
    auto &states = inStates[b];
    // A merged block is re-walked from its single state each time it grows.
    unsigned from = merged.contains(b) ? 0 : processed[b];
    llvm::SmallVector<PathState> todo(
        states.begin() + std::min<size_t>(from, states.size()), states.end());
    processed[b] = states.size();

    for (PathState s : todo) {
      curGuessed = s.guessed;
      // Flags loaded on this path, by loaded value.
      llvm::DenseMap<Value, std::pair<int, bool>> loaded; // flag, negated
      llvm::DenseMap<int, unsigned> flagStores;           // flag -> epoch
      llvm::DenseMap<Value, unsigned> loadEpoch;
      Operation *term = b->getTerminator();
      for (Operation &op : b->without_terminator()) {
        if (auto load = mlir::dyn_cast<cir::LoadOp>(op)) {
          int f = flagOf(load.getAddr());
          if (f >= 0) {
            loaded[load.getResult()] = {f, false};
            loadEpoch[load.getResult()] = flagStores[f];
            continue;
          }
        }
        if (auto unary = mlir::dyn_cast<cir::UnaryOp>(op)) {
          auto it = loaded.find(unary.getInput());
          if (unary.getKind() == cir::UnaryOpKind::Not && it != loaded.end()) {
            loaded[unary.getResult()] = {it->second.first, !it->second.second};
            loadEpoch[unary.getResult()] = loadEpoch[unary.getInput()];
          }
        }
        if (auto store = mlir::dyn_cast<cir::StoreOp>(op)) {
          int f = flagOf(store.getAddr());
          if (f >= 0)
            ++flagStores[f];
        }
        setSkip(op);
        transferOp(op, s);
        skipSlot = -1;
      }

      // Terminators.
      Location loc = term->getLoc();
      if (mlir::isa<cir::UnreachableOp, cir::TrapOp>(term))
        continue;
      if (auto ret = mlir::dyn_cast<cir::ReturnOp>(term)) {
        for (Value v : ret.getOperands())
          if (auto load = v.getDefiningOp<cir::LoadOp>())
            if (SlotRef r = rootOf(load.getAddr()))
              if (r.whole && results[r.slot].unproved.empty() &&
                  (s.slots[r.slot] == Live || s.slots[r.slot] == MovedFrom))
                s.slots[r.slot] = Returned;
        exitCheck(s, /*unwinding=*/false, loc);
        continue;
      }
      if (mlir::isa<cir::ResumeFlatOp, cir::ResumeOp>(term)) {
        exitCheck(s, /*unwinding=*/true, loc);
        continue;
      }
      if (auto tryCall = mlir::dyn_cast<cir::TryCallOp>(term)) {
        bool initsOnNormalEdge = false;
        SlotRef initSlot;
        setSkip(*term);
        transferCall(*term, s, initsOnNormalEdge, initSlot);
        skipSlot = -1;
        // A constructor that throws leaves no object: only the normal edge
        // sees the initialization.
        PathState normal = s;
        if (initsOnNormalEdge)
          init(normal, initSlot, loc);
        if (addState(tryCall.getNormalDest(), normal))
          worklist.push_back(tryCall.getNormalDest());
        if (addState(tryCall.getUnwindDest(), s))
          worklist.push_back(tryCall.getUnwindDest());
        continue;
      }
      if (auto brCond = mlir::dyn_cast<cir::BrCondOp>(term)) {
        auto it = loaded.find(brCond.getCond());
        bool takeTrue = true, takeFalse = true;
        PathState t = s, f = s;
        if (it != loaded.end()) {
          int flag = it->second.first;
          bool negated = it->second.second;
          bool unchanged = loadEpoch[brCond.getCond()] == flagStores[flag];
          int8_t value = s.flags[flag];
          if (value >= 0 && unchanged) {
            bool cond = (value == 1) != negated;
            takeTrue = cond;
            takeFalse = !cond;
          } else {
            if (unchanged) {
              t.flags[flag] = negated ? 0 : 1;
              f.flags[flag] = negated ? 1 : 0;
            }
            t.guessed = f.guessed = true;
          }
        }
        if (takeTrue && addState(brCond.getDestTrue(), t))
          worklist.push_back(brCond.getDestTrue());
        if (takeFalse && addState(brCond.getDestFalse(), f))
          worklist.push_back(brCond.getDestFalse());
        continue;
      }
      if (mlir::isa<cir::BrOp, cir::SwitchFlatOp>(term)) {
        for (Block *succ : term->getSuccessors())
          if (addState(succ, s))
            worklist.push_back(succ);
        continue;
      }
      // Anything else (indirect branches, unknown terminators).
      for (unsigned i = 0, e = results.size(); i < e; ++i)
        giveUp(i, "unsupported terminator");
    }
  }

  for (unsigned i = 0, e = results.size(); i < e; ++i)
    out[slotIds[i]] = std::move(results[i]);
}

//===----------------------------------------------------------------------===//
// Module driver and reporting
//===----------------------------------------------------------------------===//

namespace {

struct ModuleReport {
  unsigned slots = 0, proved = 0, violations = 0, unproved = 0, relocated = 0;
  llvm::StringMap<std::array<unsigned, 3>> byClass; // proved/violation/unproved
  llvm::StringMap<unsigned> reasons;
  llvm::StringMap<unsigned> violationKinds;
  llvm::json::Array samples; // violations, capped
  bool flattenFailed = false;
};

std::string locString(Location loc) {
  std::string s;
  llvm::raw_string_ostream os(s);
  if (auto fused = mlir::dyn_cast<FusedLoc>(loc))
    if (!fused.getLocations().empty())
      loc = fused.getLocations().front();
  loc.print(os);
  return s;
}

} // namespace

static void writeReport(ModuleOp module, llvm::StringRef point,
                        const ModuleReport &rep, double millis) {
  if (clStatsDir.empty())
    return;
  llvm::json::Object classes;
  for (const auto &e : rep.byClass)
    classes[e.getKey()] =
        llvm::json::Array{e.getValue()[0], e.getValue()[1], e.getValue()[2]};
  llvm::json::Object reasons, kinds;
  for (const auto &e : rep.reasons)
    reasons[e.getKey()] = e.getValue();
  for (const auto &e : rep.violationKinds)
    kinds[e.getKey()] = e.getValue();
  llvm::json::Object line{
      {"unit", locString(module.getLoc())},
      {"point", point},
      {"slots", rep.slots},
      {"proved", rep.proved},
      {"violations", rep.violations},
      {"unproved", rep.unproved},
      {"relocated", rep.relocated},
      {"flatten_failed", rep.flattenFailed},
      {"by_class", std::move(classes)},
      {"unproved_reasons", std::move(reasons)},
      {"violation_kinds", std::move(kinds)},
      {"samples", llvm::json::Array(rep.samples)},
      {"ms", millis},
  };
  if (clStatsDir == "-") {
    // One line per check on stderr, for builds whose compiles run remotely.
    llvm::errs() << "cir-object-lifetimes: "
                 << llvm::json::Value(std::move(line)) << "\n";
    return;
  }
  llvm::sys::fs::create_directories(clStatsDir);
  llvm::SmallString<256> path;
  int fd;
  if (llvm::sys::fs::createUniqueFile(clStatsDir + "/ovl-%%%%%%%%%%%%.jsonl",
                                      fd, path))
    return;
  llvm::raw_fd_ostream os(fd, /*shouldClose=*/true);
  os << llvm::json::Value(std::move(line)) << "\n";
}

LogicalResult
cir::verifyObjectLifetimes(ModuleOp module, llvm::StringRef point,
                           cir::ObjectLifetimeCheck mode,
                           cir::ObjectLifetimeBaseline *baseline) {
  if (mode == cir::ObjectLifetimeCheck::Off ||
      mode == cir::ObjectLifetimeCheck::Default)
    return success();
  auto start = std::chrono::steady_clock::now();

  // Number every alloca of the original, in walk order; the copy carries the
  // numbers through flattening.
  llvm::SmallVector<cir::AllocaOp> originals;
  module.walk([&](cir::AllocaOp a) { originals.push_back(a); });
  // Destroy operations of the original, by the slot number of their object,
  // for the ownership class.
  if (baseline && baseline->recorded && point.contains("inline"))
    baseline->inlined = true;
  OwningOpRef<ModuleOp> copy(module.clone());
  {
    int64_t id = 0;
    Builder b(copy->getContext());
    copy->walk([&](cir::AllocaOp a) {
      if (baseline && baseline->recorded) {
        Operation *orig = originals[id];
        auto it = baseline->slots.find(orig);
        if (it != baseline->slots.end() &&
            it->second.type == originals[id].getAllocaType()) {
          a->setAttr(kRequiredAttr, b.getUnitAttr());
          if (it->second.visibleInit)
            a->setAttr(kHadInitAttr, b.getUnitAttr());
          if (baseline->inlined)
            a->setAttr(kDestroySitesAttr,
                       b.getI64IntegerAttr(it->second.destroySites));
          if (it->second.calleeDestroyed)
            a->setAttr(kCalleeDestroyedAttr, b.getUnitAttr());
        }
      }
      a->setAttr(kSlotIdAttr, b.getI64IntegerAttr(id++));
    });
  }
  // The slot number of the object an address points into, or -1.
  auto slotIdOf = [](Value v) -> int64_t {
    for (unsigned d = 0; d < 32 && v; ++d) {
      Operation *def = v.getDefiningOp();
      if (!def)
        return -1;
      if (mlir::isa<cir::AllocaOp>(def)) {
        auto id = def->getAttrOfType<IntegerAttr>(kSlotIdAttr);
        return id ? id.getInt() : -1;
      }
      if (!mlir::isa<cir::CastOp, cir::GetMemberOp, cir::PtrStrideOp,
                     cir::BaseClassAddrOp, cir::GetElementOp>(def) ||
          def->getNumOperands() == 0)
        return -1;
      v = def->getOperand(0);
    }
    return -1;
  };
  auto clearRegions = [](Operation *op) {
    for (Region &region : op->getRegions()) {
      for (Block &block : region)
        block.dropAllDefinedValueUses();
      region.dropAllReferences();
      region.getBlocks().clear();
    }
  };
  // The destroy operations' ownership class, per slot number; slots that
  // cannot be checked, per slot number.
  llvm::DenseMap<int64_t, std::string> classOf;
  llvm::DenseMap<int64_t, std::string> preUnproved;
  // Only the region operations that flattening handles stay as they are.
  // Lowering prepares the others (array construction and destruction,
  // function-local static initialization, global initializers) before it
  // flattens; here they become opaque markers.
  // Marks an operation moved out of a construction or destruction body with
  // the slot it builds or destroys. A cir.obj.init or cir.obj.destroy nested
  // in the body, and what it moved out of its own body, keep their own slot,
  // except that one in a construction body that builds or destroys a member
  // of the object under construction (an aggregate built member by member)
  // is part of building it.
  Builder b(copy->getContext());
  // Destructor calls that replaced their cir.obj.destroy (below): like the
  // operation, they destroy their own slot wherever they sit.
  llvm::SmallPtrSet<Operation *, 16> destroyCalls;
  // Whether an address is the slot itself, reached through no member.
  auto isWholeSlot = [](Value v) {
    for (unsigned d = 0; d < 32 && v; ++d) {
      Operation *def = v.getDefiningOp();
      if (!def)
        return false;
      if (mlir::isa<cir::AllocaOp>(def))
        return true;
      auto cast = mlir::dyn_cast<cir::CastOp>(def);
      if (!cast || (cast.getKind() != cir::CastKind::bitcast &&
                    cast.getKind() != cir::CastKind::address_space))
        return false;
      v = cast.getSrc();
    }
    return false;
  };
  // `initWhole`: the construction builds the whole slot. Only then is a
  // nested operation on a member of it part of the building; a construction
  // of a member, such as a placement new into a union member, does not own
  // the destruction of the enclosing object in its cleanup.
  bool initWhole = false;
  auto tagBody = [&](Operation *nested, llvm::StringRef attr, int64_t id) {
    if (destroyCalls.contains(nested))
      return WalkResult::skip();
    if (mlir::isa<cir::ObjDestroyOp, cir::ObjInitOp>(nested)) {
      Value addr = mlir::isa<cir::ObjInitOp>(nested)
                       ? mlir::cast<cir::ObjInitOp>(nested).getAddr()
                       : mlir::cast<cir::ObjDestroyOp>(nested).getAddr();
      if (attr == kInInitAttr && id >= 0 && initWhole && slotIdOf(addr) == id &&
          !nested->hasAttr(kInInitAttr) && !nested->hasAttr(kInDestroyAttr))
        nested->setAttr(attr, b.getI64IntegerAttr(id));
      return WalkResult::skip();
    }
    if (!nested->hasAttr(kInInitAttr) && !nested->hasAttr(kInDestroyAttr))
      nested->setAttr(attr, b.getI64IntegerAttr(id));
    return WalkResult::advance();
  };
  // A construction operation becomes its body followed by the operation with
  // an empty body: the object exists once the body completes normally, and
  // the body keeps its exception edges.
  {
    llvm::SmallVector<cir::ObjInitOp> inits;
    copy->walk([&](cir::ObjInitOp op) { inits.push_back(op); });
    for (cir::ObjInitOp op : inits) {
      Region &body = op.getBody();
      if (body.empty())
        continue;
      int64_t id = slotIdOf(op.getAddr());
      initWhole = isWholeSlot(op.getAddr());
      Block &block = body.front();
      Operation *yield = block.getTerminator();
      for (Operation &inner :
           llvm::make_range(block.begin(), yield->getIterator()))
        inner.walk<WalkOrder::PreOrder>([&](Operation *nested) {
          return tagBody(nested, kInInitAttr, id);
        });
      op->getBlock()->getOperations().splice(
          op->getIterator(), block.getOperations(), block.begin(),
          yield->getIterator());
      body.dropAllReferences();
      body.getBlocks().clear();
    }
  }
  // A destruction operation becomes the operation with an empty body
  // followed by its body: the object's lifetime ends when its destructor
  // starts, and the body keeps its exception edges. The cleanup of a
  // destructor that throws then runs on an object already destroyed, as the
  // expanded code does. A cir.obj.init or cir.obj.destroy nested in the body
  // is its own operation and keeps its own slot.
  {
    llvm::SmallVector<cir::ObjDestroyOp> destroys;
    copy->walk([&](cir::ObjDestroyOp op) { destroys.push_back(op); });
    for (cir::ObjDestroyOp op : destroys) {
      Region &body = op.getBody();
      if (body.empty() || op.getArray())
        continue;
      int64_t id = slotIdOf(op.getAddr());
      Block &block = body.front();
      Operation *yield = block.getTerminator();
      // A destruction whose body is its destructor call alone becomes that
      // call, which destroys the object as the operation does. The copy then
      // has the ops of the expanded code wherever the bodies are single
      // calls, so flattening builds the same exception paths for both: its
      // cleanup sharing groups the ops of a landing pad, and the operation
      // next to its call would group them differently.
      if (std::optional<llvm::StringRef> dtor = op.getDtor()) {
        auto call = mlir::dyn_cast<cir::CallOp>(block.front());
        if (call && call->getNextNode() == yield && call.getCallee() == *dtor) {
          if (id >= 0)
            classOf[id] = cir::stringifyOwnershipClass(op.getOwnership()).str();
          // A destruction of the slot under construction, inside a
          // construction body, stays part of that construction.
          if (auto tag = op->getAttrOfType<IntegerAttr>(kInInitAttr))
            call->setAttr(kInInitAttr, tag);
          call->moveBefore(op);
          op->erase();
          destroyCalls.insert(call);
          continue;
        }
      }
      for (Operation &inner :
           llvm::make_range(block.begin(), yield->getIterator()))
        inner.walk<WalkOrder::PreOrder>([&](Operation *nested) {
          return tagBody(nested, kInDestroyAttr, id);
        });
      op->getBlock()->getOperations().splice(
          std::next(op->getIterator()), block.getOperations(), block.begin(),
          yield->getIterator());
      body.dropAllReferences();
      body.getBlocks().clear();
    }
  }
  copy->walk<WalkOrder::PreOrder>([&](Operation *op) {
    if (auto global = mlir::dyn_cast<cir::GlobalOp>(op)) {
      clearRegions(op);
      return WalkResult::skip();
    }
    if (op->getNumRegions() == 0 ||
        mlir::isa<ModuleOp, cir::FuncOp, cir::ScopeOp, cir::IfOp, cir::SwitchOp,
                  cir::CaseOp, cir::LoopOpInterface, cir::TernaryOp, cir::TryOp,
                  cir::CleanupScopeOp, cir::CallOp, cir::AwaitOp>(op))
      return WalkResult::advance();
    if (auto destroy = mlir::dyn_cast<cir::ObjDestroyOp>(op)) {
      int64_t id = slotIdOf(destroy.getAddr());
      if (id >= 0)
        classOf[id] =
            cir::stringifyOwnershipClass(destroy.getOwnership()).str();
    } else if (auto init = mlir::dyn_cast<cir::ObjInitOp>(op)) {
      int64_t id = slotIdOf(init.getAddr());
      if (id >= 0)
        classOf.try_emplace(
            id, cir::stringifyOwnershipClass(init.getOwnership()).str());
    } else if (mlir::isa<cir::ArrayCtor, cir::ArrayDtor>(op)) {
      if (op->getNumOperands() > 0) {
        int64_t id = slotIdOf(op->getOperand(0));
        if (id >= 0)
          preUnproved.try_emplace(id, "array of objects");
      }
    } else {
      // A slot used inside an operation the copy cannot flatten.
      op->walk([&](Operation *nested) {
        for (Value operand : nested->getOperands()) {
          int64_t id = slotIdOf(operand);
          if (id >= 0)
            preUnproved.try_emplace(id, "used inside an unflattened region");
        }
      });
    }
    clearRegions(op);
    return WalkResult::skip();
  });

  ModuleReport rep;
  llvm::DenseMap<int64_t, SlotResult> results;
  {
    PassManager pm(copy->getContext());
    pm.enableVerifier(false);
    pm.addPass(mlir::createHoistAllocasPass());
    pm.addPass(mlir::createCIRFlattenCFGPass());
    pm.addPass(mlir::createGotoSolverPass());
    if (failed(pm.run(*copy)))
      rep.flattenFailed = true;
  }
  if (!rep.flattenFailed) {
    mlir::SymbolTable symbols(*copy);
    for (auto func : copy->getOps<cir::FuncOp>()) {
      if (func.isDeclaration())
        continue;
      FunctionChecker checker(func, symbols, clStateCap, preUnproved);
      checker.run(results);
    }
  }

  bool failedCheck = false;
  bool recordBaseline = baseline && !baseline->recorded;
  for (auto &[id, r] : results) {
    if (id < 0 || id >= (int64_t)originals.size())
      continue;
    cir::AllocaOp orig = originals[id];
    if (recordBaseline)
      baseline->slots[orig] = {orig.getAllocaType(), r.visibleInit,
                               r.destroySites, classOf.lookup(id),
                               orig->hasAttr(kCalleeDestroyedAttr)};
    if (clDebug) {
      auto f = orig->getParentOfType<cir::FuncOp>();
      llvm::errs() << "object-lifetime[" << point << "] "
                   << (f ? f.getSymName() : "?") << " '" << orig.getName()
                   << "': ";
      if (!r.violations.empty()) {
        llvm::errs() << "VIOLATION";
        for (auto &[kind, loc] : r.violations)
          llvm::errs() << " {" << kind << " @ " << locString(loc) << "}";
      } else if (!r.unproved.empty()) {
        llvm::errs() << "unproved: " << r.unproved;
      } else {
        llvm::errs() << "proved";
      }
      if (r.relocated)
        llvm::errs() << " (relocated)";
      llvm::errs() << "\n";
    }
    auto it = classOf.find(id);
    std::string cls = it != classOf.end() ? it->second : r.cls;
    if (it == classOf.end() && baseline && baseline->recorded) {
      auto b = baseline->slots.find(orig);
      if (b != baseline->slots.end() && !b->second.ownership.empty())
        cls = b->second.ownership;
    }
    auto &counts = rep.byClass[cls];
    ++rep.slots;
    if (r.relocated)
      ++rep.relocated;
    if (!r.violations.empty()) {
      ++rep.violations;
      ++counts[1];
      for (auto &[kind, loc] : r.violations) {
        ++rep.violationKinds[kind];
        if (rep.samples.size() < 50) {
          auto f = orig->getParentOfType<cir::FuncOp>();
          rep.samples.push_back(llvm::json::Object{
              {"function", f ? f.getSymName().str() : std::string()},
              {"slot", orig.getName().str()},
              {"kind", kind},
              {"loc", locString(loc)},
          });
        }
        if (mode == cir::ObjectLifetimeCheck::Error) {
          orig.emitError() << "object lifetime violation at '" << point
                           << "': '" << orig.getName() << "' " << kind << " ("
                           << locString(loc) << ")";
          failedCheck = true;
        }
      }
    } else if (!r.unproved.empty()) {
      ++rep.unproved;
      ++counts[2];
      ++rep.reasons[r.unproved];
    } else {
      ++rep.proved;
      ++counts[0];
    }
  }
  double millis = std::chrono::duration<double, std::milli>(
                      std::chrono::steady_clock::now() - start)
                      .count();
  writeReport(module, point, rep, millis);
  if (recordBaseline)
    baseline->recorded = true;
  return failure(failedCheck);
}

namespace {
struct VerifyObjectLifetimesPass
    : public impl::VerifyObjectLifetimesBase<VerifyObjectLifetimesPass> {
  void runOnOperation() override {
    cir::ObjectLifetimeCheck mode = cir::objectLifetimeCheckMode(false);
    if (mode == cir::ObjectLifetimeCheck::Off ||
        mode == cir::ObjectLifetimeCheck::Default)
      mode = cir::ObjectLifetimeCheck::Error;
    if (failed(cir::verifyObjectLifetimes(getOperation(), point, mode,
                                          /*baseline=*/nullptr)))
      signalPassFailure();
  }
};

/// Checks object lifetimes after every pass of a pipeline.
struct ObjectLifetimeInstrumentation : public PassInstrumentation {
  ObjectLifetimeInstrumentation(cir::ObjectLifetimeCheck mode,
                                cir::ObjectLifetimeBaseline *baseline)
      : mode(mode), baseline(baseline) {}
  void runAfterPass(Pass *pass, Operation *op) override {
    auto module = mlir::dyn_cast<ModuleOp>(op);
    if (!module)
      return;
    (void)cir::verifyObjectLifetimes(module, pass->getArgument(), mode,
                                     baseline);
  }
  cir::ObjectLifetimeCheck mode;
  cir::ObjectLifetimeBaseline *baseline;
};
} // namespace

std::unique_ptr<Pass> mlir::createVerifyObjectLifetimesPass() {
  return std::make_unique<VerifyObjectLifetimesPass>();
}

void cir::addObjectLifetimeInstrumentation(
    PassManager &pm, cir::ObjectLifetimeCheck mode,
    cir::ObjectLifetimeBaseline *baseline) {
  pm.addInstrumentation(
      std::make_unique<ObjectLifetimeInstrumentation>(mode, baseline));
}

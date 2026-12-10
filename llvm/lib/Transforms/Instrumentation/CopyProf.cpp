//===-- CopyProf.cpp ------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// This file implements the LLVM IR instrumentation passes for CopyProf.
/// It adds enter/exit callbacks to C++ special member functions, and
/// instruments store instructions, memory intrinsics, and atomic
/// read-modify-writes.
///
/// The basic idea of the CopyProf algorithm works like this:
/// An object copy Y is made from original object X. The shadow memory
/// corresponding to (and owned by) Y is marked as "copied". Any subsequent
/// memory store to the memory corresponding to Y marks the shadow memory as
/// "modified". When Y is destroyed and all of its corresponding shadow memory
/// is marked as "copied", the object is reported as an unnecessary copy.
///
//===----------------------------------------------------------------------===//

#include "llvm/Transforms/Instrumentation/CopyProf.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instruction.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/Transforms/Utils/Instrumentation.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include <array>
#include <cstddef>
#include <cstdint>

// TODO: Convert CopyProfPass and CopyProfStoresPass to module passes so that
// the runtime callbacks can be cached, thus avoiding repetitive symbol table
// lookups.

using namespace llvm;

// Names for the module c'tor to initialize the runtime, and the runtime
// initialization function itself.
constexpr StringRef CopyProfModuleCtorName = "copyprof.module_ctor";
constexpr StringRef CopyProfInitName = "__copyprof_init_once";

// Runtime callback function names.
constexpr StringRef CopyProfCtorEnterCallbackName =
    "__copyprof_ctor_enter_callback";
constexpr StringRef CopyProfCtorExitCallbackName =
    "__copyprof_ctor_exit_callback";
constexpr StringRef CopyProfCopyCtorEnterCallbackName =
    "__copyprof_copy_ctor_enter_callback";
constexpr StringRef CopyProfCopyCtorExitCallbackName =
    "__copyprof_copy_ctor_exit_callback";
constexpr StringRef CopyProfCopyAssignOpEnterCallbackName =
    "__copyprof_copy_assign_op_enter_callback";
constexpr StringRef CopyProfCopyAssignOpExitCallbackName =
    "__copyprof_copy_assign_op_exit_callback";
constexpr StringRef CopyProfDtorEnterCallbackName =
    "__copyprof_dtor_enter_callback";
constexpr StringRef CopyProfDtorExitCallbackName =
    "__copyprof_dtor_exit_callback";
constexpr StringRef CopyProfStoreCallbackName = "__copyprof_store_callback";
// Descriptor extension (additive; the upstream-shaped enter callbacks
// keep working with a null descriptor).
constexpr StringRef CopyProfCopyEnterCallbackName =
    "__copyprof_copy_enter_callback";
// Descriptor version. Keep in sync with kCopyProfDescriptorVersion in
// compiler-rt/lib/copyprof/copyprof_descriptor.h.
constexpr uint32_t kCopyProfDescriptorVersion = 1;
constexpr StringRef kCopyProfDescriptorSection = ".copyprof_desc";

// Attribute strings used by the frontend to mark special member functions.
constexpr StringRef CopyProfCtorAttr = "copyprof-ctor";
constexpr StringRef CopyProfCopyCtorAttr = "copyprof-copy-ctor";
constexpr StringRef CopyProfCopyAssignAttr = "copyprof-copy-assign-op";
constexpr StringRef CopyProfDtorAttr = "copyprof-dtor";

// Android apps get the runtime from an LD_PRELOADed shared library or from
// libc++_shared, neither of which every instrumented DSO links against, so
// instrumented DSOs must link with the runtime symbols unresolved regardless of
// -z defs / --no-undefined.
static cl::opt<bool> ClWeakRuntimeCallbacks(
    "copyprof-weak-runtime-callbacks",
    cl::desc("Declare the CopyProf runtime entry points extern_weak "
             "(always on for Android targets)"),
    cl::Hidden, cl::init(false));

static bool runtimeDeclsAreWeak(const Module &M) {
  return ClWeakRuntimeCallbacks || Triple(M.getTargetTriple()).isAndroid();
}

static void maybeMakeRuntimeDeclsWeak(Module &M) {
  if (!runtimeDeclsAreWeak(M))
    return;
  for (StringRef Name :
       {CopyProfInitName, CopyProfCtorEnterCallbackName,
        CopyProfCtorExitCallbackName, CopyProfCopyCtorEnterCallbackName,
        CopyProfCopyCtorExitCallbackName, CopyProfCopyAssignOpEnterCallbackName,
        CopyProfCopyAssignOpExitCallbackName, CopyProfDtorEnterCallbackName,
        CopyProfDtorExitCallbackName, CopyProfStoreCallbackName,
        CopyProfCopyEnterCallbackName})
    if (Function *F = M.getFunction(Name); F && F->isDeclaration())
      F->setLinkage(GlobalValue::ExternalWeakLinkage);
}

// A DSO whose loader scope lacks the runtime (loaded before it, or not
// depending on it) sees null weak entry points. Instrumented code calls them
// through a module-local wrapper that skips the call, so such a DSO runs
// uninstrumented; checking at each call site instead would add a branch per
// instrumented store.
static FunctionCallee guardIfWeak(Module &M, FunctionCallee Callee) {
  auto *Target = cast<Function>(Callee.getCallee());
  if (!Target->hasExternalWeakLinkage())
    return Callee;
  std::string Name = (Target->getName() + ".guarded").str();
  if (Function *F = M.getFunction(Name))
    return F;
  LLVMContext &Ctx = M.getContext();
  Function *F = Function::Create(Callee.getFunctionType(),
                                 GlobalValue::InternalLinkage, Name, M);
  F->setAttributes(Target->getAttributes());
  F->addFnAttr(Attribute::NoInline);
  F->addFnAttr(Attribute::DisableSanitizerInstrumentation);
  BasicBlock *Entry = BasicBlock::Create(Ctx, "", F);
  BasicBlock *Call = BasicBlock::Create(Ctx, "call", F);
  BasicBlock *Ret = BasicBlock::Create(Ctx, "ret", F);
  IRBuilder<> IRB(Entry);
  IRB.CreateCondBr(IRB.CreateIsNotNull(Target), Call, Ret);
  IRB.SetInsertPoint(Call);
  SmallVector<Value *, 4> Args(llvm::make_pointer_range(F->args()));
  IRB.CreateCall(Callee, Args);
  IRB.CreateBr(Ret);
  IRB.SetInsertPoint(Ret);
  IRB.CreateRetVoid();
  return F;
}

static bool insertModuleCtor(Module &M) {
  bool Modified = false;
  getOrCreateSanitizerCtorAndInitFunctions(
      M, CopyProfModuleCtorName, CopyProfInitName,
      /*InitArgTypes=*/{},
      /*InitArgs=*/{},
      [&](Function *Ctor, FunctionCallee) {
        // Mark the ctor so it's never instrumented itself.
        Ctor->addFnAttr(Attribute::DisableSanitizerInstrumentation);
        appendToGlobalCtors(M, Ctor, 0);
        Modified = true;
      },
      /*VersionCheckName=*/"", /*Weak=*/runtimeDeclsAreWeak(M));
  maybeMakeRuntimeDeclsWeak(M);
  return Modified;
}

static bool isCopyProfCandidate(const Function &F) {
  // Must not instrument functions that are explicitly disallowed for
  // instrumentation, or naked functions.
  if (F.isDeclaration() ||
      F.hasFnAttribute(Attribute::DisableSanitizerInstrumentation) ||
      F.hasFnAttribute(Attribute::Naked))
    return false;

  if (!F.hasFnAttribute(CopyProfCtorAttr) &&
      !F.hasFnAttribute(CopyProfCopyCtorAttr) &&
      !F.hasFnAttribute(CopyProfCopyAssignAttr) &&
      !F.hasFnAttribute(CopyProfDtorAttr))
    return false;

  // Don't instrument a function at all if it ends in a tail call.
  // Alternatively, the exit callback could be placed before the tail call, but
  // that would risk missing observable side-effects needed by CopyProf to infer
  // memory ownership (potentially leading to false positive reports).
  // For example, if the tail would deallocate memory then CopyProf would be
  // unable to inspect that memory and the object could be misclassified as
  // having been unnecessarily copied. Skipping functions ending in musttail
  // calls therefore favors false negatives over false positives.
  for (const BasicBlock &BB : F)
    if (BB.getTerminatingMustTailCall())
      return false;

  return true;
}

static bool isCopyProfStoresCandidate(const Function &F) {
  return !F.isDeclaration() &&
         !F.hasFnAttribute(Attribute::DisableSanitizerInstrumentation) &&
         !F.hasFnAttribute(Attribute::Naked);
}

// Returns the object size in bytes that was stored in the given function
// attribute during parsing in the frontend.
static size_t getAttrValueAsInt(const Function &F, StringRef Attr) {
  size_t IntValue = 0;
  [[maybe_unused]] bool Success =
      to_integer<size_t>(F.getFnAttribute(Attr).getValueAsString(), IntValue,
                         /*Base=*/10);
  assert(Success &&
         "Unable to parse object size from CopyProf function attribute value.");
  return IntValue;
}

namespace {

// Instruments special member functions to call into the CopyProf runtime.
class CopyProf {
public:
  explicit CopyProf(Module &M);
  bool instrumentFunction(Function &F);

private:
  void insertCallback(Function &F, size_t ObjSize, unsigned NumArgs,
                      FunctionCallee Callback, FunctionCallee ExitCallback);
  // Descriptor extension: emits the module-local copy descriptor for
  // a copy-ctor/copy-assign function and instruments it with the unified
  // descriptor-carrying enter callback.
  void insertCopyCallback(Function &F, size_t ObjSize,
                          FunctionCallee ExitCallback, uint32_t Kind);

  Type *IntPtrTy;
  FunctionCallee CtorEnterCallback;
  FunctionCallee CtorExitCallback;
  FunctionCallee CopyCtorEnterCallback;
  FunctionCallee CopyEnterCallback;
  FunctionCallee CopyCtorExitCallback;
  FunctionCallee CopyAssignOpEnterCallback;
  FunctionCallee CopyAssignOpExitCallback;
  FunctionCallee DtorEnterCallback;
  FunctionCallee DtorExitCallback;
};

// Late-stage pass that instruments store instructions after all optimizations
// have run (to avoid instrumenting stores that would be eliminated).
class CopyProfStores {
public:
  explicit CopyProfStores(Module &M);
  bool instrumentFunction(Function &F);

private:
  Type *IntPtrTy;
  FunctionCallee StoreCallback;
};

} // namespace

CopyProf::CopyProf(Module &M) {
  LLVMContext &Ctx = M.getContext();
  IRBuilder<> IRB(Ctx);
  IntPtrTy = IRB.getIntPtrTy(M.getDataLayout());
  Type *PtrTy = IRB.getPtrTy();
  Type *VoidTy = IRB.getVoidTy();
  // CopyProf callbacks never throw exceptions.
  AttributeList Attr;
  Attr = Attr.addFnAttribute(Ctx, Attribute::NoUnwind);
  CtorEnterCallback = M.getOrInsertFunction(CopyProfCtorEnterCallbackName, Attr,
                                            VoidTy, PtrTy, IntPtrTy);
  CtorExitCallback = M.getOrInsertFunction(CopyProfCtorExitCallbackName, Attr,
                                           VoidTy, PtrTy, IntPtrTy);
  CopyCtorEnterCallback = M.getOrInsertFunction(
      CopyProfCopyCtorEnterCallbackName, Attr, VoidTy, PtrTy, PtrTy, IntPtrTy);
  CopyEnterCallback =
      M.getOrInsertFunction(CopyProfCopyEnterCallbackName, Attr, VoidTy, PtrTy,
                            PtrTy, IntPtrTy, PtrTy);
  CopyCtorExitCallback = M.getOrInsertFunction(
      CopyProfCopyCtorExitCallbackName, Attr, VoidTy, PtrTy, PtrTy, IntPtrTy);
  CopyAssignOpEnterCallback =
      M.getOrInsertFunction(CopyProfCopyAssignOpEnterCallbackName, Attr, VoidTy,
                            PtrTy, PtrTy, IntPtrTy);
  CopyAssignOpExitCallback =
      M.getOrInsertFunction(CopyProfCopyAssignOpExitCallbackName, Attr, VoidTy,
                            PtrTy, PtrTy, IntPtrTy);
  DtorEnterCallback = M.getOrInsertFunction(CopyProfDtorEnterCallbackName, Attr,
                                            VoidTy, PtrTy, IntPtrTy);
  DtorExitCallback = M.getOrInsertFunction(CopyProfDtorExitCallbackName, Attr,
                                           VoidTy, PtrTy, IntPtrTy);
  maybeMakeRuntimeDeclsWeak(M);
  for (FunctionCallee *C :
       {&CtorEnterCallback, &CtorExitCallback, &CopyCtorEnterCallback,
        &CopyEnterCallback, &CopyCtorExitCallback, &CopyAssignOpEnterCallback,
        &CopyAssignOpExitCallback, &DtorEnterCallback, &DtorExitCallback})
    *C = guardIfWeak(M, *C);
}

bool CopyProf::instrumentFunction(Function &F) {
  bool Modified = true;
  if (F.hasFnAttribute(CopyProfCtorAttr))
    insertCallback(F, getAttrValueAsInt(F, CopyProfCtorAttr), /*NumArgs=*/1,
                   CtorEnterCallback, CtorExitCallback);
  else if (F.hasFnAttribute(CopyProfCopyCtorAttr))
    insertCopyCallback(F, getAttrValueAsInt(F, CopyProfCopyCtorAttr),
                       CopyCtorExitCallback,
                       /*Kind=*/0);
  else if (F.hasFnAttribute(CopyProfCopyAssignAttr))
    insertCopyCallback(F, getAttrValueAsInt(F, CopyProfCopyAssignAttr),
                       CopyAssignOpExitCallback,
                       /*Kind=*/1);
  else if (F.hasFnAttribute(CopyProfDtorAttr))
    insertCallback(F, getAttrValueAsInt(F, CopyProfDtorAttr), /*NumArgs=*/1,
                   DtorEnterCallback, DtorExitCallback);
  else
    Modified = false;

  return Modified;
}

void CopyProf::insertCallback(Function &F, size_t ObjSize, unsigned NumArgs,
                              FunctionCallee EntryCallback,
                              FunctionCallee ExitCallback) {
  auto InsertCallback = [IntPtrTy = IntPtrTy, ObjSize,
                         NumArgs](Function &F, InstrumentationIRBuilder &&IRB,
                                  FunctionCallee Callback) {
    SmallVector<Value *, 3> Args;
    // `this` is always the first argument to a special member function, but
    // copy c'tor / copy assignment operator will have the other `this` ptr
    // passed as their second argument.
    assert(NumArgs == 1 || NumArgs == 2);
    for (unsigned I = 0; I < NumArgs; ++I)
      Args.push_back(F.getArg(I));
    // The last argument to the callback is the static size of the object
    // pointed at by `this`.
    Args.push_back(ConstantInt::get(IntPtrTy, ObjSize));
    IRB.CreateCall(Callback, Args);
  };

  InsertCallback(
      F,
      InstrumentationIRBuilder{&F.getEntryBlock(),
                               F.getEntryBlock().getFirstNonPHIOrDbgOrAlloca()},
      EntryCallback);
  for (BasicBlock &BB : F) {
    Instruction *Term = BB.getTerminator();
    if (isa<ReturnInst>(Term) || isa<ResumeInst>(Term))
      InsertCallback(F, InstrumentationIRBuilder{Term}, ExitCallback);
  }
}

void CopyProf::insertCopyCallback(Function &F, size_t ObjSize,
                                  FunctionCallee ExitCallback, uint32_t Kind) {
  Module &M = *F.getParent();
  LLVMContext &Ctx = M.getContext();
  Type *I32Ty = Type::getInt32Ty(Ctx);
  Type *I64Ty = Type::getInt64Ty(Ctx);
  Type *PtrTy = PointerType::get(Ctx, /*AddressSpace=*/0);
  // Must match CopyProfCopyDescriptor: {i32, i32, i64, ptr, i64}.
  StructType *DescTy =
      StructType::get(Ctx, {I32Ty, I32Ty, I64Ty, PtrTy, I64Ty});

  // NUL-terminated original linkage name; survives inlining because the
  // descriptor global is referenced from the (possibly inlined) SMF body.
  Constant *NameStr = ConstantDataArray::getString(Ctx, F.getName(),
                                                   /*AddNull=*/true);
  auto *NameGV = new GlobalVariable(M, NameStr->getType(), /*isConstant=*/true,
                                    GlobalValue::PrivateLinkage, NameStr,
                                    "__copyprof.descname." + F.getName());
  NameGV->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
  Constant *Zero = ConstantInt::get(I64Ty, 0);
  Constant *NamePtr = ConstantExpr::getGetElementPtr(
      NameGV->getValueType(), NameGV, ArrayRef<Constant *>({Zero, Zero}));

  Constant *DescInit = ConstantStruct::get(
      DescTy, {ConstantInt::get(I32Ty, kCopyProfDescriptorVersion),
               ConstantInt::get(I32Ty, Kind), ConstantInt::get(I64Ty, ObjSize),
               NamePtr, ConstantInt::get(I64Ty, F.getName().size())});
  auto *DescGV = new GlobalVariable(M, DescTy, /*isConstant=*/true,
                                    GlobalValue::PrivateLinkage, DescInit,
                                    "__copyprof.desc." + F.getName());
  DescGV->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
  DescGV->setSection(kCopyProfDescriptorSection);

  // Entry goes through the unified descriptor-carrying callback; exits keep
  // their existing per-kind callbacks.
  InstrumentationIRBuilder EntryIRB{
      &F.getEntryBlock(), F.getEntryBlock().getFirstNonPHIOrDbgOrAlloca()};
  assert(F.arg_size() >= 2 && "copy functions take this + other");
  std::array<Value *, 4> EntryArgs = {
      F.getArg(0), F.getArg(1), ConstantInt::get(IntPtrTy, ObjSize), DescGV};
  EntryIRB.CreateCall(CopyEnterCallback, EntryArgs);
  for (BasicBlock &BB : F) {
    Instruction *Term = BB.getTerminator();
    if (!isa<ReturnInst>(Term) && !isa<ResumeInst>(Term))
      continue;
    InstrumentationIRBuilder ExitIRB{Term};
    std::array<Value *, 3> ExitArgs = {F.getArg(0), F.getArg(1),
                                       ConstantInt::get(IntPtrTy, ObjSize)};
    ExitIRB.CreateCall(ExitCallback, ExitArgs);
  }
}

CopyProfStores::CopyProfStores(Module &M) {
  LLVMContext &Ctx = M.getContext();
  IRBuilder<> IRB(Ctx);
  IntPtrTy = IRB.getIntPtrTy(M.getDataLayout());
  Type *PtrTy = IRB.getPtrTy();
  Type *VoidTy = IRB.getVoidTy();
  // CopyProf callbacks never throw exceptions.
  AttributeList Attr;
  Attr = Attr.addFnAttribute(Ctx, Attribute::NoUnwind);
  StoreCallback = M.getOrInsertFunction(CopyProfStoreCallbackName, Attr, VoidTy,
                                        PtrTy, IntPtrTy);
  maybeMakeRuntimeDeclsWeak(M);
  StoreCallback = guardIfWeak(M, StoreCallback);
}

bool CopyProfStores::instrumentFunction(Function &F) {
  // TODO: Skip stores to alloca if only made of fundamental types, arrays
  // thereof and (possibly) class types that are trivial and aggregate.
  const DataLayout &DL = F.getParent()->getDataLayout();
  auto AddrSpaceIsDefault = [](Value *Ptr) {
    return Ptr->getType()->getPointerAddressSpace() == 0;
  };
  // (instruction to insert before, destination address, byte count). The size
  // is constant except for memory intrinsics, whose length is dynamic.
  struct Write {
    Instruction *InsertBefore;
    Value *Addr;
    Value *Size;
  };
  SmallVector<Write, 16> ToInstrument;
  for (BasicBlock &BB : F) {
    for (Instruction &I : BB) {
      if (I.getMetadata(LLVMContext::MD_nosanitize))
        continue;
      // Scalable vector writes have no compile-time-constant size, so they
      // are skipped wherever they appear below.
      if (auto *SI = dyn_cast<StoreInst>(&I)) {
        if (!AddrSpaceIsDefault(SI->getPointerOperand()))
          continue;
        TypeSize TS = DL.getTypeStoreSize(SI->getValueOperand()->getType());
        if (TS.isScalable())
          continue;
        ToInstrument.push_back(
            {SI, SI->getPointerOperand(),
             ConstantInt::get(IntPtrTy, TS.getFixedValue())});
      } else if (auto *MI = dyn_cast<MemIntrinsic>(&I)) {
        // memcpy/memmove/memset overwrite the whole destination range; only
        // the destination is a write (the source is merely read).
        Value *Dest = MI->getDest();
        if (!AddrSpaceIsDefault(Dest))
          continue;
        ToInstrument.push_back({MI, Dest, MI->getLength()});
        // NB: masked.store is also a CallInst, so it must be matched before
        // the by-name call handling below (which skips all intrinsics).
      } else if (auto *II = dyn_cast<IntrinsicInst>(&I);
                 II != nullptr &&
                 II->getIntrinsicID() == Intrinsic::masked_store) {
        // Conservative: masked-off lanes are not written, but covering the
        // whole vector risks only a false negative, never a false positive.
        Value *Addr = II->getArgOperand(1);
        if (!AddrSpaceIsDefault(Addr))
          continue;
        TypeSize TS = DL.getTypeStoreSize(II->getArgOperand(0)->getType());
        if (TS.isScalable())
          continue;
        ToInstrument.push_back(
            {II, Addr, ConstantInt::get(IntPtrTy, TS.getFixedValue())});
      } else if (auto *CI = dyn_cast<CallInst>(&I)) {
        // Unoptimized (or otherwise unlowered) calls to the C memory
        // functions never become intrinsics; recognize them by name. All of
        // these take (dst, src/val, len[, dstlen]), so the destination and
        // length are always operands 0 and 2.
        Function *Callee = CI->getCalledFunction();
        if (!Callee || Callee->isIntrinsic())
          continue;
        StringRef Name = Callee->getName();
        bool IsMemCall = Name == "memcpy" || Name == "memmove" ||
                         Name == "memset" || Name == "__memcpy_chk" ||
                         Name == "__memmove_chk" || Name == "__memset_chk";
        if (!IsMemCall)
          continue;
        if (CI->arg_size() != (Name.ends_with("_chk") ? 4u : 3u))
          continue;
        Value *Dest = CI->getArgOperand(0);
        Value *Len = CI->getArgOperand(2);
        if (!Dest->getType()->isPointerTy() || !Len->getType()->isIntegerTy())
          continue;
        if (!AddrSpaceIsDefault(Dest))
          continue;
        ToInstrument.push_back({CI, Dest, Len});
      } else if (auto *RMW = dyn_cast<AtomicRMWInst>(&I)) {
        Value *Ptr = RMW->getPointerOperand();
        if (!AddrSpaceIsDefault(Ptr))
          continue;
        TypeSize TS = DL.getTypeStoreSize(RMW->getValOperand()->getType());
        if (TS.isScalable())
          continue;
        ToInstrument.push_back(
            {RMW, Ptr, ConstantInt::get(IntPtrTy, TS.getFixedValue())});
      } else if (auto *CXH = dyn_cast<AtomicCmpXchgInst>(&I)) {
        // Conservative: a failed cmpxchg writes nothing, but treating it as
        // a write risks only a false negative, never a false positive.
        Value *Ptr = CXH->getPointerOperand();
        if (!AddrSpaceIsDefault(Ptr))
          continue;
        TypeSize TS = DL.getTypeStoreSize(CXH->getCompareOperand()->getType());
        if (TS.isScalable())
          continue;
        ToInstrument.push_back(
            {CXH, Ptr, ConstantInt::get(IntPtrTy, TS.getFixedValue())});
      }
    }
  }
  if (ToInstrument.empty())
    return false;

  for (auto [InsertBefore, Addr, Size] : ToInstrument) {
    InstrumentationIRBuilder IRB(InsertBefore);
    // Memory-intrinsic lengths are integers of arbitrary width; normalize to
    // the pointer width for the callback.
    if (Size->getType() != IntPtrTy)
      Size = IRB.CreateZExtOrTrunc(Size, IntPtrTy);
    std::array<Value *, 2> Args = {Addr, Size};
    IRB.CreateCall(StoreCallback, Args);
  }
  return true;
}

PreservedAnalyses CopyProfPass::run(Function &F, FunctionAnalysisManager &) {
  if (!isCopyProfCandidate(F))
    return PreservedAnalyses::all();
  CopyProf Impl(*F.getParent());
  if (!Impl.instrumentFunction(F))
    return PreservedAnalyses::all();
  PreservedAnalyses PA;
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

PreservedAnalyses ModuleCopyProfPass::run(Module &M, ModuleAnalysisManager &) {
  return insertModuleCtor(M) ? PreservedAnalyses::none()
                             : PreservedAnalyses::all();
}

PreservedAnalyses CopyProfStoresPass::run(Function &F,
                                          FunctionAnalysisManager &) {
  if (!isCopyProfStoresCandidate(F))
    return PreservedAnalyses::all();
  CopyProfStores Impl(*F.getParent());
  if (!Impl.instrumentFunction(F))
    return PreservedAnalyses::all();
  PreservedAnalyses PA;
  PA.preserveSet<CFGAnalyses>();
  return PA;
}

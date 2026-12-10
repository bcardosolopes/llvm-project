//===- IdiomRecognizer.cpp - Recognize and raise C/C++ library calls ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "PassDetail.h"
#include "StdHelpers.h"
#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/Region.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Mangle.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "clang/CIR/Dialect/Transforms/UnmodeledControlFlow.h"
#include "clang/CIR/Interfaces/ASTAttrInterfaces.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/Path.h"

using cir::CIRBaseBuilderTy;
using namespace mlir;
using namespace cir;

namespace mlir {
#define GEN_PASS_DEF_IDIOMRECOGNIZER
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

// Recognizes a cir.call that calls a standard library function represented
// by `TargetOp`, and raise it to that operation.
// If the target operation is C++ specific, `IsCXX` should be set to true.
/// A call that can unwind into a try (`exception`), owns the cleanup region
/// of a synthetic try, or reuses another call's (the share attribute) must
/// stay a call: the raised ops carry none of that, and LoweringPrepare turns
/// them back into plain calls. Raising one drops its cleanup and makes a
/// throwing call look as if it cannot throw; when it was the representative
/// cleanup of a synthetic try, FlattenCFG also asserts in buildLandingPads on
/// the sibling calls that share it.
static bool mustStayCall(CallOp call) {
  return call.getException() || !call.getCleanup().empty() ||
         call->hasAttr("cir.share_synthetic_cleanup");
}

template <typename TargetOp, bool IsCXX = true> class StdRecognizer {
private:
  // Reserved for template specialization.
  static bool checkArguments(mlir::ValueRange) { return true; }

  template <size_t... Indices>
  static TargetOp buildCall(CIRBaseBuilderTy &builder, CallOp call,
                            std::index_sequence<Indices...>) {
    return TargetOp::create(builder, call.getLoc(), call.getResult().getType(),
                            call.getCalleeAttr(), call.getOperand(Indices)...);
  }

public:
  static bool isDirectCallTo(cir::CallOp call, llvm::StringRef funcName) {
    auto callee = call.getCallee();
    if (!callee)
      return false;
    return *callee == funcName;
  }

  static bool raise(CallOp call, mlir::MLIRContext &context, bool remark) {
    constexpr int numArgs = TargetOp::getNumArgs();
    if (call.getNumOperands() != numArgs || mustStayCall(call))
      return false;

    auto callExprAttr = call.getAstAttr();
    if (!callExprAttr)
      return false;

    llvm::StringRef stdFuncName = TargetOp::getFunctionName();
    if (IsCXX && !callExprAttr.isStdFunctionCall(stdFuncName))
      return false;
    if (!IsCXX && !isDirectCallTo(call, stdFuncName))
      return false;

    if (!checkArguments(call.getArgOperands()))
      return false;

    if (remark)
      mlir::emitRemark(call.getLoc())
          << "found call to " << (IsCXX ? "std::" : "") << stdFuncName << "()";

    CIRBaseBuilderTy builder(context);
    builder.setInsertionPointAfter(call.getOperation());
    TargetOp op = buildCall(builder, call, std::make_index_sequence<numArgs>());
    call.replaceAllUsesWith(op);
    call.erase();
    return true;
  }
};

struct IdiomRecognizerPass
    : public impl::IdiomRecognizerBase<IdiomRecognizerPass> {
  IdiomRecognizerPass() = default;
  void runOnOperation() override;
  void recognizeCall(CallOp call);
  bool raiseIteratorBeginEnd(CallOp call);

  // Handle pass options
  struct Options {
    enum : unsigned {
      None = 0,
      RemarkFoundCalls = 1,
      RemarkAll = 1 << 1,
    };
    unsigned val = None;
    bool isOptionsParsed = false;

    void parseOptions(ArrayRef<llvm::StringRef> remarks) {
      if (isOptionsParsed)
        return;

      for (auto &remark : remarks) {
        val |= StringSwitch<unsigned>(remark)
                   .Case("found-calls", RemarkFoundCalls)
                   .Case("all", RemarkAll)
                   .Default(None);
      }
      isOptionsParsed = true;
    }

    void parseOptions(IdiomRecognizerPass &pass) {
      llvm::SmallVector<llvm::StringRef, 4> remarks;

      for (auto &r : pass.remarksList)
        remarks.push_back(r);

      parseOptions(remarks);
    }

    bool emitRemarkAll() { return val & RemarkAll; }
    bool emitRemarkFoundCalls() {
      return emitRemarkAll() || val & RemarkFoundCalls;
    }
  } opts;

  ///
  /// AST related
  /// -----------
  clang::ASTContext *astCtx = nullptr;
  void setASTContext(clang::ASTContext *c) { astCtx = c; }

  /// Tracks current module.
  ModuleOp theModule;
};
} // namespace

static bool isIteratorLikeType(mlir::Type t) {
  auto pTy = dyn_cast<PointerType>(t);
  if (!pTy || !mlir::isa<cir::IntType>(pTy.getPointee()))
    return false;
  return true;
}

static bool isIteratorInStdContainter(mlir::Type t) {
  return isStdArrayType(t);
}

bool IdiomRecognizerPass::raiseIteratorBeginEnd(CallOp call) {
  CIRBaseBuilderTy builder(getContext());

  if (call.getNumOperands() != 1 || call.getNumResults() != 1 ||
      mustStayCall(call))
    return false;

  auto callExprAttr = call.getAstAttr();
  if (!callExprAttr)
    return false;

  if (!isIteratorLikeType(call.getResult().getType()))
    return false;

  // First argument is the container "this" pointer.
  auto thisPtr = mlir::dyn_cast<cir::PointerType>(call.getOperand(0).getType());
  if (!thisPtr || !isIteratorInStdContainter(thisPtr.getPointee()))
    return false;

  builder.setInsertionPointAfter(call.getOperation());
  mlir::Operation *iterOp;
  if (callExprAttr.isIteratorBeginCall()) {
    if (opts.emitRemarkFoundCalls())
      emitRemark(call.getLoc()) << "found call to begin() iterator";
    iterOp = cir::IterBeginOp::create(builder, call.getLoc(),
                                      call.getResult().getType(),
                                      call.getCalleeAttr(), call.getOperand(0));
  } else if (callExprAttr.isIteratorEndCall()) {
    if (opts.emitRemarkFoundCalls())
      emitRemark(call.getLoc()) << "found call to end() iterator";
    iterOp = cir::IterEndOp::create(builder, call.getLoc(),
                                    call.getResult().getType(),
                                    call.getCalleeAttr(), call.getOperand(0));
  } else {
    return false;
  }

  call.replaceAllUsesWith(iterOp);
  call.erase();
  return true;
}

// Helper type to create a tuple of StdRecognizer's from a sequence of Op's.
template <bool IsCXX, typename... TargetOps>
using StdRecognizersFor = std::tuple<StdRecognizer<TargetOps, IsCXX>...>;
template <typename... Input>
using TupleCat = decltype(std::tuple_cat(std::declval<Input>()...));

void IdiomRecognizerPass::recognizeCall(CallOp call) {
  if (raiseIteratorBeginEnd(call))
    return;

  bool remark = opts.emitRemarkFoundCalls();

  using CStdRecognizers = StdRecognizersFor</*IsCXX=*/false, StrLenOp>;
  using CXXStdRecognizers = StdRecognizersFor</*IsCXX=*/true, StdFindOp>;
  using StdRecognizers = TupleCat<CStdRecognizers, CXXStdRecognizers>;

  // MSVC requires explicitly capturing these variables.
  std::apply(
      [&, call, remark, this](auto... recognizers) {
        (decltype(recognizers)::raise(call, this->getContext(), remark) || ...);
      },
      StdRecognizers());
}

void IdiomRecognizerPass::runOnOperation() {
  assert(astCtx && "Missing ASTContext, please construct with the right ctor");
  opts.parseOptions(*this);
  auto *op = getOperation();
  if (isa<::mlir::ModuleOp>(op))
    theModule = cast<::mlir::ModuleOp>(op);

  // Skip unmodeled control flow: there block order is not execution order.
  cir::UnmodeledControlFlowCache unmodeled;
  llvm::SmallVector<CallOp> callsToTransform;
  op->walk([&](CallOp callOp) {
    // Skip indirect calls.
    auto c = callOp.getCallee();
    if (!c || unmodeled.isInside(callOp))
      return;
    callsToTransform.push_back(callOp);
  });

  for (auto c : callsToTransform)
    recognizeCall(c);
}

std::unique_ptr<Pass> mlir::createIdiomRecognizerPass() {
  return std::make_unique<IdiomRecognizerPass>();
}

std::unique_ptr<Pass>
mlir::createIdiomRecognizerPass(clang::ASTContext *astCtx) {
  auto pass = std::make_unique<IdiomRecognizerPass>();
  pass->setASTContext(astCtx);
  return std::move(pass);
}

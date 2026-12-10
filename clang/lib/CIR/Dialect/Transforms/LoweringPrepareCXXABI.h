//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file provides the LoweringPrepareCXXABI class, which is the base class
// for ABI specific functionalities that are required during LLVM lowering
// prepare.
//
//===----------------------------------------------------------------------===//

#ifndef CIR_DIALECT_TRANSFORMS__LOWERINGPREPARECXXABI_H
#define CIR_DIALECT_TRANSFORMS__LOWERINGPREPARECXXABI_H

#include "mlir/IR/Value.h"
#include "clang/AST/ASTContext.h"
#include "clang/CIR/Dialect/Builder/CIRBaseBuilder.h"
#include "clang/CIR/Dialect/IR/CIRDataLayout.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Target/AArch64.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/Support/VersionTuple.h"
#include "llvm/TargetParser/Triple.h"
#include <optional>
#include <string>

namespace cir {

/// The target and language facts LoweringPrepare uses. They come from the
/// ASTContext, or, without one, from module attributes.
struct LoweringPrepareFacts {
  llvm::Triple triple;
  clang::TargetCXXABI::Kind cxxABIKind = clang::TargetCXXABI::GenericItanium;
  /// TargetInfo::getABI() is "aapcs-soft".
  bool aapcsSoft = false;
  const llvm::fltSemantics *halfFormat = nullptr;
  const llvm::fltSemantics *floatFormat = nullptr;
  const llvm::fltSemantics *doubleFormat = nullptr;
  const llvm::fltSemantics *longDoubleFormat = nullptr;
  const llvm::fltSemantics *float128Format = nullptr;
  std::optional<std::string> staticInitSection;
  unsigned signedSizeWidth = 0;
  unsigned ptrDiffWidth = 0;
  bool ptrDiffSigned = true;
  /// In bits, in the default address space.
  uint64_t pointerAlign = 0;
  unsigned intWidth = 0;
  bool intSigned = true;
  unsigned charWidth = 0;
  llvm::VersionTuple sdkVersion;
  bool cplusplus = false;
  /// LangOptions OpenMP && OpenMPIsTargetDevice.
  bool openMPTargetDevice = false;
  bool cuda = false;
  bool cudaIsDevice = false;
  bool hip = false;
  bool gpuRelocatableDeviceCode = false;
  /// The mangled initializer of a C++20 module interface or partition unit.
  std::optional<std::string> moduleInitializer;
};

class LoweringPrepareCXXABI {
public:
  static LoweringPrepareCXXABI *createItaniumABI();
  static LoweringPrepareCXXABI *createARMABI();
  static LoweringPrepareCXXABI *createAArch64ABI(AArch64ABIKind k);
  static LoweringPrepareCXXABI *createX86ABI(bool is64Bit);

  virtual ~LoweringPrepareCXXABI() {}

  virtual mlir::Value lowerDynamicCast(CIRBaseBuilderTy &builder,
                                       const LoweringPrepareFacts &facts,
                                       cir::DynamicCastOp op) = 0;

  virtual mlir::Value lowerVAArg(CIRBaseBuilderTy &builder, cir::VAArgOp op,
                                 const cir::CIRDataLayout &datalayout) = 0;
};

} // namespace cir

#endif // CIR_DIALECT_TRANSFORMS__LOWERINGPREPARECXXABI_H

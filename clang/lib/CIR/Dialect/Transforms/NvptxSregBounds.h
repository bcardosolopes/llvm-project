//===- NvptxSregBounds.h - Shared NVPTX special-register range bounds -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Single source of truth for NVPTX special-register architectural bounds and
// `nvvm.maxntid` / `nvvm.reqntid` CTA launch-bound parsing, shared by
// `--cir-sreg-range-simplify` and `--cir-known-bits-simplify`.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_LIB_CIR_DIALECT_TRANSFORMS_NVPTXSREGBOUNDS_H
#define CLANG_LIB_CIR_DIALECT_TRANSFORMS_NVPTXSREGBOUNDS_H

#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/IR/ConstantRange.h"

#include <algorithm>
#include <cstdint>
#include <optional>

namespace cir {

struct MaxNTIDBounds {
  uint64_t x = 1024;
  uint64_t y = 1024;
  uint64_t z = 64;
  uint64_t total = 1024;
  std::optional<uint64_t> reqTotal;
};

/// Parses `"nvvm.maxntid"` and `"nvvm.reqntid"` from a `ptx_kernel` function's
/// `extra_attrs` dict. Per PTX ISA and LLVM's
/// `NVPTXUtilities::getOverallMaxNTID` / `getOverallReqNTID`, both directives
/// bound only the total thread count per CTA (the product of their 1..3
/// comma-separated components), never individual axes independently. Each axis
/// is bounded by `min(arch_limit, total)`. Any malformed or non-positive entry
/// is ignored conservatively.
inline MaxNTIDBounds parseNVPTXMaxNTID(cir::FuncOp fn) {
  MaxNTIDBounds bounds;
  if (fn.getCallingConv() != cir::CallingConv::PTXKernel)
    return bounds;
  auto extra = fn.getExtraAttrs();
  if (!extra)
    return bounds;
  uint64_t bestTotal = 1024;
  std::optional<uint64_t> parsedReq;
  for (llvm::StringRef attrName : {"nvvm.maxntid", "nvvm.reqntid"}) {
    auto strAttr = mlir::dyn_cast_or_null<mlir::StringAttr>(
        extra->getElements().get(attrName));
    if (!strAttr)
      continue;
    llvm::SmallVector<llvm::StringRef, 3> parts;
    strAttr.getValue().split(parts, ',');
    if (parts.empty() || parts.size() > 3)
      continue;
    uint64_t total = 1;
    bool ok = true;
    bool saturated = false;
    for (llvm::StringRef p : parts) {
      uint64_t v = 0;
      if (p.trim().getAsInteger(10, v) || v == 0) {
        ok = false;
        break;
      }
      // Saturate at 1024 to guard against uint64_t multiplication overflow.
      if (v > 1024 || total > 1024 / v) {
        total = 1024;
        saturated = true;
      } else {
        total *= v;
      }
    }
    if (ok) {
      bestTotal = std::min<uint64_t>(bestTotal, total);
      if (attrName == "nvvm.reqntid" && !saturated)
        parsedReq = total;
    }
  }
  bounds.total = bestTotal;
  if (parsedReq && *parsedReq <= bestTotal)
    bounds.reqTotal = parsedReq;
  bounds.x = std::min<uint64_t>(1024, bestTotal);
  bounds.y = std::min<uint64_t>(1024, bestTotal);
  bounds.z = std::min<uint64_t>(64, bestTotal);
  return bounds;
}

/// Returns the proven non-empty `ConstantRange` for an NVPTX special-register
/// intrinsic returning a 32-bit integer, or `std::nullopt` if unknown.
inline std::optional<llvm::ConstantRange>
nvptxSregRange(llvm::StringRef name, unsigned width,
               const MaxNTIDBounds &maxntid) {
  if (width != 32)
    return std::nullopt;
  auto mk = [&](uint64_t lo, uint64_t hiIncl) -> llvm::ConstantRange {
    return llvm::ConstantRange(llvm::APInt(32, lo),
                               llvm::APInt(32, hiIncl + 1));
  };
  if (name == "nvvm.read.ptx.sreg.warpsize")
    return llvm::ConstantRange(llvm::APInt(32, 32));
  if (name == "nvvm.read.ptx.sreg.laneid")
    return mk(0, 31);
  if (name == "nvvm.read.ptx.sreg.tid.x")
    return mk(0, maxntid.x - 1);
  if (name == "nvvm.read.ptx.sreg.tid.y")
    return mk(0, maxntid.y - 1);
  if (name == "nvvm.read.ptx.sreg.tid.z")
    return mk(0, maxntid.z - 1);
  if (name == "nvvm.read.ptx.sreg.ntid.x")
    return mk(1, maxntid.x);
  if (name == "nvvm.read.ptx.sreg.ntid.y")
    return mk(1, maxntid.y);
  if (name == "nvvm.read.ptx.sreg.ntid.z")
    return mk(1, maxntid.z);
  if (name == "nvvm.read.ptx.sreg.ctaid.x")
    return mk(0, 0x7FFFFFFEu);
  if (name == "nvvm.read.ptx.sreg.ctaid.y" ||
      name == "nvvm.read.ptx.sreg.ctaid.z")
    return mk(0, 65534u);
  if (name == "nvvm.read.ptx.sreg.nctaid.x")
    return mk(1, 0x7FFFFFFFu);
  if (name == "nvvm.read.ptx.sreg.nctaid.y" ||
      name == "nvvm.read.ptx.sreg.nctaid.z")
    return mk(1, 65535u);
  if (name == "nvvm.read.ptx.sreg.lanemask.lt")
    return mk(0, 0x7FFFFFFFu);
  return std::nullopt;
}

} // namespace cir

#endif // CLANG_LIB_CIR_DIALECT_TRANSFORMS_NVPTXSREGBOUNDS_H

//===- MovedLoads.h - Loads a pass may move across a write ------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// CallConvLowering gives a call or a return a record by loading it again
// from the address the record was loaded from, at the use. When a pass moves
// such a load away from its use, past a write to that memory,
// CallConvLowering stores the loaded value at the use first, so the use gets
// the value the load read. It does not do this for member function pointers
// (`!cir.method`, an unnamed record after CXXABI lowering): CIRGen loads a
// member function pointer argument before it builds the other arguments,
// and loading it again at the call keeps the code it has always had. No pass
// may move a load of such a type across a write: forward-members,
// forward-copies, forward-copies-whole and forward-records
// (StructuredMem2Reg.cpp) and cir-gvn (GVN.cpp) check this predicate before
// they forward a load.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_MOVEDLOADS_H
#define CLANG_CIR_DIALECT_TRANSFORMS_MOVEDLOADS_H

#include "mlir/IR/Types.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"

namespace cir {

/// Whether CallConvLowering keeps a load of `type` right that a pass moved
/// across a write to the memory it reads: false for member function pointers
/// and the unnamed records CXXABI lowering makes them into.
inline bool isMovedLoadKeptByCallConvLowering(mlir::Type type) {
  if (mlir::isa<cir::MethodType>(type))
    return false;
  if (auto record = mlir::dyn_cast<cir::RecordType>(type))
    return bool(record.getName());
  return true;
}

} // namespace cir

#endif // CLANG_CIR_DIALECT_TRANSFORMS_MOVEDLOADS_H

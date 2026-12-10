//===- DeadSlots.h - Erase locals that nothing reads ------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// `cir-dead-slots`: erases each `cir.alloca` whose memory nothing reads, with
// the stores, copies, memsets and lifetime markers into it.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_TRANSFORMS_DEADSLOTS_H
#define CLANG_CIR_DIALECT_TRANSFORMS_DEADSLOTS_H

#include <memory>

namespace mlir {
class Pass;

std::unique_ptr<Pass> createCIRDeadSlotsPass();
/// With `keepSourceSlots`, the locals that may be source variables or that
/// parameters are stored into stay (`keep-source-slots`).
std::unique_ptr<Pass> createCIRDeadSlotsPass(bool keepSourceSlots);
} // namespace mlir

#endif // CLANG_CIR_DIALECT_TRANSFORMS_DEADSLOTS_H

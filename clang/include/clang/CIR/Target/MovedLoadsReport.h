//===- MovedLoadsReport.h - CallConvLowering's moved-load report -*- C++
//-*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_TARGET_MOVEDLOADSREPORT_H
#define CLANG_CIR_TARGET_MOVEDLOADSREPORT_H

namespace cir {

/// Whether `-cir-call-conv-report-moved-loads` is on: CallConvLowering then
/// prints each value it stores where a call or a return takes it
/// (`CIRMOVEDLOAD`), and each record parameter with uses besides its init
/// store (`CIRPARAMUSE`).
bool reportMovedLoads();

} // namespace cir

#endif // CLANG_CIR_TARGET_MOVEDLOADSREPORT_H

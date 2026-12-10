//===-- copyprof_stack.cpp ----------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// This file implements stack unwinding utilities for CopyProf, enabling
/// stack trace collection for copy profiling reports.
///
//===----------------------------------------------------------------------===//

#include "sanitizer_common/sanitizer_common.h"
#include "sanitizer_common/sanitizer_stacktrace.h"

namespace __sanitizer {

// The fast unwinder stops after the first frame without the current thread's
// stack bounds, so look them up once per thread.
static THREADLOCAL uptr copyprof_stack_top;
static THREADLOCAL uptr copyprof_stack_bottom;

void BufferedStackTrace::UnwindImpl(uptr pc, uptr bp, void *context,
                                    bool request_fast, u32 max_depth) {
  request_fast = StackTrace::WillUseFastUnwind(request_fast);
  if (request_fast && !copyprof_stack_top)
    GetThreadStackTopAndBottom(/*at_initialization=*/false, &copyprof_stack_top,
                               &copyprof_stack_bottom);
  Unwind(max_depth, pc, bp, context, copyprof_stack_top, copyprof_stack_bottom,
         request_fast);
}

} // namespace __sanitizer

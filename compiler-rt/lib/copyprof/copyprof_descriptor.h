//===-- copyprof_descriptor.h -------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// This file declares the compiler-generated copy descriptor: a versioned,
/// module-local constant that preserves the original special member's linkage
/// name, copy kind, and static size through inlining. The CopyProf SMF pass
/// emits one private descriptor per instrumented copy function (in the
/// .copyprof_desc section) and passes it to the copy-enter callback; the
/// runtime seals the pointer into the destination lifetime record and renders
/// it into the report's "desc" field.
///
/// This callback-ABI extension is additive: the upstream enter callbacks keep
/// their shape and keep working (with a null descriptor), so upstream
/// re-imports of the pass/runtime stay mechanical.
///
//===----------------------------------------------------------------------===//

#ifndef COPYPROF_DESCRIPTOR_H_
#define COPYPROF_DESCRIPTOR_H_

#include "sanitizer_common/sanitizer_internal_defs.h"

namespace __copyprof {

// Descriptor version emitted by this compiler. Bump when the struct layout
// changes; the runtime refuses to interpret unknown versions. Keep in sync
// with kCopyProfDescriptorVersion in CopyProf.cpp (the pass side).
constexpr u32 kCopyProfDescriptorVersion = 1;

// Which special member performed the copy.
enum CopyKind : u32 {
  CopyCtor = 0,
  CopyAssign = 1,
};

// Must match the constant the pass builds: {i32, i32, i64, ptr, i64}.
struct CopyProfCopyDescriptor {
  u32 version;
  u32 kind;
  u64 obj_size;
  // NUL-terminated original linkage name (Itanium/MSVC mangled). Identifier
  // characters only, so it embeds directly into JSON without escaping.
  const char *smf_name;
  u64 smf_name_len;
};

} // namespace __copyprof

#endif // COPYPROF_DESCRIPTOR_H_

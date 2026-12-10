// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=CLONE --input-file=%t.cir
// An allocator with one char: 8 bits cannot hold an address.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_ALLOCATOR_MEMBER=char __state_;' | FileCheck %s
// Allocators that can hold an address: the copy is not specialized.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_ALLOCATOR_MEMBER=void *__state_;' | FileCheck %s --check-prefix=KEEP
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_ALLOCATOR_MEMBER=unsigned long __state_;' | FileCheck %s --check-prefix=KEEP
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_ALLOCATOR_MEMBER=unsigned short __a_, __b_;' | FileCheck %s --check-prefix=KEEP
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_ALLOCATOR_MEMBER=char __state_[4];' | FileCheck %s --check-prefix=KEEP
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_ALLOCATOR_MEMBER=union { char __c_; } __state_;' | FileCheck %s --check-prefix=KEEP
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_ALLOCATOR_MEMBER=float __state_;' | FileCheck %s --check-prefix=KEEP

// libc++ 22's string copy constructor stores the allocator that
// select_on_container_copy_construction returns for the source straight
// into the new string. A value that cannot hold an address does not carry
// the source, so that store does not write the source string, and a copy of
// a short string still calls a clone in which __is_long() is false. A value
// that can hold an address (a pointer, an integer as wide as a pointer,
// integers as wide together, a union or a floating-point value) still
// counts.

#include "std-containers-libcxx22.h"

void use(const std::string &);

// CHECK-LABEL: cir.func dso_local @_Z10copy_shortv
// CHECK-NOT: {{^ *cir\.func }}
// CHECK: cir.call {{.*}}@_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC1ERKS5_.spec.{{[0-9A-F]+}}(
// CLONE: cir.func internal private @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC2ERKS5_.spec.
// CLONE-NOT: __is_long
// CLONE-NOT: __init_copy_ctor_external
// CLONE: cir.copy
// CLONE: cir.return
// KEEP-LABEL: cir.func dso_local @_Z10copy_shortv
// KEEP-NOT: {{^ *cir\.func }}
// KEEP: cir.call {{.*}}@_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC1ERKS5_(
void copy_short() {
  std::string s("abc");
  std::string t(s);
  use(t);
}

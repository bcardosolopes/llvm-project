// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -I %S/Inputs %s -o %t.cir
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize="callee=_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4dataEv param=0" \
// RUN:   -o %t.out.cir
// RUN: FileCheck %s --input-file=%t.out.cir
// RUN: FileCheck %s --check-prefix=CLONE --input-file=%t.out.cir
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize="callee=_Z9weak_dataRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE param=0" \
// RUN:   -o - | FileCheck %s --check-prefix=WEAK

// The specialization engine with the "short" kind, given the fact at each
// call: a clone of std::string::data() in which libc++'s __is_long() is
// false, made once and shared by every call with the same fact.

#include "std-containers.h"

// CHECK-LABEL: cir.func dso_local @_Z3getRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE
// CHECK: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4dataEv.spec.[[H:[0-9A-F]+]](
// CHECK-LABEL: cir.func dso_local @_Z4get2RKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE
// CHECK: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4dataEv.spec.[[H]](
const char *get(const std::string &s) { return s.data(); }
const char *get2(const std::string &s) { return s.data(); }

// The clone is internal with no comdat, and reads the inline buffer.
// CLONE-LABEL: cir.func internal private @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4dataEv.spec.
// CLONE-NOT: __is_long
// CLONE: cir.get_member {{.*}}{name = "__s"}
// CLONE: cir.return

// A weak definition may be replaced at the link: it is not cloned.
// WEAK-LABEL: cir.func dso_local @_Z8use_weakRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE
// WEAK: cir.call @_Z9weak_dataRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
// WEAK-NOT: .spec.
__attribute__((weak)) const char *weak_data(const std::string &s) {
  return s.data();
}
const char *use_weak(const std::string &s) { return weak_data(s); }

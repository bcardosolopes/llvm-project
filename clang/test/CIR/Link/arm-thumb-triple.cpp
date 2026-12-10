// An ARM unit and a Thumb unit of one library link, as the IR mover links
// them: the merged module keeps the earlier input's triple, each function
// keeps its instruction set through its `-thumb-mode` or `+thumb-mode`
// target feature, and each input's module asm is assembled in its own
// instruction set.
//
// REQUIRES: arm-registered-target
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple armv7-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 %t/arm.cpp -o %t/arm.cir
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 %t/thumb.cpp -o %t/thumb.cir
// RUN: %clang_cc1 -triple aarch64-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 %t/thumb.cpp -o %t/a64.cir
// RUN: %clang_cc1 -triple armv7-none-linux-android24 -fclangir -emit-cir \
// RUN:   -O1 %t/arm.cpp -o %t/arm24.cir
//
// RUN: cir-link %t/thumb.cir %t/arm.cir -o - | FileCheck %s --check-prefix=TA
// RUN: cir-link %t/thumb.cir %t/arm.cir --emit-llvm --emit-llvm-text \
// RUN:   -o %t/ta.ll
// RUN: FileCheck %s --check-prefix=TA-LL --input-file=%t/ta.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -S -x ir %t/ta.ll \
// RUN:   -o - | FileCheck %s --check-prefix=TA-S
//
// RUN: cir-link %t/arm.cir %t/thumb.cir -o - | FileCheck %s --check-prefix=AT
// RUN: cir-link %t/arm.cir %t/thumb.cir --emit-llvm --emit-llvm-text \
// RUN:   -o %t/at.ll
// RUN: FileCheck %s --check-prefix=AT-LL --input-file=%t/at.ll
// RUN: %clang_cc1 -triple armv7-none-linux-android26 -S -x ir %t/at.ll \
// RUN:   -o - | FileCheck %s --check-prefix=AT-S
//
// A third input, in the module's instruction set again: its asm follows the
// directives that switch back.
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 %t/thumb3.cpp -o %t/thumb3.cir
// RUN: cir-link %t/thumb.cir %t/arm.cir %t/thumb3.cir -o - \
// RUN:   | FileCheck %s --check-prefix=TAT
// TAT: cir.module_asm = [".globl top_thumb\0Atop_thumb: bx lr",
// TAT-SAME: ".text\0A.balign 4\0A.arm", ".globl top_arm\0Atop_arm: bx lr",
// TAT-SAME: ".text\0A.balign 2\0A.thumb", ".globl top_thumb3\0Atop_thumb3: bx lr"]
//
// The inliners keep each instruction set's code in its own functions, as
// LLVM's ARM inliner does: the ARM copy of a header inline function, whose
// asm is ARM's, is not inlined into a Thumb caller, with the slot (a)
// inliner or with cir-link's. The ARM caller still inlines it.
// RUN: %clang_cc1 -triple armv7-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 -I %t %t/mode_arm.cpp -o %t/mode_arm.cir
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 -I %t %t/mode_thumb.cpp -o %t/mode_thumb.cir
// RUN: cir-link %t/mode_arm.cir %t/mode_thumb.cir -o %t/mode.cir
// RUN: cir-opt %t/mode.cir -o %t/mode.opt.cir \
// RUN:   --pass-pipeline='builtin.module(cir-structured-inline{policy=slot-a})'
// RUN: FileCheck %s --check-prefix=INL --input-file=%t/mode.opt.cir
// RUN: cir-link %t/mode.opt.cir --emit-llvm -o %t/mode.bc
// RUN: %clang_cc1 -triple armv7-none-linux-android26 -O2 -emit-obj -x ir \
// RUN:   %t/mode.bc -o /dev/null
// RUN: cir-link %t/mode_arm.cir %t/mode_thumb.cir --inline --emit-llvm \
// RUN:   --emit-llvm-text -o %t/mode-inline.ll
// RUN: FileCheck %s --check-prefix=INL-LL --input-file=%t/mode-inline.ll
// RUN: %clang_cc1 -triple armv7-none-linux-android26 -O2 -emit-obj -x ir \
// RUN:   %t/mode-inline.ll -o /dev/null
// INL-LABEL: cir.func {{.*}}@_Z8from_armi(
// INL-NOT: cir.call @_Z8mode_tagi
// INL: movne
// INL-LABEL: cir.func {{.*}}@_Z10from_thumbi(
// INL: cir.call @_Z8mode_tagi
// INL-LL-LABEL: define {{.*}} @_Z8from_armi(
// INL-LL: call i32 asm "cmp $1, #0\0A\09movne
// INL-LL-LABEL: define {{.*}} @_Z10from_thumbi(
// INL-LL: call noundef i32 @_Z8mode_tagi(
//
// Other triples, and an ARM triple of another API level, still must match.
// RUN: not cir-link %t/thumb.cir %t/a64.cir -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=A64
// A64: module attribute 'cir.triple' is "aarch64-none-linux-android26" here but "thumbv7-none-linux-android26" in earlier inputs
// RUN: not cir-link %t/thumb.cir %t/arm24.cir -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=API
// API: module attribute 'cir.triple' is "armv7-none-linux-android24" here but "thumbv7-none-linux-android26" in earlier inputs

// TA: cir.module_asm = [".globl top_thumb\0Atop_thumb: bx lr",
// TA-SAME: ".text\0A.balign 4\0A.arm", ".globl top_arm\0Atop_arm: bx lr",
// TA-SAME: ".text\0A.balign 2\0A.thumb"]
// TA-SAME: cir.triple = "thumbv7-none-linux-android26"

// TA-LL: target triple = "thumbv7-none-linux-android26"
// TA-LL: define {{.*}} @_Z1fi({{.*}}) #[[T:[0-9]+]]
// TA-LL: define {{.*}} @_Z3addii({{.*}}) #[[A:[0-9]+]]
// TA-LL: define internal void @_GLOBAL__sub_I_arm.cpp() #[[AI:[0-9]+]]
// TA-LL-DAG: attributes #[[T]] = { {{.*}}"target-features"="{{[^"]*}}+thumb-mode
// TA-LL-DAG: attributes #[[A]] = { {{.*}}"target-features"="{{[^"]*}}-thumb-mode
// TA-LL-DAG: attributes #[[AI]] = { {{.*}}"target-features"="{{[^"]*}}-thumb-mode

// TA-S: .code 16
// TA-S: top_thumb:
// TA-S: .code 32
// TA-S: top_arm:
// TA-S: .code 16
// TA-S: _Z1fi:
// TA-S: .code 32
// TA-S: _Z3addii:
// TA-S: add r0, r0, r1

// AT: cir.module_asm = [".globl top_arm\0Atop_arm: bx lr",
// AT-SAME: ".text\0A.balign 2\0A.thumb", ".globl top_thumb\0Atop_thumb: bx lr",
// AT-SAME: ".text\0A.balign 4\0A.arm"]
// AT-SAME: cir.triple = "armv7-none-linux-android26"

// AT-LL: target triple = "armv7-none-linux-android26"
// AT-LL: define {{.*}} @_Z3addii({{.*}}) #[[A:[0-9]+]]
// AT-LL: define {{.*}} @_Z1fi({{.*}}) #[[T:[0-9]+]]
// AT-LL-DAG: attributes #[[T]] = { {{.*}}"target-features"="{{[^"]*}}+thumb-mode
// AT-LL-DAG: attributes #[[A]] = { {{.*}}"target-features"="{{[^"]*}}-thumb-mode

// AT-S: .code 32
// AT-S: _Z3addii:
// AT-S: .code 16
// AT-S: _Z1fi:

//--- arm.cpp
int g();
struct S { S() { x = g(); } int x; };
S s;
int add(int a, int b) {
  int r;
  asm("add %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
  return r;
}
asm(".globl top_arm\ntop_arm: bx lr");

//--- thumb.cpp
int f(int a) { return a + 1; }
asm(".globl top_thumb\ntop_thumb: bx lr");

//--- thumb3.cpp
int h(int a) { return a + 3; }
asm(".globl top_thumb3\ntop_thumb3: bx lr");

//--- mode.h
inline int mode_tag(int a) {
  int r;
#ifdef __thumb__
  asm("cbz %1, 1f\n\tmov %0, #1\n\tb 2f\n1:\tmov %0, #0\n2:"
      : "=r"(r) : "r"(a));
#else
  asm("cmp %1, #0\n\tmovne %0, #1\n\tmoveq %0, #0" : "=r"(r) : "r"(a));
#endif
  return r;
}

//--- mode_arm.cpp
#include "mode.h"
int from_arm(int a) { return mode_tag(a) + 2; }

//--- mode_thumb.cpp
#include "mode.h"
int from_thumb(int a) { return mode_tag(a) + 3; }

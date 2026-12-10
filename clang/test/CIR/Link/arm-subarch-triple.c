// ARM-family units of other subarchitectures link, as the IR mover links them
// (with its "different target triples" warning): XNNPACK's fp16 kernels build
// for armv8.2a in the armv7 Thumb libraries. The merged module keeps the
// earlier input's triple, each function keeps its architecture and
// instruction set through its target features, and each input's module asm
// is assembled in its own instruction set.
//
// REQUIRES: arm-registered-target
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple armv8.2a-none-linux-android26 -target-feature +neon \
// RUN:   -target-feature +fullfp16 -fclangir -emit-cir -O1 %t/fp16.c \
// RUN:   -o %t/fp16.cir
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 %t/thumb.c -o %t/thumb.cir
// RUN: %clang_cc1 -triple armv7-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 %t/thumb.c -o %t/arm.cir
// RUN: %clang_cc1 -triple armebv7-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 %t/thumb.c -o %t/armeb.cir
// RUN: %clang_cc1 -triple armv8.2a-none-linux-android24 -target-feature +neon \
// RUN:   -target-feature +fullfp16 -fclangir -emit-cir -O1 %t/fp16.c \
// RUN:   -o %t/fp16-24.cir
//
// An armv8.2a ARM unit after a thumbv7 one: the module is thumbv7, the
// kernel stays ARM code of armv8.2-a with its fp16 division, and its asm
// switches to ARM and back.
// RUN: cir-link %t/thumb.cir %t/fp16.cir -o - | FileCheck %s --check-prefix=TF
// RUN: cir-link %t/thumb.cir %t/fp16.cir --emit-llvm --emit-llvm-text \
// RUN:   -o %t/tf.ll
// RUN: FileCheck %s --check-prefix=TF-LL --input-file=%t/tf.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -O2 -S -x ir %t/tf.ll \
// RUN:   -o - 2>/dev/null | FileCheck %s --check-prefix=TF-S
// TF: cir.module_asm = [".text\0A.balign 4\0A.arm", ".globl top_fp16\0Atop_fp16: bx lr", ".text\0A.balign 2\0A.thumb"]
// TF-SAME: cir.triple = "thumbv7-none-linux-android26"
// TF-LL: target triple = "thumbv7-none-linux-android26"
// TF-LL-DAG: define {{.*}}@run({{.*}} #[[T:[0-9]+]]
// TF-LL-DAG: define {{.*}}@f16_vdiv({{.*}} #[[F:[0-9]+]]
// TF-LL-DAG: attributes #[[T]] = {{.*}}"target-features"="+armv7-a,{{.*}}+thumb-mode
// TF-LL-DAG: attributes #[[F]] = {{.*}}"target-features"="+armv8.2-a,{{.*}}+fullfp16,{{.*}}-thumb-mode
// TF-LL-DAG: define {{.*}}<2 x i32> @rev(<2 x i32>
// TF-LL-DAG: call <2 x i32> @rev(<2 x i32>
// TF-S: .thumb_func
// TF-S-NEXT: run:
// TF-S: .code 32
// TF-S-NEXT: f16_vdiv:
// TF-S: vdiv.f16
//
// The other order keeps the armv8.2a triple; the Thumb function stays
// Thumb code of armv7-a.
// RUN: cir-link %t/fp16.cir %t/thumb.cir --emit-llvm --emit-llvm-text \
// RUN:   -o %t/ft.ll
// RUN: FileCheck %s --check-prefix=FT-LL --input-file=%t/ft.ll
// FT-LL: target triple = "armv8.2a-none-linux-android26"
// FT-LL-DAG: define {{.*}}<2 x i32> @rev(<2 x i32>
// FT-LL-DAG: call <2 x i32> @rev(<2 x i32>
// FT-LL-DAG: attributes {{.*}}"target-features"="+armv7-a,{{.*}}+thumb-mode
//
// Half-precision vectors pass as `<4 x half>` only where every function has
// `+fullfp16`, as in the fp16 unit alone; in a module with armv7 functions
// they pass as integer vectors in every order, so each call lowers as its
// callee's definition does.
// RUN: cir-link %t/fp16.cir --emit-llvm --emit-llvm-text -o %t/f.ll
// RUN: FileCheck %s --check-prefix=F-LL --input-file=%t/f.ll
// F-LL: define {{.*}}<4 x half> @rev(<4 x half>
//
// Two ARM units of other subarchitectures: same instruction set, so the asm
// needs no switch.
// RUN: cir-link %t/arm.cir %t/fp16.cir -o - | FileCheck %s --check-prefix=AF
// AF: cir.module_asm = [".globl top_fp16\0Atop_fp16: bx lr"]
// AF-SAME: cir.triple = "armv7-none-linux-android26"
//
// Another byte order, or another API level, still must match.
// RUN: not cir-link %t/fp16.cir %t/armeb.cir -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=BE
// BE: module attribute 'cir.triple' is "armebv7-none-linux-android26" here but "armv8.2a-none-linux-android26" in earlier inputs
// RUN: not cir-link %t/thumb.cir %t/fp16-24.cir -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=API
// API: module attribute 'cir.triple' is "armv8.2a-none-linux-android24" here but "thumbv7-none-linux-android26" in earlier inputs

//--- fp16.c
void f16_vdiv(int n, const __fp16 *a, const __fp16 *b, __fp16 *y) {
  for (int i = 0; i < n; i++)
    y[i] = (__fp16)(a[i] / b[i]);
}
__asm__(".globl top_fp16\ntop_fp16: bx lr");

typedef __fp16 h4 __attribute__((vector_size(8)));
h4 rev(h4 a) {
  h4 r = {a[3], a[2], a[1], a[0]};
  return r;
}

//--- thumb.c
void f16_vdiv(int, const __fp16 *, const __fp16 *, __fp16 *);
int run(__fp16 *a, __fp16 *b, __fp16 *y) {
  f16_vdiv(4, a, b, y);
  return 1;
}

typedef __fp16 h4 __attribute__((vector_size(8)));
h4 rev(h4 a);
h4 twice(h4 a) { return rev(rev(a)); }

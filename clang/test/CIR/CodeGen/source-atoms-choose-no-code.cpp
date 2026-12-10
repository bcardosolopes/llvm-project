// No lowering step chooses the shape of the code from key-instruction atoms:
// a -g compile gets the code it gets without -g, with debug information
// recorded at CIRGen or without it (-clangir-debug-info-from-allocas, line
// tables alone). The parts of a complex value are loaded and stored apart,
// and the exit of a scope that takes the branch after the scope takes that
// branch itself, in every build. The atoms stay in the debug information.
//
// Line tables alone give the same atoms as full debug information, and keep
// CIR mem2reg in the direct route's lowering, so only the atoms could change
// the code here.
//
// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes %s -o %t.plain.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes -debug-info-kind=line-tables-only \
// RUN:     -gkey-instructions %s -o %t.atoms.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes -debug-info-kind=constructor \
// RUN:     -dwarf-version=5 -gkey-instructions \
// RUN:     -mllvm -clangir-debug-info-from-allocas %s -o %t.allocas.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes -debug-info-kind=constructor \
// RUN:     -dwarf-version=5 -gkey-instructions -fclangir-debug-info-at-cirgen \
// RUN:     %s -o %t.recorded.ll
//
// The code, without debug records, debug attachments and metadata numbers.
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.plain.ll > %t.plain.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.atoms.ll > %t.atoms.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.allocas.ll > %t.allocas.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.recorded.ll > %t.recorded.code
// RUN: diff %t.plain.code %t.atoms.code
// RUN: diff %t.plain.code %t.allocas.code
// RUN: diff %t.plain.code %t.recorded.code
//
// RUN: FileCheck %s --input-file=%t.plain.ll
// RUN: FileCheck %s --check-prefixes=CHECK,ATOMS --input-file=%t.atoms.ll

// CHECK-LABEL: define {{.*}} @make(
// CHECK:         store float 1.000000e+00, ptr %{{.*}}, align 8
// ATOMS-SAME:    !dbg [[STORE:![0-9]+]]
// CHECK:         store float 2.000000e+00, ptr %{{.*}}, align 4
extern "C" _Complex float *make() {
  _Complex float *a = new _Complex float{1.0f, 2.0f};
  return a;
}

// CHECK-LABEL: define {{.*}} @real_of(
// CHECK:         load float, ptr %{{.*}}, align 4
// CHECK:         load float, ptr %{{.*}}, align 4
extern "C" float real_of(_Complex float *p) {
  _Complex float v = *p;
  return __real__ v;
}

// The body's scope ends in the branch to the step. With or without the
// atom of that branch, the scope's exit takes the branch itself.
// CHECK-LABEL: define {{.*}} @_Z4stepji(
// CHECK:         call void @llvm.lifetime.end.p0(ptr
// CHECK-NEXT:    br label %[[STEP:[0-9]+]]
// CHECK-EMPTY:
// CHECK-NEXT:  {{^}}[[STEP]]:
// CHECK-NEXT:    load i32, ptr
// CHECK-NEXT:    sub nsw i32
unsigned A[96];
unsigned step(unsigned s, int m) {
  for (int i = m - 1; i >= 0; --i) {
    unsigned k = i * 3;
    s ^= A[k % 96];
  }
  return s;
}

// ATOMS: [[STORE]] = !DILocation({{.*}}atomGroup: {{[0-9]+}}, atomRank: 1)

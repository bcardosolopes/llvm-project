// With debug information written at CIRGen, a function with the nodebug
// attribute gets no subprogram, as in classic CodeGen. Its code carries no
// key-instruction atoms either, and it gets the code it gets without -g.
// Every -g compile that lowers its own module writes it there, with or
// without fat objects. A -g compile with -clangir-debug-info-from-allocas
// records no debug information at CIRGen and keeps its atoms, on the same
// code: the parts of a complex value are loaded and stored apart in every
// build, as in classic CodeGen.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir -emit-llvm \
// RUN:     -disable-llvm-passes %s -o %t.plain.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir -emit-llvm \
// RUN:     -disable-llvm-passes -debug-info-kind=constructor -dwarf-version=5 \
// RUN:     -gkey-instructions -fclangir-debug-info-at-cirgen %s -o %t.g.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir \
// RUN:     -mllvm -clangir-debug-info-from-allocas -emit-llvm -disable-llvm-passes \
// RUN:     -debug-info-kind=constructor -dwarf-version=5 -gkey-instructions %s \
// RUN:     -o %t.k.ll
//
// The code, without debug records, debug attachments and metadata numbers.
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.plain.ll > %t.plain.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.g.ll > %t.g.code
// RUN: diff %t.plain.code %t.g.code
//
// RUN: FileCheck %s --check-prefix=RECORDED --input-file=%t.g.ll
// RUN: FileCheck %s --check-prefix=ATOMS --input-file=%t.k.ll

// RECORDED-LABEL: define {{.*}} @make(
// RECORDED: store float 1.000000e+00, ptr %{{.*}}, align 8
// RECORDED: store float 2.000000e+00, ptr %{{.*}}, align 4
// RECORDED-LABEL: define {{.*}} @real_of(
// RECORDED: load float, ptr %{{.*}}, align 4
// RECORDED: load float, ptr %{{.*}}, align 4
// RECORDED-LABEL: define {{.*}} @described(
// RECORDED: store float 5.000000e+00, ptr %{{.*}}, align 8, !dbg [[STORE:![0-9]+]]
// RECORDED: store float 6.000000e+00, ptr %{{.*}}, align 4, !dbg [[STORE]]
// RECORDED: [[STORE]] = !DILocation({{.*}}atomGroup: {{[0-9]+}}, atomRank: 1)

// ATOMS-LABEL: define {{.*}} @make(
// ATOMS: store float 1.000000e+00, ptr %{{.*}}, align 8
// ATOMS: store float 2.000000e+00, ptr %{{.*}}, align 4
// ATOMS-LABEL: define {{.*}} @real_of(
// ATOMS: load float, ptr %{{.*}}, align 4
// ATOMS: load float, ptr %{{.*}}, align 4

__attribute__((nodebug)) extern "C" _Complex float *make() {
  _Complex float *a = new _Complex float{1.0f, 2.0f};
  return a;
}

__attribute__((nodebug)) extern "C" float real_of(_Complex float *p) {
  _Complex float v = *p;
  return __real__ v;
}

__attribute__((nodebug)) extern "C" int
last_used(const unsigned char *order, const unsigned short *len) {
  int i;
  for (i = 18; i >= 3; i--) {
    if (len[order[i]] != 0)
      break;
  }
  return i;
}

// A function with debug information beside them keeps its atoms.
extern "C" _Complex float *described() {
  _Complex float *b = new _Complex float{5.0f, 6.0f};
  return b;
}

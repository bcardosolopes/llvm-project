// A function with debug information recorded at CIRGen gets the code it gets
// without -g. Its source atoms (key instructions) describe the code and
// decide nothing: the lowering loads and stores the parts of a complex value
// apart in every build, as classic CodeGen does. Every -g compile that lowers
// its own module records it, with or without fat objects. A -g compile with
// -clangir-debug-info-from-allocas records no debug information at CIRGen,
// and its atoms land on the same code.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir -emit-llvm \
// RUN:     -disable-llvm-passes %s -o %t.plain.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir -emit-llvm \
// RUN:     -disable-llvm-passes -debug-info-kind=constructor -dwarf-version=5 \
// RUN:     -gkey-instructions -fclangir-debug-info-at-cirgen %s -o %t.g.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir -emit-llvm \
// RUN:     -disable-llvm-passes -debug-info-kind=constructor -dwarf-version=5 \
// RUN:     -gkey-instructions %s -o %t.d.ll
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
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.d.ll > %t.d.code
// RUN: diff %t.plain.code %t.g.code
// RUN: diff %t.plain.code %t.d.code
//
// RUN: FileCheck %s --check-prefix=RECORDED --input-file=%t.g.ll
// RUN: FileCheck %s --check-prefix=ATOMS --input-file=%t.k.ll

// RECORDED-LABEL: define {{.*}} @make(
// RECORDED: store float 1.000000e+00, ptr %{{.*}}, align 8, !dbg [[STORE:![0-9]+]]
// RECORDED: store float 2.000000e+00, ptr %{{.*}}, align 4, !dbg [[STORE]]
// RECORDED-LABEL: define {{.*}} @real_of(
// RECORDED: load float, ptr %{{.*}}, align 4
// RECORDED: load float, ptr %{{.*}}, align 4
// RECORDED: [[STORE]] = !DILocation({{.*}}atomGroup: {{[0-9]+}}, atomRank: 1)

// ATOMS-LABEL: define {{.*}} @make(
// ATOMS: store float 1.000000e+00, ptr %{{.*}}, align 8
// ATOMS: store float 2.000000e+00, ptr %{{.*}}, align 4
// ATOMS-LABEL: define {{.*}} @real_of(
// ATOMS: load float, ptr %{{.*}}, align 4
// ATOMS: load float, ptr %{{.*}}, align 4

extern "C" _Complex float *make() {
  _Complex float *a = new _Complex float{1.0f, 2.0f};
  return a;
}

extern "C" float real_of(_Complex float *p) {
  _Complex float v = *p;
  return __real__ v;
}

extern "C" int last_used(const unsigned char *order,
                         const unsigned short *len) {
  int i;
  for (i = 18; i >= 3; i--) {
    if (len[order[i]] != 0)
      break;
  }
  return i;
}

// The body of a C for loop is a scope that ends in the branch to the step.
// CIRFlattenCFG copies that branch into the scope's exit whether or not it
// has a key-instruction atom, so -g0, line tables with atoms and debug
// information recorded at CIRGen give the same blocks. Reduced from
// mozjpeg's rdppm.c.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes %s -o %t.plain.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes -debug-info-kind=line-tables-only \
// RUN:     -gkey-instructions %s -o %t.lines.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes -debug-info-kind=constructor \
// RUN:     -dwarf-version=5 -gkey-instructions %s -o %t.full.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes -debug-info-kind=constructor \
// RUN:     -dwarf-version=5 -gkey-instructions -fclangir-debug-info-at-cirgen \
// RUN:     %s -o %t.recorded.ll
//
// The code, without debug records, debug attachments and metadata.
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.plain.ll > %t.plain.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.lines.ll > %t.lines.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.full.ll > %t.full.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.recorded.ll > %t.recorded.code
// RUN: diff %t.plain.code %t.lines.code
// RUN: diff %t.plain.code %t.full.code
// RUN: diff %t.plain.code %t.recorded.code
//
// RUN: FileCheck %s --input-file=%t.plain.ll

// The body ends with its store and takes the branch to the step; no block
// holds the branch alone.
// CHECK-LABEL: define {{.*}} @get(
// CHECK:         store i8 %{{[0-9]+}}, ptr %{{[0-9]+}}
// CHECK-NEXT:    br label %[[STEP:[0-9]+]]
// CHECK-EMPTY:
// CHECK-NEXT:  {{^}}[[STEP]]:
// CHECK-NEXT:    load i32, ptr
// CHECK-NEXT:    sub i32 %{{[0-9]+}}, 1
unsigned get(unsigned n, unsigned char **pp, const unsigned char *rescale,
             unsigned (*read)(void)) {
  unsigned char *p = *pp;
  for (unsigned col = n; col > 0; col--) {
    *p++ = rescale[read()];
  }
  *pp = p;
  return 1;
}

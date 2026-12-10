// cir-link moves each input's key-instructions flag onto the functions it
// defines. A C unit built without key instructions, linked first, must not
// turn them off for a C++ unit built with them, whose locations carry atom
// groups: LLVM's verifier rejects an atom group in a subprogram without key
// instructions. Inlined across the units, the callee's subprogram keeps them.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -g -gno-key-instructions \
// RUN:     -c %t/plain.c -o %t/plain.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -g -gkey-instructions \
// RUN:     -c %t/keyed.cpp -o %t/keyed.o
// RUN: cir-link %t/plain.o %t/keyed.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/out.ll
// RUN: opt -passes=verify -disable-output %t/out.ll
// RUN: FileCheck --input-file=%t/out.ll %s
// RUN: cir-link %t/plain.o %t/keyed.o --inline --emit-llvm --emit-llvm-text \
// RUN:     -o %t/inline.ll
// RUN: opt -passes=verify -disable-output %t/inline.ll
// RUN: FileCheck --input-file=%t/inline.ll %s --check-prefix=INLINE
//
// CHECK-DAG: !DISubprogram(name: "plain_use",{{.*}}unit: !{{[0-9]+}}){{$}}
// CHECK-DAG: !DISubprogram(name: "keyed_add",{{.*}}keyInstructions: true)
// CHECK-DAG: !DILocation({{.*}}atomGroup:
//
// INLINE-LABEL: define {{.*}}i32 @plain_use(
// INLINE-NOT:     call {{.*}}@keyed_add(
// INLINE:         ret i32
// INLINE-DAG: !DISubprogram(name: "plain_use",{{.*}}unit: !{{[0-9]+}}){{$}}
// INLINE-DAG: !DISubprogram(name: "keyed_add",{{.*}}keyInstructions: true)
// INLINE-DAG: !DILocation({{.*}}inlinedAt: !{{[0-9]+}}, atomGroup:

//--- plain.c
int keyed_add(int, int);
int plain_use(int y) { return keyed_add(y, 3) + 1; }

//--- keyed.cpp
extern "C" int keyed_add(int a, int b) {
  int c = a + b;
  return c * 2;
}

// A relink of a cir-link output keeps apart the inline frames of two units
// whose compiles erased their inlined `sq`. The first link names those frames
// `sq.cirlink.0.0` and `sq.cirlink.0.1`, a name no symbol has, so lowering
// gives each frame a subprogram of its own. Before, the relink gave both
// frames one name, and lowering one subprogram: d.c's inlined code was
// reported in b.c.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -O2 -g \
// RUN:     -mllvm -clangir-structured-inline \
// RUN:     -mllvm -clangir-structured-inline-policy=slot-a \
// RUN:     -fclangir -fclangir-fat-objects -c %t/a.c -o %t/a.o
// RUN: %clang --target=aarch64-unknown-linux-android -O2 -g \
// RUN:     -mllvm -clangir-structured-inline \
// RUN:     -mllvm -clangir-structured-inline-policy=slot-a \
// RUN:     -fclangir -fclangir-fat-objects -c %t/b.c -o %t/b.o
// RUN: %clang --target=aarch64-unknown-linux-android -O2 -g \
// RUN:     -mllvm -clangir-structured-inline \
// RUN:     -mllvm -clangir-structured-inline-policy=slot-a \
// RUN:     -fclangir -fclangir-fat-objects -c %t/d.c -o %t/d.o
//
// Erase b.c's and d.c's `sq`, as symbol DCE after the compile's inliner does.
// RUN: llvm-objcopy --dump-section=.cir=%t/b.cirbc %t/b.o /dev/null
// RUN: llvm-objcopy --dump-section=.cir=%t/d.cirbc %t/d.o /dev/null
// RUN: cir-opt %t/b.cirbc --cir-symbol-dce --emit-bytecode -o %t/b-gone.cirbc
// RUN: cir-opt %t/d.cirbc --cir-symbol-dce --emit-bytecode -o %t/d-gone.cirbc
// RUN: cir-opt %t/b-gone.cirbc | FileCheck %s --check-prefix=GONE
// GONE-NOT: cir.func {{.*}}@sq(
//
// RUN: cir-link %t/b-gone.cirbc %t/d-gone.cirbc -o %t/bd.cirbc
// RUN: cir-link %t/bd.cirbc %t/a.o --emit-llvm --emit-llvm-text -o %t/rel.ll
// RUN: FileCheck --input-file=%t/rel.ll %s

// CHECK-LABEL: define {{.*}}i32 @Java_b(
// CHECK-NEXT:  {{.*}}, !dbg ![[LB:[0-9]+]]
// CHECK-LABEL: define {{.*}}i32 @Java_d(
// CHECK-NEXT:  {{.*}}, !dbg ![[LD:[0-9]+]]
// CHECK-LABEL: define {{.*}}i32 @Java_a(
// CHECK-NEXT:  {{.*}}, !dbg ![[LA:[0-9]+]]

// CHECK-DAG: ![[LB]] = !DILocation({{.*}}scope: ![[SB:[0-9]+]], inlinedAt:
// CHECK-DAG: ![[SB]] = distinct !DISubprogram({{.*}}file: ![[FB:[0-9]+]],
// CHECK-DAG: ![[FB]] = !DIFile(filename: "{{.*}}b.c"
// CHECK-DAG: ![[LD]] = !DILocation({{.*}}scope: ![[SD:[0-9]+]], inlinedAt:
// CHECK-DAG: ![[SD]] = distinct !DISubprogram({{.*}}file: ![[FD:[0-9]+]],
// CHECK-DAG: ![[FD]] = !DIFile(filename: "{{.*}}d.c"
// CHECK-DAG: ![[LA]] = !DILocation({{.*}}scope: ![[SA:[0-9]+]], inlinedAt:
// CHECK-DAG: ![[SA]] = distinct !DISubprogram({{.*}}file: ![[FA:[0-9]+]],
// CHECK-DAG: ![[FA]] = !DIFile(filename: "{{.*}}a.c"

//--- a.c
static int sq(int x) { return x * x + 1; }
int (*keep_a)(int) = sq;
int Java_a(int x) { return sq(x); }

//--- b.c
static int sq(int x) { return x * x * x; }
int Java_b(int x) { return sq(x); }

//--- d.c
static int sq(int x) { return x - 100; }
int Java_d(int x) { return sq(x) * 5; }

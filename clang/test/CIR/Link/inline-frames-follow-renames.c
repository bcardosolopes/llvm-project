// The inline frames of a unit follow cir-link's renames of that unit's local
// functions, so the code inlined from each `sq` keeps the file and line of
// its own unit's `sq` in debug info. Here a.c and b.c each inline a static
// `sq`, and c.c inlines an external `sq`. Before, every frame kept the name
// `sq`, so after the link all three bound to c.c's `sq`: a.c's static had
// stepped aside for it, and b.c's had been renamed on its way in.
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
// RUN:     -fclangir -fclangir-fat-objects -c %t/c.c -o %t/c.o
// RUN: cir-link %t/a.o %t/b.o %t/c.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/abc.ll
// RUN: FileCheck --input-file=%t/abc.ll %s

// CHECK-LABEL: define {{.*}}i32 @Java_a(
// CHECK-NEXT:  {{.*}}, !dbg ![[LA:[0-9]+]]
// CHECK-LABEL: define {{.*}}i32 @Java_b(
// CHECK-NEXT:  {{.*}}, !dbg ![[LB:[0-9]+]]
// CHECK-LABEL: define {{.*}}i32 @Java_c(
// CHECK-NEXT:  {{.*}}, !dbg ![[LC:[0-9]+]]

// CHECK-DAG: ![[LA]] = !DILocation({{.*}}scope: ![[SA:[0-9]+]], inlinedAt:
// CHECK-DAG: ![[SA]] = distinct !DISubprogram({{.*}}file: ![[FA:[0-9]+]],
// CHECK-DAG: ![[FA]] = !DIFile(filename: "{{.*}}a.c"
// CHECK-DAG: ![[LB]] = !DILocation({{.*}}scope: ![[SB:[0-9]+]], inlinedAt:
// CHECK-DAG: ![[SB]] = distinct !DISubprogram({{.*}}file: ![[FB:[0-9]+]],
// CHECK-DAG: ![[FB]] = !DIFile(filename: "{{.*}}b.c"
// CHECK-DAG: ![[LC]] = !DILocation({{.*}}scope: ![[SC:[0-9]+]], inlinedAt:
// CHECK-DAG: ![[SC]] = distinct !DISubprogram({{.*}}file: ![[FC:[0-9]+]],
// CHECK-DAG: ![[FC]] = !DIFile(filename: "{{.*}}c.c"

//--- a.c
static int sq(int x) { return x * x + 1; }
int (*keep_a)(int) = sq;
int Java_a(int x) { return sq(x); }

//--- b.c
static int sq(int x) { return x * x * x; }
int Java_b(int x) { return sq(x); }

//--- c.c
int sq(int x) { return x - 7; }
int Java_c(int x) { return sq(x) + 2; }

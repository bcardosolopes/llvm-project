// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -fclangir -fclangir-mem2reg \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -debug-info-kind=limited -emit-llvm %s -o - \
// RUN:   | FileCheck %s

// What CIRGen emits for a statement at the current location, rather than at
// an expression's, is at the statement's start, as in classic CodeGen: the
// destructor of a temporary of a `return`, the destructor a `delete` calls,
// and that of a temporary whose destructor does not return.

struct P { P(); P(const P &); ~P(); };
int take(P);
struct Obj { ~Obj(); };
struct Fatal { [[noreturn]] ~Fatal(); Fatal &operator<<(int); };

int ret(const P &p) {
  int x = 1;
  return take(p) + x;
}
// CHECK-LABEL: define {{.*}}i32 @_Z3retRK1P(
// CHECK: call void @_ZN1PD1Ev({{.*}}, !dbg ![[RET:[0-9]+]]

void del(Obj *o) {
  if (o)
    delete o;
}
// CHECK-LABEL: define {{.*}}void @_Z3delP3Obj(
// CHECK: call void @_ZN3ObjD1Ev({{.*}}, !dbg ![[DEL:[0-9]+]]
// CHECK: call void @_ZdlPvm({{.*}}, !dbg ![[DEL]]

int fatal(int c) {
  int y = c;
  Fatal() << y;
  return 0;
}
// CHECK-LABEL: define {{.*}}i32 @_Z5fatali(
// CHECK: call void @_ZN5FatalD1Ev({{.*}}, !dbg ![[FATAL:[0-9]+]]

// CHECK-DAG: ![[RET]] = !DILocation(line: 20, column: 3,
// CHECK-DAG: ![[DEL]] = !DILocation(line: 27, column: 5,
// CHECK-DAG: ![[FATAL]] = !DILocation(line: 35, column: 3,

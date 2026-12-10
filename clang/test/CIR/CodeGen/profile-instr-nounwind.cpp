// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fcxx-exceptions -fexceptions -fprofile-instrument=clang -fclangir -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fcxx-exceptions -fexceptions -fprofile-instrument=clang -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fcxx-exceptions -fexceptions -fprofile-instrument=clang -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=CIR

// A counter of -fprofile-instr-generate becomes llvm.instrprof.increment,
// which cannot throw, so it does not keep its function from being nounwind.
// Calls that may throw still do.

int may_throw(int);
struct D {
  ~D();
};

int leaf() { return 1; }
int branch(int x) {
  if (x)
    return 2;
  return 3;
}
int calls(int x) { return may_throw(x); }
int cleanup(int x) {
  D d;
  if (x)
    return 1;
  return 0;
}
int handler(int x) {
  try {
    return may_throw(x);
  } catch (...) {
    return 4;
  }
}

// CHECK-DAG: define {{.*}}i32 @_Z4leafv() [[NU:#[0-9]+]]
// CHECK-DAG: define {{.*}}i32 @_Z6branchi(i32 {{.*}}) [[NU]]
// CHECK-DAG: define {{.*}}i32 @_Z7cleanupi(i32 {{.*}}) [[NU]]
// CHECK-DAG: define {{.*}}i32 @_Z5callsi(i32 {{.*}}) [[MAY:#[0-9]+]]
// CHECK-DAG: define {{.*}}i32 @_Z7handleri(i32 {{.*}}) [[MAY]]
// CHECK-DAG: attributes [[NU]] = { mustprogress noinline nounwind optnone {{.*}}}
// CHECK-DAG: attributes [[MAY]] = { mustprogress noinline optnone {{.*}}}

// CIR: #[[STUB:fn_attr[0-9]*]] = #cir<extra({nothrow})>
// CIR: cir.func private @__cir_instrprof_increment(!cir.ptr<!void>, !u64i, !u32i, !u32i) extra(#[[STUB]])

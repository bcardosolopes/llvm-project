// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -fclangir -fclangir-mem2reg \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,CIR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -debug-info-kind=limited -emit-llvm %s -o - \
// RUN:   | FileCheck %s

// The destructor calls that end a block's scope are at its closing brace, as
// in classic CodeGen: when the scope ends, when a return or a break leaves
// it, and in a destructor's epilogue. A temporary's destructor stays at its
// statement.

struct D { ~D(); };
struct E { ~E(); };
void use(D &);
void use(E &);
struct M { D d; ~M(); };
struct T { T(int = 0); ~T(); };
void take(T = T());
int g(int);

int early(int a) {
  D d;
  if (a == 1)
    return g(1);
  if (a == 2)
    return g(2);
  return g(a);
}
// CHECK-LABEL: define {{.*}}i32 @_Z5earlyi(
// CHECK: call void @_ZN1DD1Ev({{.*}}, !dbg ![[EARLY_END:[0-9]+]]

void loop(int n) {
  for (int i = 0; i < n; ++i) {
    E e;
    if (i == 3)
      break;
    use(e);
  }
}
// CHECK-LABEL: define {{.*}}void @_Z4loopi(
// CHECK: call void @_ZN1ED1Ev({{.*}}, !dbg ![[LOOP_END:[0-9]+]]
// CIR: call void @_ZN1ED1Ev({{.*}}, !dbg ![[LOOP_END]]

void temporary() {
  take();
  g(0);
}
// CHECK-LABEL: define {{.*}}void @_Z9temporaryv(
// CHECK: call void @_ZN1TD1Ev({{.*}}, !dbg ![[TEMP:[0-9]+]]

void member() {
  M m;
}
// CHECK-LABEL: define {{.*}}void @_Z6memberv(
// CHECK: call void @_ZN1MD1Ev({{.*}}, !dbg ![[LOCAL_END:[0-9]+]]

M::~M() {
  use(d);
}
// CHECK-LABEL: define {{.*}}void @_ZN1MD2Ev(
// CHECK: call void @_ZN1DD1Ev({{.*}}, !dbg ![[MEMBER_END:[0-9]+]]

// CHECK-DAG: ![[EARLY_END]] = !DILocation(line: 30, column: 1,
// CHECK-DAG: ![[LOOP_END]] = !DILocation(line: 40, column: 3,
// CHECK-DAG: ![[TEMP]] = !DILocation(line: 47, column: 3,
// CHECK-DAG: ![[LOCAL_END]] = !DILocation(line: 55, column: 1,
// CHECK-DAG: ![[MEMBER_END]] = !DILocation(line: 61, column: 1,

// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -std=c++20 \
// RUN:   -fclangir -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -std=c++20 \
// RUN:   -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s

// The likelihood of an `if` whose condition is `&&` or `||` goes to the
// operands, as in classic CodeGen's EmitBranchOnBoolExpr: both operands of an
// unlikely `||` and of a likely `&&` are expected, only the right operand of a
// likely `||` and of an unlikely `&&`. A condition with temporaries to destroy
// is expected as a whole.

void g();
void h();

// CHECK-LABEL: define {{.*}} @_Z12lor_unlikelybb(
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 false)
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 false)
// CHECK-NOT:     @llvm.expect
// CHECK:         ret void
void lor_unlikely(bool a, bool b) {
  if (a || b) [[unlikely]]
    g();
}

// CHECK-LABEL: define {{.*}} @_Z10lor_likelybb(
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 true)
// CHECK-NOT:     @llvm.expect
// CHECK:         ret void
void lor_likely(bool a, bool b) {
  if (a || b) [[likely]]
    g();
}

// CHECK-LABEL: define {{.*}} @_Z13land_unlikelybb(
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 false)
// CHECK-NOT:     @llvm.expect
// CHECK:         ret void
void land_unlikely(bool a, bool b) {
  if (a && b) [[unlikely]]
    g();
}

// CHECK-LABEL: define {{.*}} @_Z11land_likelybb(
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 true)
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 true)
// CHECK-NOT:     @llvm.expect
// CHECK:         ret void
void land_likely(bool a, bool b) {
  if (a && b) [[likely]]
    g();
}

// With an else branch.
// CHECK-LABEL: define {{.*}} @_Z8lor_elsebb(
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 false)
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 false)
// CHECK-NOT:     @llvm.expect
// CHECK:         ret void
void lor_else(bool a, bool b) {
  if (a || b) [[unlikely]]
    g();
  else
    h();
}

// `(a && b) || c` unlikely: `b` and `c` are expected false.
// CHECK-LABEL: define {{.*}} @_Z6nestedbbb(
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 false)
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 false)
// CHECK-NOT:     @llvm.expect
// CHECK:         ret void
void nested(bool a, bool b, bool c) {
  if ((a && b) || c) [[unlikely]]
    g();
}

// An operand that folds to a constant takes no expectation: in `p() && true`
// and `p() || false`, `p()` takes the whole likelihood.
bool p();

// CHECK-LABEL: define {{.*}} @_Z9land_truev(
// CHECK:         %[[P1:.+]] = call {{.*}}i1 @_Z1pv()
// CHECK:         call i1 @llvm.expect.i1(i1 %[[P1]], i1 false)
// CHECK-NOT:     @llvm.expect
// CHECK:         ret void
void land_true() {
  if (p() && true) [[unlikely]]
    g();
  else
    h();
}

// CHECK-LABEL: define {{.*}} @_Z9lor_falsev(
// CHECK:         %[[P2:.+]] = call {{.*}}i1 @_Z1pv()
// CHECK:         call i1 @llvm.expect.i1(i1 %[[P2]], i1 true)
// CHECK-NOT:     @llvm.expect
// CHECK:         ret void
void lor_false() {
  if (p() || false) [[likely]]
    g();
  else
    h();
}

struct T {
  T();
  ~T();
  bool ok() const;
};

// CHECK-LABEL: define {{.*}} @_Z8cleanupsv(
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 false)
// CHECK-NOT:     @llvm.expect
// CHECK:         ret void
void cleanups() {
  if (T().ok() || p()) [[unlikely]]
    g();
}

// A logical operator inside an operand is not part of the branch.
// CHECK-LABEL: define {{.*}} @_Z7operandbb(
// CHECK:         call i1 @llvm.expect.i1(i1 %{{.+}}, i1 false)
// CHECK-NOT:     @llvm.expect
// CHECK:         ret void
void operand(bool a, bool b) {
  if (p() == (a || b)) [[unlikely]]
    g();
}

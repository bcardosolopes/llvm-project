// Verify that the CIR optimization passes tag every missed-optimization
// remark with a fundamental/addressable category marker, so
// the -Rpass-missed stream distinguishes correctness gates (`[fundamental]` --
// the optimization can never fire there) from lift-able current pass
// limitations (`[addressable]` -- the drill targets for capturing more).
//
// The marker is appended by the central cir::emitOptimizationRemarkMissed
// overload from a single reason->category table (CIRPassRemarks.h). This test
// exercises TWO passes with one fundamental and one addressable reject each:
//
//   * cir-function-devirt: a lambda capture too large for the std::function SBO
//     is a FUNDAMENTAL gate; a std::function local passed (copied) to another
//     function is an ADDRESSABLE limitation (the use-visitor could be extended).
//   * cir-move-opt: a copy of a possibly-unknown pointee is a FUNDAMENTAL gate
//     (converting to a move could mutate an object still observed elsewhere).
//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-move-opt \
// RUN:   -fclangir-emit-pass-remarks -Rpass-missed=cir \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s

#include <functional>

// FUNDAMENTAL (cir-function-devirt): capture too large for the std::function
// SBO (4 by-ref longs = 32 bytes, exceeds the libstdc++/libc++ SBO buffers).
int fd_fundamental() {
  long a = 1, b = 2, c = 3, d = 4;
  std::function<int(int)> fn = [&a, &b, &c, &d](int x) {
    return x + a + b + c + d;
  };
  return fn(7);
}

// ADDRESSABLE (cir-function-devirt): the std::function local is passed (copied)
// to another function -- an escaping / non-'this' use the pass does not model.
int consume(std::function<int(int)> g);
int fd_addressable() {
  std::function<int(int)> fn = [](int x) { return x + 1; };
  return consume(fn);
}

// FUNDAMENTAL (cir-move-opt): the copied pointee may be unknown, so converting
// the copy assignment to a move could mutate an object still observed via the
// unknown pointer. (Out-of-line defaulted operator= keeps the copy a real call,
// i.e. a move-opt candidate.)
struct A {
  A() = default;
  A(const A &) = default;
  A(A &&) = default;
  A &operator=(const A &);
  A &operator=(A &&);
  int i;
};
A &A::operator=(const A &) = default;
A &A::operator=(A &&) = default;

void mo_fundamental(A *unknown) {
  A a, b;
  A *maybe_a = unknown ? unknown : &a;
  b = *maybe_a;
}

// CHECK-DAG: remark: rejected: callable does not fit in SBO {{\[}}fundamental{{\]}}{{.*}}-Rpass-missed=cir-function-devirt
// CHECK-DAG: remark: {{.*}}std::function alloca used as non-this operand{{.*}}{{\[}}addressable{{\]}}{{.*}}-Rpass-missed=cir-function-devirt
// CHECK-DAG: remark: copied object may be unknown {{\[}}fundamental{{\]}}{{.*}}-Rpass-missed=cir-move-opt

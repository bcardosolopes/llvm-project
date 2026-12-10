// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-raise -mllvm -cir-test-container-state \
// RUN:   -I %S/Inputs %s -o - | FileCheck %s

// The container state analysis on its own: the test pass writes, on each
// classified call on a tracked local string or vector, the facts that hold
// before the call. No call is rewritten.

#include "std-containers.h"

void use(const std::string &);
void sink(std::vector<int> &);

// A literal gives an exact size, the short representation and the contents.
// CHECK-LABEL: cir.func dso_local @_Z7literalv
// CHECK: 4sizeEv({{.*}}container_facts = "size: size [5, 5], capacity >= 22, short, contents 'hello', local"
// CHECK: D1Ev({{.*}}container_facts = "dtor: size [5, 5], capacity >= 22, short, contents 'hello', local"
size_t literal() {
  std::string s("hello");
  return s.size();
}

// A call that takes the string by const reference may change it: after it
// nothing is known, and the string has escaped.
// CHECK-LABEL: cir.func dso_local @_Z9after_usev
// CHECK: 4sizeEv({{.*}}container_facts = "size: size [0, inf], escaped"
size_t after_use() {
  std::string s("ab");
  use(s);
  return s.size();
}

// Two paths join: the size is an interval, the contents are unknown.
// CHECK-LABEL: cir.func dso_local @_Z13branch_appendb
// CHECK: 6appendEPKc({{.*}}container_facts = "append_cstr: size [2, 2], capacity >= 22, short, contents 'ab', local"
// CHECK: 4sizeEv({{.*}}container_facts = "size: size [2, 4], capacity >= 22, short, local"
size_t branch_append(bool c) {
  std::string s("ab");
  if (c)
    s.append("cd");
  return s.size();
}

// reserve gives a capacity bound, and each push_back moves the size; after
// the vector is passed to an unknown function it has escaped.
// CHECK-LABEL: cir.func dso_local @_Z8reservedv
// CHECK: 7reserveEm({{.*}}container_facts = "reserve: size [0, 0], local"
// CHECK: 9push_backERKi({{.*}}container_facts = "push_back: size [0, 0], capacity >= 8, local"
// CHECK: 9push_backERKi({{.*}}container_facts = "push_back: size [1, 1], capacity >= 8, local"
// CHECK: D1Ev({{.*}}container_facts = "dtor: size [0, inf], escaped"
void reserved() {
  std::vector<int> v;
  v.reserve(8);
  v.push_back(1);
  v.push_back(2);
  sink(v);
}

// A loop with a break nested in an if: the break's state reaches the code
// after the loop, where the vector may hold any number of elements.
// CHECK-LABEL: cir.func dso_local @_Z10loop_breaki
// CHECK: 7reserveEm({{.*}}container_facts = "reserve: size [0, 0], local"
// CHECK: 9push_backERKi({{.*}}container_facts = "push_back: size [0, inf], capacity >= 4, local"
// CHECK: 9push_backERKi({{.*}}container_facts = "push_back: size [0, inf], capacity >= 4, local"
// CHECK: cir.return
void loop_break(int n) {
  std::vector<int> v;
  v.reserve(4);
  for (int i = 0; i < n; ++i) {
    v.push_back(i);
    if (i == 2)
      break;
  }
  v.push_back(9);
  sink(v);
}

// A self move-assignment leaves nothing known.
// CHECK-LABEL: cir.func dso_local @_Z9self_movev
// CHECK: aSEOS3_({{.*}}container_facts = "move_assign: size [1, 1], capacity >= 1, local"
// CHECK: 4sizeEv({{.*}}container_facts = "size: size [0, inf], local"
unsigned long self_move() {
  std::vector<int> v;
  v.push_back(1);
  v = std::move(v);
  return v.size();
}

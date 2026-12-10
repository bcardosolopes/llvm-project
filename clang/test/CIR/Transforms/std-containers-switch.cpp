// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-test-container-state \
// RUN:   -I %S/Inputs %s -o - | FileCheck %s --check-prefix=FACTS

// Switches whose cases end in `break` (audit 2026-11-26, hole 6). Effects in
// such a case must reach the code after the switch. Breaks and continues
// nested in a scope or an `if` are covered in std-containers-jumps.cpp.

#include "std-containers-audit.h"

// A flat switch in a loop: the break leaves the case, the push_back reaches
// the size() after the loop, which must not fold to 0.
// CHECK-LABEL: cir.func dso_local @_Z11loop_switchi
// CHECK-NOT: cir.const #cir.int<0> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
// FACTS-LABEL: cir.func dso_local @_Z11loop_switchi
// FACTS: 4sizeEv{{.*}}"size: size [0, inf], local"
size_t loop_switch(int x) {
  std::string s;
  for (int i = 0; i < 3; ++i) {
    switch (x) {
    case 0:
      s.push_back('a');
      break;
    }
  }
  return s.size();
}

// No loop: the code after the switch is reached by the case and by the
// skip edges.
// CHECK-LABEL: cir.func dso_local @_Z10flat_in_ifii
// CHECK-NOT: cir.const #cir.int<0> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
// FACTS-LABEL: cir.func dso_local @_Z10flat_in_ifii
// FACTS: 4sizeEv{{.*}}"size: size [0, inf], local"
size_t flat_in_if(int c, int x) {
  std::string s;
  if (c) {
    switch (x) {
    case 0:
      s.push_back('a');
      break;
    }
  }
  return s.size();
}

// The string may be long after the switch: the destructor stays, and c_str()
// is not the short clone.
// CHECK-LABEL: cir.func dso_local @_Z8flat_twoi
// CHECK-NOT: cir.const #cir.int<3> : !u64i
// CHECK: cir.call {{.*}}5c_strEv(
// CHECK: cir.call {{.*}}D1Ev
// CHECK: cir.return
char flat_two(int x) {
  std::string s("abc");
  switch (x) {
  case 0:
    s += "0123456789012345678901234567";
    break;
  default:
    break;
  }
  return s.c_str()[2];
}

// The capacity reserved before the switch is not enough for the loop after
// it on the path through the case: the loop's push_back must grow.
// CHECK-LABEL: cir.func dso_local @_Z14stale_capacityii
// CHECK-NOT: .spec.
// CHECK: cir.return
// FACTS-LABEL: cir.func dso_local @_Z14stale_capacityii
// FACTS: 7reserveEm{{.*}}"reserve: size [0, 0], local"
// FACTS: 9push_back{{.*}}"push_back: size [0, inf], local"
// FACTS: 9push_back{{.*}}"push_back: size [1, inf], capacity >= 1, local"
// FACTS: 9push_back{{.*}}"push_back: size [2, inf], capacity >= 2, local"
// FACTS: 9push_back{{.*}}"push_back: size [0, inf], local"
// FACTS: 4sizeEv{{.*}}"size: size [0, inf], local"
size_t stale_capacity(int c, int x) {
  std::vector<int> v;
  v.reserve(4);
  if (c) {
    switch (x) {
    case 0:
      v.push_back(1);
      v.push_back(2);
      v.push_back(3);
      break;
    }
  }
  for (int i = 0; i < 4; ++i)
    v.push_back(10 + i);
  return v.size();
}

// The MobileConfig slot shape: the vector grows in a loop whose body ends in
// a switch with breaks; a slot id comes from size().
// CHECK-LABEL: cir.func dso_local @_Z5buildPKiiPi
// CHECK-NOT: cir.const #cir.int<0> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
int build(const int *types, int n, int *slots) {
  std::vector<int> ids;
  int acc = 0;
  for (int i = 0; i < n; ++i) {
    int slot = -1;
    if (types[i] >= 0) {
      slot = (int)ids.size();
      ids.push_back(i);
    }
    switch (types[i]) {
    case 0:
      acc += 1;
      break;
    case 1:
      acc += 2;
      break;
    default:
      break;
    }
    slots[i] = slot;
  }
  return acc + (int)ids.size() * 100;
}

// A break nested in an if: its state reaches the code after the loop, where
// the string may hold any number of characters.
// FACTS-LABEL: cir.func dso_local @_Z12nested_breaki
// FACTS: 9push_backEc{{.*}}"push_back: size [0, inf], capacity >= 22, local"
// FACTS: 4sizeEv{{.*}}"size: size [0, inf], capacity >= 22, local"
// FACTS: cir.return
// CHECK-LABEL: cir.func dso_local @_Z12nested_breaki
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t nested_break(int x) {
  std::string s;
  for (int i = 0; i < 3; ++i) {
    s.push_back('a');
    if (i == x)
      break;
  }
  return s.size();
}

// Without a switch or a loop the analysis still folds.
// CHECK-LABEL: cir.func dso_local @_Z9no_switchv
// CHECK: cir.const #cir.int<3> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
// FACTS-LABEL: cir.func dso_local @_Z9no_switchv
// FACTS: C1EPKc{{.*}}"ctor_cstr: size [0, inf], local"
size_t no_switch() {
  std::string s("abc");
  return s.size();
}

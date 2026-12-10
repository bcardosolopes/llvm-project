// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -I %S/Inputs %s -o - | FileCheck %s

#include "std-containers.h"

static int moves;

struct Pod {
  int x;
};

// Evil is trivially copyable, but it declares its copy constructor, so it
// has no move constructor, and its constructor template takes every rvalue:
// a reallocation runs it once per element.
struct Evil {
  int x;
  Evil() : x(0) {}
  Evil(const Evil &) = default;
  template <class U> Evil(U &&u) noexcept : x(u.x) { ++moves; }
  Evil &operator=(const Evil &) = default;
};

// A reserve with nothing after it that needs the capacity is deleted when
// moving the elements runs no program code.
// CHECK-LABEL: cir.func {{.*}}@_Z11reserve_pod3Pod
// CHECK-NOT: cir.call {{.*}}7reserveEm
// CHECK: cir.return
void reserve_pod(Pod p) {
  std::vector<Pod> v;
  v.push_back(p);
  v.reserve(64);
}

// CHECK-LABEL: cir.func {{.*}}@_Z12reserve_evil4Evil
// CHECK: cir.call {{.*}}7reserveEm
// CHECK: cir.return
void reserve_evil(Evil e) {
  std::vector<Evil> v;
  v.push_back(e);
  v.reserve(64);
}

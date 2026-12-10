// An ifunc names its resolver, not the function a call to it runs: the
// container queries must not read the resolver's body as the callee's. Here
// the resolver writes nothing, but the function it returns appends to the
// vector, which has escaped, so the call keeps no fact about its size.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-test-container-state \
// RUN:   -I %S/Inputs %s -o - | FileCheck %s --check-prefix=FACTS

#include "std-containers.h"

void keep(std::vector<int> *v);
std::vector<int> *GV;
static void impl() { GV->push_back(7); }
extern "C" void (*resolve_f())() { return impl; }
void f() __attribute__((ifunc("resolve_f")));

// FACTS-LABEL: cir.func {{.*}}@_Z13through_ifuncv(
// FACTS: container_facts = "clear: size [0, inf], escaped"
// FACTS: container_facts = "size: size [0, inf], escaped"
unsigned long through_ifunc() {
  std::vector<int> v;
  keep(&v);
  v.clear();
  f();
  return v.size();
}

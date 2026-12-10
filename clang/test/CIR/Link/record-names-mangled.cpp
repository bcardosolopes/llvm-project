// With records named by their mangled names (-cir-record-names-mangled), an
// unnamed type with no linkage is `$_<N>`, from a counter of the unit's own:
// `$_0` here, `$_1` where another unnamed type comes first. A record that
// holds one is still one record in both units, and the one-definition check
// passes.

// RUN: rm -rf %t && split-file %s %t && cd %t
// DEFINE: %{cc} = %clang --target=aarch64-unknown-linux-android -fclangir \
// DEFINE:   -fclangir-fat-objects -O1 -mllvm -cir-record-mangled-names \
// DEFINE:   -mllvm -cir-record-names-mangled
// RUN: %{cc} -c q1.cpp -o q1.cpp.o
// RUN: %{cc} -c q2.cpp -o q2.cpp.o
// RUN: cir-link q1.cpp.o q2.cpp.o --odr-severity=record-mangled=error \
// RUN:   -o q.cir
// RUN: cir-opt q.cir | FileCheck %s
// CHECK: !cir.record<struct "1Q" mangled {
// CHECK-NOT: "1Q.m

//--- q.h
static struct {
  long a;
} uv;
struct Q {
  decltype(uv) m;
  int k;
};

//--- q1.cpp
#include "q.h"
int q1(Q *q) { return q->k; }

//--- q2.cpp
static struct {
  int z;
} other;
#include "q.h"
int q2(Q *q) { return q->k + other.z; }

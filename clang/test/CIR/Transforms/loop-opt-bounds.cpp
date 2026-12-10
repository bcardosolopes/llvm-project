// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s
//
// The bounds transform moves a bound the loop cannot change out of the
// condition, and replaces a hardened operator[] whose index the loop keeps
// inside [0, size()) by the element address.

#include "Inputs/loop-opt-std.h"

void ext(int) noexcept;

// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}iotaRNSt3__16vectorIiNS_9allocatorIiEEEE
// The size and the data pointer are read once, before the loop.
// CHECK:      %[[SIZE:.*]] = cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE4sizeEv
// CHECK:      %[[BEGIN:.*]] = cir.get_member %{{.*}}[0] {name = "__begin_"}
// CHECK:      %[[DATA:.*]] = cir.load %[[BEGIN]]
// CHECK:      cir.for : cond {
// CHECK:        cir.cmp(lt, %{{.*}}, %[[SIZE]])
// CHECK:      } body {
// CHECK-NOT:    cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// CHECK:        cir.ptr_stride inbounds %[[DATA]], %{{.*}} : (!cir.ptr<!s32i>, !u64i)
// CHECK:      } step {
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: replaced 1 checked operator[] call(s) by element addresses
void iota(std::vector<int> &v) {
  for (size_t i = 0; i < v.size(); ++i)
    v[i] = (int)i;
}

// A signed induction variable compared after widening: the check still
// goes, since i stays in [0, size()).
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}mixed_signRKNSt3__16vectorIlNS_9allocatorIlEEEE
// CHECK:      cir.for : cond {
// CHECK:      } body {
// CHECK-NOT:    cir.call @_ZNKSt3__16vectorIlNS_9allocatorIlEEEixEm
// CHECK:      } step {
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: replaced 1 checked operator[] call(s) by element addresses
long mixed_sign(const std::vector<long> &v) {
  long s = 0;
  for (int i = 0; i < v.size(); ++i)
    s += v[i];
  return s;
}

// An index one past the induction variable is not proven in range.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}off_by_oneRNSt3__16vectorIiNS_9allocatorIiEEEE
// CHECK:      cir.for : cond {
// CHECK:      } body {
// CHECK:        cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// CHECK:      } step {
void off_by_one(std::vector<int> &v) {
  for (size_t i = 0; i < v.size(); ++i)
    v[i + 1] = 0;
}

// The call may change the caller's vector: nothing moves.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}unknown_callRNSt3__16vectorIiNS_9allocatorIiEEEE
// CHECK:      cir.for : cond {
// CHECK:        cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE4sizeEv
// CHECK:      } body {
// CHECK:        cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// CHECK:      } step {
void unknown_call(std::vector<int> &v) {
  for (size_t i = 0; i < v.size(); ++i)
    ext(v[i]);
}

// It cannot reach a local vector whose address never escapes.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}local_containeri
// CHECK:      cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE4sizeEv
// CHECK:      cir.for : cond {
// CHECK-NOT:    cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE4sizeEv
// CHECK:      } body {
// CHECK-NOT:    cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// CHECK:      } step {
int local_container(int n) {
  std::vector<int> v(n);
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i) {
    ext(i);
    s += v[i];
  }
  return s;
}

// std::array's check: the induction variable runs over [0, 3) and the
// index i + 1 stays below 4.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}shiftRNSt3__15arrayIiLm4EEE
// CHECK:      } body {
// CHECK-NOT:    cir.call @_ZNSt3__15arrayIiLm4EEixEm
// CHECK:        cir.get_member %{{.*}}[0] {name = "__elems_"}
// CHECK:      } step {
// REMARK: remark: replaced 2 checked std::array operator[] call(s) by element addresses
void shift(std::array<int, 4> &a) {
  for (int i = 0; i < 3; ++i)
    a[i] = a[i + 1];
}

// ... but not past the end.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}shift_badRNSt3__15arrayIiLm4EEE
// CHECK:      } body {
// CHECK:        cir.call @_ZNSt3__15arrayIiLm4EEixEm
// CHECK:      } step {
void shift_bad(std::array<int, 4> &a) {
  for (int i = 0; i < 4; ++i)
    a[i] = a[i + 1];
}

// A search loop leaves early, so it is not raised, but the in-place
// transforms still apply: the bound moves out of the condition and the
// checked operator[] goes.
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: replaced 1 checked operator[] call(s) by element addresses
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}find
// CHECK-NOT:  cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// CHECK:      cir.return
int find(std::vector<int> &v, int x) {
  for (size_t i = 0; i < v.size(); ++i)
    if (v[i] == x)
      return (int)i;
  return -1;
}

// The counter is read after the loop.
// REMARK: remark: moved the loop bound out of the condition
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}first_zero
// CHECK:      cir.return
size_t first_zero(std::vector<int> &v) {
  size_t i;
  for (i = 0; i < v.size(); ++i)
    if (!v[i])
      break;
  return i;
}

// `i != size()` from 1 runs past the end of an empty vector, where the
// checked call traps first: the loop is not taken and the check stays.
// REMARK-NOT: :[[@LINE+6]]:3: remark: {{.*}}replaced
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}ne_from_one
// CHECK: cir.call {{.*}}vector{{.*}}ix
// CHECK: cir.return
int ne_from_one(std::vector<int> &v) {
  int s = 0;
  for (int i = 1; i != v.size(); ++i)
    s += v[i];
  return s;
}

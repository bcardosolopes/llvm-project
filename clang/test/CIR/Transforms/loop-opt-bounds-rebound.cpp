// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -ftrivial-auto-var-init=zero -emit-cir \
// RUN:   -mllvm -clangir-loop-opt=bounds %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
//
// The bounds transform replaces `c[i]` by the element address only when `c`
// is the container whose size bounds the loop. A pointer read from a local
// stands for what the local holds in the loop, so a value read from it at
// another time is a different pointer.

#include "Inputs/loop-opt-std.h"

// `first` holds what `cur` pointed to before it moved to `big`.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}bound_beforeRNSt3__16vectorIiNS_9allocatorIiEEEES4_
// CHECK:      cir.for : cond {
// CHECK:      } body {
// CHECK:        cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// CHECK:      } step {
int bound_before(std::vector<int> &small, std::vector<int> &big) {
  std::vector<int> *cur = &small;
  std::vector<int> &first = *cur;
  cur = &big;
  int s = 0;
  for (size_t i = 0; i < cur->size(); ++i)
    s += first[i];
  return s;
}

// `cur` is not written again: `first` is the vector that bounds the loop.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}bound_sameRNSt3__16vectorIiNS_9allocatorIiEEEE
// CHECK:      cir.for : cond {
// CHECK:      } body {
// CHECK-NOT:    cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// CHECK:      } step {
int bound_same(std::vector<int> &v) {
  std::vector<int> *cur = &v;
  std::vector<int> &first = *cur;
  int s = 0;
  for (size_t i = 0; i < cur->size(); ++i)
    s += first[i];
  return s;
}

// One store to `cur`, but it can run after `prev` reads it, in a later
// iteration: `prev` may hold an earlier row (null, from the zero fill, at
// first).
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}previous_rowRNSt3__16vectorINS0_IiNS_9allocatorIiEEEENS1_IS3_EEEE
// CHECK:      cir.for : cond {
// CHECK:      cir.for : cond {
// CHECK:      } body {
// CHECK:        cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// CHECK:      } step {
int previous_row(std::vector<std::vector<int>> &rows) {
  std::vector<int> *cur;
  int s = 0;
  for (size_t k = 0; k < rows.size(); ++k) {
    std::vector<int> *prev = cur;
    if (k & 1)
      cur = &rows[k];
    if (prev)
      for (size_t i = 0; i < cur->size(); ++i)
        s += (*prev)[i];
  }
  return s;
}

// The iterator has moved past begin(), by a store to its pointer, as an
// inlined increment does.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}moved_iteratorRNSt3__16vectorINS0_IiNS_9allocatorIiEEEENS1_IS3_EEEE
// CHECK:      cir.for : cond {
// CHECK:      } body {
// CHECK:        cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// CHECK:      } step {
int moved_iterator(std::vector<std::vector<int>> &vv) {
  auto it = vv.begin();
  ++it.__i_;
  std::vector<int> &row0 = vv[0];
  int s = 0;
  for (size_t j = 0; j < row0.size(); ++j)
    s += (*it.__i_)[j];
  return s;
}

// begin() was called on what `cur` held before it moved to `b`.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}stale_beginRNSt3__16vectorINS0_IiNS_9allocatorIiEEEENS1_IS3_EEEES6_
// CHECK:      cir.for : cond {
// CHECK:      } body {
// CHECK:        cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm
// CHECK:      } step {
int stale_begin(std::vector<std::vector<int>> &a,
                std::vector<std::vector<int>> &b) {
  std::vector<std::vector<int>> *cur = &a;
  auto it = cur->begin();
  cur = &b;
  std::vector<int> &row0 = (*cur)[0];
  int s = 0;
  for (size_t j = 0; j < row0.size(); ++j)
    s += (*it.__i_)[j];
  return s;
}

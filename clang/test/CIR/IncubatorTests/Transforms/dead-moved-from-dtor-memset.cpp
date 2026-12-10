// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -ftrivial-auto-var-init=zero \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -emit-cir -clangir-verify-diagnostics %s -o /dev/null
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -ftrivial-auto-var-init=zero \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-dead-moved-from-dtor %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s

// Tests that the dead-moved-from-dtor pass treats `cir.libc.memset`,
// `cir.libc.memcpy`, and `cir.libc.memmove` as non-escaping pointer uses
// when they appear before the move. CIR codegens these for auto-init
// zero-fill (`-ftrivial-auto-var-init=zero`) on aggregates with arrays,
// and for array-init copy patterns. Without the whitelist, the pass
// rejected with "source has non-call-like derived-pointer use whose
// subsequent uses extend past the move", because the memset/memcpy
// users of the bitcasted alloca pointer were unrecognized ops.
//
// This unblocks the `firstMatchingField` return-by-value idiom seen in
// llvm/Support's ActiveFields.cpp during V3 dev-dead-dtor validation
// (3 additional dtor eliminations in that file alone).

namespace std {
template <typename T> struct remove_reference       { typedef T type; };
template <typename T> struct remove_reference<T &>  { typedef T type; };
template <typename T> struct remove_reference<T &&> { typedef T type; };
template <typename T>
typename remove_reference<T>::type &&move(T &&t) noexcept;
} // namespace std

// Aggregate large enough that auto-init lowers to cir.libc.memset.
struct Vec {
  Vec() {}
  // The pass now PROVES that destroying the moved-from
  // source is a no-op instead of assuming it, so the fixture has to model a
  // real owning type -- the move ctor clears the source and the destructor's
  // one side effect is guarded by that null test. The declaration-only move
  // ctor this file used before is now rejected as DmdtMoveCtorNotVisible.
  Vec(Vec &&o) : owned(o.owned) { o.owned = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~Vec() { if (owned) delete owned; }
  int data[10];
  int *owned;
};

void consume(Vec v);

// =====================================================================
// Positive: auto-init zero-fill emits cir.libc.memset on the source's
// alloca (via a cir.cast bitcast). The memset is a write-only address
// use that strictly precedes the move; the dtor of `v` should be
// eliminated.
// =====================================================================
void test_memset_zero_init() {
  // CHECK-LABEL: cir.func {{.*}}@_Z21test_memset_zero_initv
  // CHECK: cir.libc.memset
  // The dtor of `v` (the alloca at %0) is eliminated; the only remaining
  // dtor in this function is for the move-ctor temporary inside cir.scope.
  // CHECK-NOT: cir.call @_ZN3VecD1Ev(%0)
  Vec v;
  consume(std::move(v));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

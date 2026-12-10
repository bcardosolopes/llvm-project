// dead-moved-from-dtor must not delete the destructor of a
// moved-from local whose moved-from state is NOT trivially destructible. This
// file was XFAILed when it was written, to pin the defect; the fix landed and
// the XFAIL came off. It is now a regression test.
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 \
// RUN:   -fclangir -fclangir-dead-moved-from-dtor -emit-cir %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 \
// RUN:   -fclangir -fclangir-dead-moved-from-dtor \
// RUN:   -fclangir-dead-moved-from-dtor-ipa -emit-cir %s -o - \
// RUN:   | FileCheck %s
//
// Both arms matter. The IPA path (isParamAlwaysMoved) reaches the same
// conclusion by a different route -- the callee's summary says the parameter
// is moved on every exit path, so the caller elides the source's destructor --
// and it used to make the identical unchecked assumption about what that
// destructor does. A fix applied only to the intraprocedural path would have
// left the IPA path deleting the same live destructors, so both paths now
// consult the moved-from-state proof (provenNoOpAfterMove and
// provenNoOpForDtorRecord respectively) before erasing anything.
//
// The pass's old premise -- "the moved-from destructor is a no-op for standard
// library types" -- was asserted in its header comment and never checked.
// Eligibility was purely structural (CtorKind::Move on the callee, a
// same-record-type dtor, alloca root, use ordering, dominance), so the premise
// got applied to every type, including:
//
//   1. a type whose move constructor is defined in another translation unit,
//      where the moved-from state is not merely non-trivial but unknowable; and
//   2. a type whose move constructor deliberately leaves the source owning a
//      resource -- which is what folly::small_vector's move ctor does for an
//      inline-storage (non-isExtern) source, and which nothing in the language
//      forbids for any type.
//
// Case 1 is now rejected as DmdtMoveCtorNotVisible and case 2 as
// DmdtMovedFromDtorNotProvenNoOp. Each function below must keep TWO destructor
// calls: one for the by-value argument temporary and one for the moved-from
// source local.
//
// Runtime witness for case 1, three TUs at -O2: before the fix the
// program leaked one object under -fclangir-dead-moved-from-dtor and none
// without it; after the fix both arms report zero.
//
// clang/test/CIR/Transforms/dead-moved-from-dtor-type-agnostic.cpp pins the
// structural half of the eligibility rule, which the fix restated rather than
// replaced: the proof is a new condition on the bodies, not a type list.

namespace std {
template <typename T> struct remove_reference {
  typedef T type;
};
template <typename T> struct remove_reference<T &> {
  typedef T type;
};
template <typename T> struct remove_reference<T &&> {
  typedef T type;
};
template <typename T> typename remove_reference<T>::type &&move(T &&t) noexcept;
} // namespace std

// ---------------------------------------------------------------------------
// 1. Move constructor declared but not defined here. The compiler cannot know
//    what state the source is left in, so the destructor must be kept.
// ---------------------------------------------------------------------------

struct OpaqueMove {
  void *owned;
  OpaqueMove();
  OpaqueMove(OpaqueMove &&) noexcept; // definition lives in another TU
  ~OpaqueMove();
};

void sink_opaque(OpaqueMove);

void test_opaque_move_ctor() {
  // CHECK-LABEL: cir.func {{.*}}@_Z21test_opaque_move_ctorv
  // CHECK-COUNT-2: cir.call @_ZN10OpaqueMoveD1Ev
  OpaqueMove o;
  sink_opaque(std::move(o));
}

// ---------------------------------------------------------------------------
// 2. Move constructor visible, and it leaves the source owning its resource.
//    The moved-from destructor has real work to do.
// ---------------------------------------------------------------------------

extern "C" void *malloc(unsigned long);
extern "C" void free(void *);

struct KeepsOwning {
  void *owned;
  KeepsOwning() { owned = malloc(8); }
  // A "move" is allowed to be a copy. The source keeps its own allocation.
  KeepsOwning(KeepsOwning &&) noexcept : owned(malloc(8)) {}
  ~KeepsOwning() { free(owned); }
};

void sink_keeps_owning(KeepsOwning);

void test_moved_from_still_owns() {
  // CHECK-LABEL: cir.func {{.*}}@_Z26test_moved_from_still_ownsv
  // CHECK-COUNT-2: cir.call @_ZN11KeepsOwningD1Ev
  KeepsOwning k;
  sink_keeps_owning(std::move(k));
}

// ---------------------------------------------------------------------------
// 3. The same defect reached through the interprocedural path. The callee
//    consumes its rvalue-reference parameter on every exit, so the IPA
//    summary marks the parameter always-moved and the caller elides the
//    source's destructor -- without ever asking what destroying the
//    moved-from source would have done. Here it would have freed the
//    allocation the "move" left behind.
//
//    The caller has only one destructor call to make (there is no by-value
//    argument temporary in the caller when the callee takes T&&), so this
//    fixture checks for one, not two.
// ---------------------------------------------------------------------------

void keeps_owning_always_moves(KeepsOwning &&m) {
  sink_keeps_owning(static_cast<KeepsOwning &&>(m));
}

void test_ipa_moved_from_still_owns() {
  // CHECK-LABEL: cir.func {{.*}}@_Z30test_ipa_moved_from_still_ownsv
  // CHECK: cir.call @_ZN11KeepsOwningD1Ev
  KeepsOwning k;
  keeps_owning_always_moves(static_cast<KeepsOwning &&>(k));
}

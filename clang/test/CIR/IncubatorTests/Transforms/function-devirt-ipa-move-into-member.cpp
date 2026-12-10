// RUN: %clang -fclangir -fclangir-function-devirt-ipa -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -emit-cir -S %s -o - 2>&1 | FileCheck %s

// This test pins the pass's *correct, conservative* behavior on the
// move-into-member pattern for the current CIR codegen.
//
// Here `std::move(b)` into a by-value std::function ctor parameter is lowered
// as a move-CONSTRUCTED temporary passed by pointer, which the Sink ctor then
// move-constructs into its `beginFn` member. The callable is only ever invoked
// in a *different* method (Sink::call() -> beginFn()), never on the ctor
// parameter itself. The IPA pass specializes callees by replacing operator()
// calls *on a parameter*; since the parameter is never invoked here, there is
// nothing for parameter-specialization to devirtualize. The pass therefore
// (correctly) leaves the ctor call and the beginFn() invocation indirect -- no
// clone, no miscompile.
//
// Meaningfully devirtualizing this pattern requires object/field-sensitive IPA
// (propagate the known callable into the constructed object's beginFn member,
// then devirtualize beginFn() at the call() site). That is a larger capability
// than the current parameter-specialization architecture supports and is
// left as future work. The
// intra-procedural cases and the other IPA cases (function-devirt-ipa.cpp)
// devirtualize correctly on this base.

#include <functional>

// move-into-member-field pattern (the pando "Iterable" idiom): the callee takes
// a std::function by value and move-constructs it into a member field.
struct Sink {
  std::function<int()> beginFn;
  Sink(std::function<int()> b) : beginFn(std::move(b)) {}
  int call() const { return beginFn(); }
};

int test_ipa_move_into_member() {
  std::function<int()> b = []() { return 7; };
  Sink s(std::move(b));
  return s.call();
}

// No specialized (.devirt) clone of the Sink ctor is produced for this pattern.
// CHECK-NOT: {{@_ZN4SinkC[12]E.*\.devirt}}
//
// The Sink ctor call stays the ORIGINAL (non-specialized) symbol -- the literal
// '(' right after the mangled name rules out any '...devirt...(' clone target.
// Accept either ctor variant (C1 complete-object / C2 base-object): which one
// CIRGen emits for a local `Sink s(...)` is a codegen detail this pass test has
// no stake in, and it has changed across base bumps. The CHECK-NOT above
// already covers both.
// CHECK-LABEL: cir.func {{.*}}@_Z25test_ipa_move_into_memberv
// CHECK: cir.call{{.*}}@_ZN4SinkC{{[12]}}ESt8functionIFivEE(

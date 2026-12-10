// Audit hypothesis H, refuted — kept as a pinning test.
//
// Under -fclangir-opt-evaluate-only the intra-procedural dead-moved-from-dtor
// path does not erase the destructors it claims, so the interprocedural path
// that runs afterwards still sees them in the IR. The worry was that IPA would
// then re-claim destructors the intra path had already counted, inflating
// NumDMDTRemoved + NumDMDTRemovedIPA in exactly the census the flag exists to
// produce.
//
// It does not, and the reason is structural rather than lucky: for both paths
// to claim the same destructor they would need the same source pointer, and
// their ordering requirements are mutually exclusive. If the IPA call site
// precedes the move, the intra path rejects the move (use-after-move); if it
// follows the move, the IPA path rejects the call (the move is a use of the
// source that does not strictly precede the call). Neither path skips the
// other's call shape.
//
// Because that argument rests on two independent ordering checks that a future
// refactor could weaken -- in particular the planned split into two passes,
// which separates the two `dtorsAlreadyClaimed` sets even further apart -- this
// test pins the parity. It exercises the intra and IPA paths in the same TU,
// which the existing dead-moved-from-dtor-evaluate-only.cpp does not.
//
// The -print-stats counter dump needs an asserts build.
// REQUIRES: asserts

// Transform run.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -print-stats -emit-cir %s -o /dev/null 2>&1 | FileCheck %s
//
// Evaluate-only run: identical counters, and the single check-prefix below is
// run against both command lines so they cannot drift apart.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -fclangir-opt-evaluate-only \
// RUN:   -print-stats -emit-cir %s -o /dev/null 2>&1 | FileCheck %s

namespace std {

template <typename T> struct remove_reference       { typedef T type; };
template <typename T> struct remove_reference<T &>  { typedef T type; };
template <typename T> struct remove_reference<T &&> { typedef T type; };

template <typename T>
typename remove_reference<T>::type &&move(T &&t) noexcept;

} // namespace std

void release(int);

// The move ctor and the destructor are defined here rather than declared: the
// pass will not eliminate a destructor whose moved-from state it cannot see,
// and with out-of-line bodies both paths bail out as
// MoveCtorNotVisible, which would make the parity below vacuous. The move
// clears `data` and the destructor's only side effect is guarded by it, so
// destroying a moved-from Widget is provably a no-op.
struct Widget {
  Widget() {}
  Widget(Widget &&o) : data(o.data) { o.data = 0; }
  Widget(const Widget &) = default;
  ~Widget() {
    if (data)
      release(data);
  }
  int data;
};

void sink(Widget w);
void use(Widget &w);

// Intra-procedural firing site: `a` is moved into `b` and never used again.
void intra_site() {
  Widget a;
  Widget b(std::move(a));
  use(b);
}

// Interprocedural firing site: the callee consumes its parameter via a
// move-ctor on every exit, so the caller's destructor of `a` is elided by the
// IPA path rather than the intra path.
void always_moves(Widget &&m) { sink(std::move(m)); }

void ipa_site() {
  Widget a;
  always_moves(std::move(a));
}

// One destructor removed by each path, and the same values under
// evaluate-only.
// CHECK-DAG: {{^ *}}1 cir-dead-moved-from-dtor {{.*}}destructors of moved-from sources eliminated
// CHECK-DAG: {{^ *}}1 cir-dead-moved-from-dtor {{.*}}destructors eliminated via interprocedural guarantee (IPA)

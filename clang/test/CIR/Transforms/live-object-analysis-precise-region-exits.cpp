// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -O2 -fclangir-move-opt \
// RUN:   -mllvm -cir-move-opt-require-equivalence=false \
// RUN:   -mllvm -cir-live-object-precise-region-exits \
// RUN:   -Rpass=cir-move-opt -emit-obj %s -o /dev/null 2>&1 | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -O2 -fclangir-move-opt \
// RUN:   -mllvm -cir-move-opt-require-equivalence=false \
// RUN:   -mllvm -cir-live-object-precise-region-exits \
// RUN:   -mllvm -cir-live-object-test-shuffle-seed=1 \
// RUN:   -Rpass=cir-move-opt -emit-obj %s -o /dev/null 2>&1 | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -O2 -fclangir-move-opt \
// RUN:   -mllvm -cir-move-opt-require-equivalence=false \
// RUN:   -mllvm -cir-live-object-precise-region-exits \
// RUN:   -mllvm -cir-live-object-test-shuffle-seed=2 \
// RUN:   -Rpass=cir-move-opt -emit-obj %s -o /dev/null 2>&1 | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -O2 -fclangir-move-opt \
// RUN:   -mllvm -cir-move-opt-require-equivalence=false \
// RUN:   -mllvm -cir-live-object-precise-region-exits \
// RUN:   -mllvm -cir-live-object-test-shuffle-seed=3 \
// RUN:   -Rpass=cir-move-opt -emit-obj %s -o /dev/null 2>&1 | FileCheck %s

// The copy `(S)networkName` is the last use of `networkName`: nothing reads
// the parameter after it, on the normal path or on the exception path
// through the cleanup that destroys the elements already built. Leaving that
// cleanup used to read its scope's OUT set, which holds the scope's own
// entry, so the parameter looked live again; and whether that liveness
// arrived depended on the order the solver took its work items in, so the
// copy became a move under some orders and not under others. With precise
// region exits, it is a move under every order.

namespace std {
typedef decltype(sizeof(0)) size_t;
template <class E> class initializer_list {
  const E *b;
  size_t n;
  constexpr initializer_list(const E *p, size_t s) : b(p), n(s) {}

public:
  constexpr initializer_list() : b(nullptr), n(0) {}
};
} // namespace std

struct S {
  S(const char *);
  // Defined: a copy or move with no body here could keep its source's
  // address, and the source would escape.
  S(const S &o) : p(o.p) {}
  S(S &&o) noexcept : p(o.p) { o.p = nullptr; }
  ~S();
  char *p;
};
struct P {
  P(const char *, const S &);
  P(const char *, S &&);
  ~P();
  S k, v;
};
void mark(std::initializer_list<P>);

// CHECK: remark: transformed copy into move
void f(S portType, S networkName) {
  mark({{"port_type", portType}, {"network_name", (S)networkName}});
}

S keep(S &&s) { return static_cast<S &&>(s); }

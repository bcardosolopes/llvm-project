// A global's dynamic initializer that builds a braced list of aggregates puts
// the element construction in a cir.cleanup.scope. Its cleanup destroys the
// members already built, through addresses that the scope's body computes.
// spillValuesEscapingCleanupScopes stores such addresses in a slot and reloads
// them in the cleanup, but it ran only for functions, so in a global's ctor
// region the cleanup named body values and the module failed verification
// ("operand #0 does not dominate this use").
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

namespace std {
template <class E> class initializer_list {
  const E *b;
  unsigned long n;
  constexpr initializer_list(const E *b, unsigned long n) : b(b), n(n) {}

public:
  constexpr initializer_list() noexcept : b(nullptr), n(0) {}
};
} // namespace std

struct S {
  S(const char *);
  ~S();
};
struct L {
  L(std::initializer_list<int>);
  ~L();
};
struct V {
  S key;
  L h;
};
struct Vec {
  Vec(std::initializer_list<V>);
  ~Vec();
};

// Unguarded: the initializer goes into the global's ctor region.
Vec kV = {V{"a", {1}}, V{"b", {2}}};

// Guarded, inside a function: spilled by the function.
void f() {
  static Vec guarded = {V{"c", {3}}, V{"d", {4}}};
}

// Guarded, in the ctor region: the guarded-init path.
template <class T> T inst = {V{"e", {5}}, V{"f", {6}}};
template Vec inst<Vec>;

// The unguarded global.
// CHECK-LABEL: cir.func internal private @__cxx_global_var_init()
// CHECK:         %[[SLOT0:.*]] = cir.alloca !cir.ptr<!rec_S>, !cir.ptr<!cir.ptr<!rec_S>>, ["tmp.cleanup.scope.res"]
// CHECK:         %[[SLOT1:.*]] = cir.alloca !cir.ptr<!rec_S>, !cir.ptr<!cir.ptr<!rec_S>>, ["tmp.cleanup.scope.res"]
// CHECK:         cir.cleanup.scope {
// CHECK:           cir.store align(8) %{{.*}}, %[[SLOT0]]
// CHECK:           cir.store align(8) %{{.*}}, %[[SLOT1]]
// CHECK:         } cleanup {
// CHECK:           %[[KEY1:.*]] = cir.load align(8) %[[SLOT1]]
// CHECK:           cir.call @_ZN1SD1Ev(%[[KEY1]])
// CHECK:           %[[KEY0:.*]] = cir.load align(8) %[[SLOT0]]
// CHECK:           cir.call @_ZN1SD1Ev(%[[KEY0]])

// The guarded initializer of a template instantiation.
// CHECK-LABEL: cir.func comdat internal private @__cxx_global_var_init.1()
// CHECK:         %[[SLOT0:.*]] = cir.alloca !cir.ptr<!rec_S>, !cir.ptr<!cir.ptr<!rec_S>>, ["tmp.cleanup.scope.res"]
// CHECK:         %[[SLOT1:.*]] = cir.alloca !cir.ptr<!rec_S>, !cir.ptr<!cir.ptr<!rec_S>>, ["tmp.cleanup.scope.res"]
// CHECK:         cir.cleanup.scope {
// CHECK:           cir.store align(8) %{{.*}}, %[[SLOT0]]
// CHECK:           cir.store align(8) %{{.*}}, %[[SLOT1]]
// CHECK:         } cleanup {
// CHECK:           %[[KEY1:.*]] = cir.load align(8) %[[SLOT1]]
// CHECK:           cir.call @_ZN1SD1Ev(%[[KEY1]])
// CHECK:           %[[KEY0:.*]] = cir.load align(8) %[[SLOT0]]
// CHECK:           cir.call @_ZN1SD1Ev(%[[KEY0]])

// A function-local static, which the function's own spill already covered.
// CHECK-LABEL: cir.func dso_local @_Z1fv()
// CHECK:         ["tmp.cleanup.scope.res"]
// CHECK:         cir.call @__cxa_guard_acquire

// A try in a statement expression in an initializer_list element keeps its
// handlers. The elements of a list use one shared cleanup scope whose calls
// unwind to its landing pad, and the try saw none of the calls in its body,
// so it dropped its handlers: the exception escaped, and at -O0 the program
// hung. Such a list now takes the per-call path, as a list inside a try does.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s

namespace std {
typedef decltype(sizeof(0)) size_t;
template <class E> class initializer_list {
  const E *b;
  size_t n;
  constexpr initializer_list(const E *b, size_t n) : b(b), n(n) {}

public:
  constexpr initializer_list() : b(nullptr), n(0) {}
  constexpr const E *begin() const { return b; }
  constexpr const E *end() const { return b + n; }
};
} // namespace std

struct H { int id; H(int i); ~H(); };
void thr();
void log();
int sum(std::initializer_list<H> l);

int f() {
  return sum({H(1), H(({
                int v = 5;
                try { thr(); } catch (long) { log(); }
                v;
              }))});
}

// The try sits in the source of an opaque value: the array of a structured
// binding.
int viaBinding() {
  int arr[2] = {5, 6};
  return sum({H(1), H(({
                auto [a, b] =
                    (({ try { thr(); } catch (long) { log(); } 0; }), arr);
                a;
              }))});
}

// The try sits in a default argument, and in an array filler: the default
// member initializer of a local class.
int viaDefaultArg() {
  struct K {
    static int get(int x = ({ try { thr(); } catch (long) { log(); } 5; })) {
      return x;
    }
  };
  return sum({H(1), H(K::get())});
}

int viaFiller() {
  struct B { int x = ({ try { thr(); } catch (long) { log(); } 5; }); };
  return sum({H(1), H(({ B arr[2] = {}; arr[0].x; }))});
}

// CHECK-LABEL: cir.func {{.*}}@_Z1fv(
// CHECK: cir.call exception @_Z3thrv()
// CHECK: } catch [type #cir.global_view<@_ZTIl>
// CHECK: cir.call exception @_Z3logv()

// CHECK-LABEL: cir.func {{.*}}@_Z10viaBindingv(
// CHECK: cir.call exception @_Z3thrv()
// CHECK: } catch [type #cir.global_view<@_ZTIl>
// CHECK: cir.call exception @_Z3logv()

// CHECK-LABEL: cir.func {{.*}}@_Z13viaDefaultArgv(
// CHECK: cir.call exception @_Z3thrv()
// CHECK: } catch [type #cir.global_view<@_ZTIl>
// CHECK: cir.call exception @_Z3logv()

// CHECK-LABEL: cir.func {{.*}}@_Z9viaFillerv(
// CHECK: cir.call exception @_Z3thrv()
// CHECK: } catch [type #cir.global_view<@_ZTIl>
// CHECK: cir.call exception @_Z3logv()

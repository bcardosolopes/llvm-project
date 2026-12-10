// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM

// An initializer_list array is built in one shared cir.cleanup.scope. In a
// noexcept function, an element that throws must terminate, as in classic
// CodeGen, and not let the exception leave the function: the shared scope sits
// in a synthetic catch-all try that terminates. As in classic CodeGen, the
// elements already built are not destroyed first.

namespace std {
typedef decltype(sizeof(0)) size_t;
template <class E> class initializer_list {
  const E *b;
  size_t n;
  constexpr initializer_list(const E *b, size_t n) : b(b), n(n) {}

public:
  constexpr initializer_list() : b(nullptr), n(0) {}
};
} // namespace std

struct T {
  T(int);
  ~T();
};
int may(int);
void use(std::initializer_list<T>);

void nx(int k) noexcept { use({T(1), T(may(k)), T(3)}); }

void plain(int k) { use({T(1), T(may(k)), T(3)}); }

// CIR-LABEL: cir.func {{.*}}@_Z2nxi(
// CIR:         cir.try synthetic {
// CIR-NEXT:      cir.cleanup.scope {
// CIR:             cir.call exception @_ZN1TC1Ei(
// CIR:           } cleanup {
// CIR-NEXT:        cir.yield
// CIR-NEXT:      }
// CIR-NEXT:      cir.yield
// CIR-NEXT:    } catch all {
// CIR:           cir.call @_ZSt9terminatev()

// CIR-LABEL: cir.func {{.*}}@_Z5plaini(
// CIR-NOT:     cir.try synthetic {
// CIR:         cir.cleanup.scope {
// CIR:         } cleanup {
// CIR:           cir.call @_ZN1TD1Ev(

// LLVM-LABEL: define {{.*}}@_Z2nxi(
// LLVM:         landingpad
// LLVM-NEXT:      cleanup
// LLVM-NEXT:      catch ptr null
// LLVM:         call void @__clang_call_terminate(

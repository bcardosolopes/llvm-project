// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android21 -fclangir \
// RUN:   -emit-llvm %s -o - -mllvm -skip-local-dtor-vptr-resets | FileCheck %s

// A translation unit that imports a module can name a local class that a
// function of the module returns, and derive from it. So with
// -skip-local-dtor-vptr-resets a module unit still emits the vtable pointer
// resets of every destructor, under ClangIR too, also one emitted in the
// global module fragment before the module declaration.

module;

struct FragmentBase {
  virtual ~FragmentBase();
  virtual void f();
};
namespace {
struct InFragment : FragmentBase {
  __attribute__((used)) ~InFragment() override;
};
InFragment::~InFragment() { f(); }
} // namespace

export module M;

export struct Base {
  virtual ~Base();
  virtual void f();
};

export auto make() {
  struct Local : Base {
    ~Local() override { f(); }
  };
  return Local{};
}

namespace {
struct Anon : Base {
  ~Anon() override;
};
Anon::~Anon() { f(); }
} // namespace

export void useAnon() { Anon A; }

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_110InFragmentD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_110InFragmentE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_14AnonD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_14AnonE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZZW1M4makevEN5LocalD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVZW1M4makevE5Local
// CHECK:         ret void

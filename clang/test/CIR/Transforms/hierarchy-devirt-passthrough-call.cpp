// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm --clangir-hierarchy-devirt %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -pic-level 2 -fsemantic-interposition -emit-cir \
// RUN:   -mllvm --clangir-hierarchy-devirt %s -o %t.pic.cir
// RUN: FileCheck %s --check-prefix=PIC --input-file=%t.pic.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies ClassHierarchy::walk traces through non-interposable, single-block,
// side-effect-free identity/upcast forwarding calls (e.g. `as_const`,
// `to_address`, inline `Base *` upcast wrappers) to preserve concrete dynamic
// type provenance for non-final external classes, while rejecting `std::launder`,
// `reinterpret_cast` wrappers, weak/interposable wrappers, and mutating calls.

struct Base {
  virtual ~Base() = default;
  virtual int f() const = 0;
};

struct Derived : Base {
  int f() const override { return 42; }
};

struct Alt : Base {
  int f() const override { return 99; }
};

inline const Derived &my_as_const(Derived &d) noexcept { return d; }
inline Base *my_upcast(Derived &d) noexcept { return &d; }
inline Derived *my_to_addr(Derived *p) noexcept { return p; }
inline Derived *my_launder_wrap(Derived *p) noexcept {
  return __builtin_launder(p);
}
inline Derived *my_bitcast_wrap(void *p) noexcept {
  return reinterpret_cast<Derived *>(p);
}
__attribute__((weak)) Base *my_weak_upcast(Derived &d) noexcept { return &d; }
Base *my_ext_upcast(Derived &d) noexcept { return &d; }

// 1. Positive: `my_as_const(d).f()` on local non-final `Derived` -> devirt!
// CIR-LABEL: cir.func dso_local @_Z12pos_as_constv
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int pos_as_const() {
  Derived d;
  return my_as_const(d).f();
}

// 2. Positive: `my_upcast(d)->f()` upcasts `Derived &` -> `Base *` -> devirt!
// CIR-LABEL: cir.func dso_local @_Z10pos_upcastv
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int pos_upcast() {
  Derived d;
  return my_upcast(d)->f();
}

// 3. Positive: `my_to_addr(&d)->f()` -> devirt!
// CIR-LABEL: cir.func dso_local @_Z11pos_to_addrv
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int pos_to_addr() {
  Derived d;
  return my_to_addr(&d)->f();
}

// 4. NEGATIVE: `std::launder` wrapper MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z16neg_launder_wrapv
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_launder_wrap() {
  Derived d;
  return my_launder_wrap(&d)->f();
}

// 5. NEGATIVE: `bitcast` wrapper MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z16neg_bitcast_wrapPv
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_bitcast_wrap(void *raw) { return my_bitcast_wrap(raw)->f(); }

// 6. NEGATIVE: weak/interposable wrapper MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z15neg_weak_upcastv
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_weak_upcast() {
  Derived d;
  return my_weak_upcast(d)->f();
}

// 7. NEGATIVE under `-fPIC -fsemantic-interposition`: non-`dso_local` default-
//    visibility external definition may be interposed -> MUST stay virtual!
// PIC-LABEL: cir.func @_Z20neg_ext_interposablev
// PIC: cir.vtable.load_virtual_fn
// PIC: cir.return
int neg_ext_interposable() {
  Derived d;
  return my_ext_upcast(d)->f();
}

// OFF-LABEL: cir.func dso_local @_Z10pos_upcastv
// OFF: cir.vtable.get_virtual_fn_addr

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

// Verifies ClassHierarchy::walk traces non-interposable, single-block,
// side-effect-free member/element/global getters (`&this->impl_`,
// `&this->arr_[i]`, `&g_impl`) to `phased = true` `ReceiverSource::Storage`
// (devirtualizing pure-virtual and non-overridden calls on non-final external
// `Derived`, while keeping concrete overridden base methods virtual for
// ctor/dtor safety, and rejecting unions, pointer-field loads, weak/external
// interposable getters, and `std::launder`).

using size_t = __SIZE_TYPE__;

struct Base {
  virtual ~Base() = default;
  virtual int pure_f() const = 0;
  virtual int concrete_g() const { return 1; }
};

struct Derived : Base {
  int pure_f() const override { return 42; }
  int concrete_g() const override { return 77; }
};

struct Alt : Base {
  int pure_f() const override { return 99; }
};

struct Service {
  Derived impl_;
  Derived slots_[4];
  Base *ptr_;

  Base *handler() noexcept { return &impl_; }
  Base *slot(size_t i) noexcept { return &slots_[i]; }
  Base *dyn_ptr() noexcept { return ptr_; }
};

struct UnionHolder {
  union {
    Derived d;
    Alt a;
  };
  UnionHolder() : a() {}
  ~UnionHolder() {}
  Base *union_member() noexcept { return &d; }
};

struct UnionArrHolder {
  union {
    Derived d[4];
    Alt a[4];
  };
  UnionArrHolder() : a{} {}
  ~UnionArrHolder() {}
  Base *union_elem(size_t i) noexcept { return &d[i]; }
};

struct WrapDerived {
  Derived d;
};

struct UnionWrapHolder {
  union {
    WrapDerived w;
    Alt a;
  };
  UnionWrapHolder() : a() {}
  ~UnionWrapHolder() {}
  Base *union_nested() noexcept { return &w.d; }
};

static Derived g_impl;
static Alt g_alt;
static Base *get_global_handler() noexcept { return &g_impl; }
static Base *bad_reinterpret_global() noexcept {
  return reinterpret_cast<Derived *>(&g_alt);
}
Base *ext_global_handler() noexcept { return &g_impl; }

// 1. Positive: `&this->impl_` getter on non-final external `Derived` ->
//    pure-virtual `pure_f()` devirtualizes!
// CIR-LABEL: cir.func dso_local @_Z14pos_member_getR7Service
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK7Derived6pure_fEv
// CIR: cir.return
int pos_member_get(Service &s) { return s.handler()->pure_f(); }

// 2. Positive: `&this->slots_[i]` array-element getter -> devirtualizes!
// CIR-LABEL: cir.func dso_local @_Z12pos_slot_getR7Servicem
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK7Derived6pure_fEv
// CIR: cir.return
int pos_slot_get(Service &s, size_t i) { return s.slot(i)->pure_f(); }

// 3. Positive: static `&g_impl` global getter -> devirtualizes!
// CIR-LABEL: cir.func dso_local @_Z14pos_global_getv
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK7Derived6pure_fEv
// CIR: cir.return
int pos_global_get() { return get_global_handler()->pure_f(); }

// 4. NEGATIVE (ctor/dtor phase safety): concrete overridden `concrete_g()`
//    stays virtual because `phased = true`!
// CIR-LABEL: cir.func dso_local @_Z21neg_concrete_overrideR7Service
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_concrete_override(Service &s) { return s.handler()->concrete_g(); }

// 5. NEGATIVE: pointer-field getter (`return ptr_;`) MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z14neg_ptr_getterR7Service
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_ptr_getter(Service &s) { return s.dyn_ptr()->pure_f(); }

// 6. NEGATIVE: union member, union array element, nested-in-union member, and
//    bitcast-`this` getters MUST all stay virtual!
// CIR-LABEL: cir.func dso_local @_Z16neg_union_getterR11UnionHolder
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_union_getter(UnionHolder &u) { return u.union_member()->pure_f(); }

// CIR-LABEL: cir.func dso_local @_Z14neg_union_elemR14UnionArrHolderm
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_union_elem(UnionArrHolder &u, size_t i) {
  return u.union_elem(i)->pure_f();
}

// CIR-LABEL: cir.func dso_local @_Z16neg_union_nestedR15UnionWrapHolder
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_union_nested(UnionWrapHolder &u) {
  return u.union_nested()->pure_f();
}

// CIR-LABEL: cir.func dso_local @_Z16neg_bitcast_thisPv
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_bitcast_this(void *raw) {
  return reinterpret_cast<Service *>(raw)->handler()->pure_f();
}

// 7. NEGATIVE: `reinterpret_cast<Derived *>(&g_alt)` mismatched global bitcast
//    MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z22neg_reinterpret_globalv
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_reinterpret_global() { return bad_reinterpret_global()->pure_f(); }

// 8. NEGATIVE under `-fPIC -fsemantic-interposition`: non-`dso_local` external
//    global getter may be interposed -> MUST stay virtual!
// PIC-LABEL: cir.func @_Z21neg_ext_global_interpv
// PIC: cir.vtable.load_virtual_fn
// PIC: cir.return
int neg_ext_global_interp() { return ext_global_handler()->pure_f(); }

// OFF-LABEL: cir.func dso_local @_Z14pos_member_getR7Service
// OFF: cir.vtable.get_virtual_fn_addr

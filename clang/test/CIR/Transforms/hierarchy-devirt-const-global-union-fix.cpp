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

// Verifies:
// 1. Direct `GetMemberOp` / `GetElementOp` on union members, union arrays,
//    nested-in-union members, and `bitcast`-rooted bases MUST stay virtual
//    (fixes pre-existing enclosing-union miscompile in `ClassHierarchy::walk`).
// 2. Non-interposable `constant` pointer globals and `constant` pointer tables
//    (`static const Base *const tbl[] = { &g1, &g2 }`) devirtualize on
//    constant index, homogeneous runtime index, and shared inherited methods,
//    while mutable pointer globals, heterogeneous runtime-indexed tables, and
//    interposable external `const` globals under `-fPIC -fsemantic-interposition`
//    stay virtual.

using size_t = __SIZE_TYPE__;

struct Base {
  virtual ~Base() = default;
  virtual int pure_f() const = 0;
  virtual int shared_f() const = 0;
  virtual int concrete_f() const { return 1; }
};
struct Derived : Base {
  int v = 42;
  int pure_f() const override { return v; }
  int shared_f() const override { return v; }
  int concrete_f() const override { return v; }
};
struct Alt : Base {
  int v = 99;
  int pure_f() const override { return v; }
  int shared_f() const override { return v; }
};
struct Mid : Base {
  int shared_f() const override { return 77; }
};
struct Leaf1 : Mid {
  int pure_f() const override { return 11; }
};
struct Leaf2 : Mid {
  int pure_f() const override { return 22; }
};

struct UnionDirect {
  union {
    Derived d;
    Alt a;
  };
  UnionDirect() : a() {}
  ~UnionDirect() {}
};
struct UnionArr {
  union {
    Derived d[4];
    Alt a[4];
  };
  UnionArr() : a{} {}
  ~UnionArr() {}
};
struct Wrap {
  Derived d;
};
struct UnionWrap {
  union {
    Wrap w;
    Alt a;
  };
  UnionWrap() : a() {}
  ~UnionWrap() {}
};
struct Service {
  Derived impl_;
};

static Derived g_d1;
static Derived g_d2;
static Alt g_alt;
static Leaf1 g_l1;
static Leaf2 g_l2;

static Base *const g_const_ptr = &g_d1;
static Base *const g_same_tbl[2] = {&g_d1, &g_d2};
static Base *const g_mixed_tbl[2] = {&g_d1, &g_alt};
static Base *const g_shared_tbl[2] = {&g_l1, &g_l2};
static Base *g_mut_ptr = &g_d1;
extern Base *const g_ext_tbl[2] = {&g_d1, &g_d2};

// 1. Positive: constant pointer global + homogeneous table + constant index of
//    heterogeneous table + shared inherited method on runtime-indexed table!
// CIR-LABEL: cir.func dso_local @_Z21pos_const_global_tblsj
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: @_ZNK7Derived6pure_fEv
// CIR: @_ZNK7Derived6pure_fEv
// CIR: @_ZNK3Alt6pure_fEv
// CIR: @_ZNK3Mid8shared_fEv
// CIR: cir.return
int pos_const_global_tbls(unsigned i) {
  return g_const_ptr->pure_f() + g_same_tbl[i & 1]->pure_f() +
         g_mixed_tbl[1]->pure_f() + g_shared_tbl[i & 1]->shared_f();
}

// 2. NEGATIVE: direct union member, union array element, nested-in-union
//    member, and `bitcast`-rooted member through `Base *` MUST all stay virtual!
// CIR-LABEL: cir.func dso_local @_Z16neg_direct_unionR11UnionDirect
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_direct_union(UnionDirect &u) {
  Base *b = &u.d;
  return b->pure_f();
}

// CIR-LABEL: cir.func dso_local @_Z20neg_direct_union_arrR8UnionArrm
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_direct_union_arr(UnionArr &u, size_t i) {
  Base *b = &u.d[i];
  return b->pure_f();
}

// CIR-LABEL: cir.func dso_local @_Z21neg_direct_union_wrapR9UnionWrap
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_direct_union_wrap(UnionWrap &u) {
  Base *b = &u.w.d;
  return b->pure_f();
}

// CIR-LABEL: cir.func dso_local @_Z21neg_direct_bitcast_mbPv
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_direct_bitcast_mb(void *raw) {
  Base *b = &reinterpret_cast<Service *>(raw)->impl_;
  return b->pure_f();
}

namespace std {
template <class T> T *launder(T *p) noexcept { return __builtin_launder(p); }
} // namespace std

// CIR-LABEL: cir.func dso_local @_Z19neg_builtin_launderP7Service
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_builtin_launder(Service *p) {
  Base *b = &__builtin_launder(p)->impl_;
  return b->pure_f();
}

// CIR-LABEL: cir.func dso_local @_Z15neg_std_launderP7Service
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_std_launder(Service *p) {
  Base *b = &std::launder(p)->impl_;
  return b->pure_f();
}

// CIR-LABEL: cir.func dso_local @_Z19neg_two_store_unionR9UnionWrapR4Wrapb
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_two_store_union(UnionWrap &u, Wrap &clean, bool pick_u) {
  Wrap *p = &clean;
  if (pick_u)
    p = &u.w;
  Base *b = &p->d;
  return b->pure_f();
}

// CIR-LABEL: cir.func dso_local @_Z17neg_ternary_unionR9UnionWrapR4Wrapb
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_ternary_union(UnionWrap &u, Wrap &clean, bool pick_u) {
  Wrap *p = pick_u ? &u.w : &clean;
  Base *b = &p->d;
  return b->pure_f();
}

// CIR-LABEL: cir.func dso_local @_Z21neg_two_store_bitcastPvR7Serviceb
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_two_store_bitcast(void *raw, Service &clean, bool pick_raw) {
  Service *p = &clean;
  if (pick_raw)
    p = reinterpret_cast<Service *>(raw);
  Base *b = &p->impl_;
  return b->pure_f();
}

// 3. NEGATIVE: heterogeneous runtime index + mutable pointer global stay virtual!
// CIR-LABEL: cir.func dso_local @_Z19neg_mixed_tbl_rtidxj
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_mixed_tbl_rtidx(unsigned i) { return g_mixed_tbl[i & 1]->pure_f(); }

// CIR-LABEL: cir.func dso_local @_Z11neg_mut_ptrv
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_mut_ptr() { return g_mut_ptr->pure_f(); }

// Concrete overridden method through phased global pointer MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z18neg_phased_concretv
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_phased_concret() { return g_const_ptr->concrete_f(); }

// 4. NEGATIVE under `-fPIC -fsemantic-interposition`: external non-dso_local
//    const pointer table may be interposed -> MUST stay virtual!
// PIC-LABEL: cir.func @_Z17neg_ext_const_tblj
// PIC: cir.vtable.load_virtual_fn
// PIC: cir.return
int neg_ext_const_tbl(unsigned i) { return g_ext_tbl[i & 1]->pure_f(); }

// OFF-LABEL: cir.func dso_local @_Z21pos_const_global_tblsj
// OFF: cir.vtable.get_virtual_fn_addr

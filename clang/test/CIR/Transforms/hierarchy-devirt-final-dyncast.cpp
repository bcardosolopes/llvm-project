// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-class-hierarchy -mllvm -clangir-hierarchy-devirt \
// RUN:   %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies -O2 devirtualization of external-linkage `final` classes through:
// 1. `dynamic_cast<FinalImpl *>(Base *)` (LoweringPrepare vtable-guard fast path
//    + null-guarded outer `cir.ternary`).
// 2. `dynamic_cast<FinalImpl &>(Base &)` (LoweringPrepare vtable-guard `cir.if`
//    with `__cxa_bad_cast()` + `cir.unreachable`).
// 3. Cross-hierarchy `dynamic_cast<FinalMI *>(Base2 *)` (null-guarded
//    `cir.ternary` around `__dynamic_cast`).
// 4. Null-guarded `cond ? &finalObj : nullptr`.
// 5. Negatives: unguarded `reinterpret_cast<Base *>(p)` and always-null
//    pointer MUST stay virtual.

struct Base {
  virtual int compute(int x) const;
  virtual ~Base();
};

struct Base2 {
  virtual int second(int x) const;
  virtual ~Base2();
};

struct FinalImpl final : Base {
  int compute(int x) const override;
};

struct FinalMI final : Base, Base2 {
  int compute(int x) const override;
  int second(int x) const override;
};

// 1. -O2 `dynamic_cast<FinalImpl *>(Base *)` -> devirtualized to FinalImpl::compute.
// CIR-LABEL: cir.func dso_local @_Z11via_dyn_ptrP4Basei
// CIR: cir.get_global @_ZNK9FinalImpl7computeEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int via_dyn_ptr(Base *p, int x) {
  if (auto *d = dynamic_cast<FinalImpl *>(p)) {
    Base *b = d;
    return b->compute(x);
  }
  return -1;
}

// 2. -O2 `dynamic_cast<FinalImpl &>(Base &)` -> devirtualized to FinalImpl::compute.
// CIR-LABEL: cir.func dso_local @_Z11via_dyn_refR4Basei
// CIR: cir.get_global @_ZNK9FinalImpl7computeEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int via_dyn_ref(Base &r, int x) {
  FinalImpl &d = dynamic_cast<FinalImpl &>(r);
  Base &b = d;
  return b.compute(x);
}

// 3. -O2 `dynamic_cast<FinalMI *>(Base2 *)` -> `__dynamic_cast` under null ternary.
// CIR-LABEL: cir.func dso_local @_Z12mi_dyn_crossP5Base2i
// CIR: cir.get_global @_ZNK7FinalMI7computeEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int mi_dyn_cross(Base2 *p, int x) {
  if (auto *d = dynamic_cast<FinalMI *>(p)) {
    Base *b = d;
    return b->compute(x);
  }
  return -1;
}

// 4. Null-arm ternary `cond ? d : nullptr` -> devirtualized to FinalImpl::compute.
// CIR-LABEL: cir.func dso_local @_Z13ternary_or_idbP9FinalImpli
// CIR: cir.get_global @_ZNK9FinalImpl7computeEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int ternary_or_id(bool cond, FinalImpl *d, int x) {
  Base *b = cond ? static_cast<Base *>(d) : nullptr;
  return b ? b->compute(x) : 0;
}

// 5a. NEGATIVE: `reinterpret_cast<Base *>(d)` MUST stay virtual.
// CIR-LABEL: cir.func dso_local @_Z14neg_rcast_onlyP9FinalImpli
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_rcast_only(FinalImpl *d, int x) {
  auto *b = reinterpret_cast<Base *>(d);
  return b->compute(x);
}

// 5b. NEGATIVE: `cond ? nullptr : nullptr` MUST NOT invent a target.
// CIR-LABEL: cir.func dso_local @_Z12neg_all_nullbi
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_all_null(bool cond, int x) {
  Base *b = cond ? static_cast<Base *>(nullptr) : nullptr;
  return b->compute(x);
}

// OFF-LABEL: cir.func dso_local @_Z11via_dyn_ptrP4Basei
// OFF-NOT: cir.get_global @_ZNK9FinalImpl7computeEi

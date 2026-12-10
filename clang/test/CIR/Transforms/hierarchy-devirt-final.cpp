// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir -mllvm -clangir-class-hierarchy \
// RUN:   %s -o %t.cir
// RUN: cir-opt %t.cir -cir-hierarchy-devirt="remarks=true" -o %t.devirt.cir \
// RUN:   2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.devirt.cir
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies HierarchyDevirt devirtualizes external-linkage `final` classes:
// 1. `this` of an external `final` class method passed through a base pointer/
//    internal helper.
// 2. Typed reference/pointer parameter to an external `final` class passed
//    through a base pointer (`BaseClassAddrOp`), `static_cast<Final *>`, and
//    `dynamic_cast<Final *>`.
// 3. Negatives: `reinterpret_cast<Base *>(final_ptr)` (crosses `bitcast`),
//    constructor/destructor of a `final` class overriding a base method
//    (`phased = true`), a non-final external class, and a `final` class with a
//    virtual base all remain virtual.

struct Base {
  virtual int compute(int x) const { return x; }
  virtual ~Base() = default;
};

struct FinalImpl final : Base {
  int compute(int x) const override;
  int run_this(int x) const;
  FinalImpl();
};

struct NonFinal : Base {
  int compute(int x) const override;
  int run_this(int x) const;
};

struct VBase {
  virtual int vf(int x) const { return x; }
  virtual ~VBase() = default;
};
struct VFinal final : virtual VBase {
  int vf(int x) const override;
};

// 1. Internal helper called only with FinalImpl (`*this` and `const FinalImpl &`):
//    devirtualized to FinalImpl::compute!
// REMARK-DAG: [[@LINE+6]]:10: remark: hierarchy devirtualization: devirt_callers
// CIR-LABEL: cir.func {{.*}}@_ZL13dispatch_onlyRK4Basei
// CIR: cir.get_global @_ZNK9FinalImpl7computeEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
static int dispatch_only(const Base &b, int x) {
  return b.compute(x);
}

int FinalImpl::run_this(int x) const {
  return dispatch_only(*this, x);
}

int call_final_ref(const FinalImpl &d, int x) {
  return dispatch_only(d, x);
}

// 2. Direct upcast from `const FinalImpl &` / `static_cast` / `dynamic_cast`
//    to `Base *`: devirtualized via `devirt_sealed`!
// REMARK-DAG: [[@LINE+7]]:10: remark: hierarchy devirtualization: devirt_sealed
// CIR-LABEL: cir.func {{.*}}@_Z16direct_final_refRK9FinalImpli
// CIR: cir.get_global @_ZNK9FinalImpl7computeEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int direct_final_ref(const FinalImpl &d, int x) {
  const Base *b = &d;
  return b->compute(x);
}

// REMARK-DAG: [[@LINE+8]]:10: remark: hierarchy devirtualization: devirt_sealed
// CIR-LABEL: cir.func {{.*}}@_Z16via_static_cast_P4Basei
// CIR: cir.get_global @_ZNK9FinalImpl7computeEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int via_static_cast_(Base *p, int x) {
  auto *d = static_cast<FinalImpl *>(p);
  Base *b = d;
  return b->compute(x);
}

// REMARK-DAG: [[@LINE+8]]:12: remark: hierarchy devirtualization: devirt_sealed
// CIR-LABEL: cir.func {{.*}}@_Z17via_dynamic_cast_P4Basei
// CIR: cir.get_global @_ZNK9FinalImpl7computeEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int via_dynamic_cast_(Base *p, int x) {
  if (auto *d = dynamic_cast<FinalImpl *>(p)) {
    Base *b = d;
    return b->compute(x);
  }
  return -1;
}

// 3a. NEGATIVE: `reinterpret_cast<const Base *>(d)` crosses `bitcast` -> MUST
//     stay virtual (`kept_external`)!
// REMARK-DAG: [[@LINE+6]]:10: remark: hierarchy devirtualization: kept_external
// CIR-LABEL: cir.func {{.*}}@_Z15neg_bitcast_refP9FinalImpli
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_bitcast_ref(FinalImpl *d, int x) {
  auto *b = reinterpret_cast<Base *>(d);
  return b->compute(x);
}

// 3b. NEGATIVE: Constructor of `FinalImpl` calling virtual via base helper ->
//     `phased = true` includes both Base::compute and FinalImpl::compute ->
//     MUST stay virtual (`kept_multi`)!
// REMARK-DAG: [[@LINE+5]]:10: remark: hierarchy devirtualization: kept_multi
// CIR-LABEL: cir.func {{.*}}@_ZL13dispatch_ctorRK4Basei
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
static int dispatch_ctor(const Base &b, int x) {
  return b.compute(x);
}
FinalImpl::FinalImpl() {
  (void)dispatch_ctor(*this, 1);
}

// 3c. NEGATIVE: Non-final external class `this` MUST stay virtual (`kept_external`).
// REMARK-DAG: [[@LINE+5]]:10: remark: hierarchy devirtualization: kept_external
// CIR-LABEL: cir.func {{.*}}@_ZL17dispatch_nonfinalRK4Basei
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
static int dispatch_nonfinal(const Base &b, int x) {
  return b.compute(x);
}
int NonFinal::run_this(int x) const {
  return dispatch_nonfinal(*this, x);
}

// 3d. NEGATIVE: Final class with virtual base MUST stay virtual (`kept_ambiguous`).
// REMARK-DAG: [[@LINE+6]]:10: remark: hierarchy devirtualization: kept_ambiguous
// CIR-LABEL: cir.func {{.*}}@_Z13neg_vbase_refRK6VFinali
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_vbase_ref(const VFinal &d, int x) {
  const VBase *b = &d;
  return b->vf(x);
}

// OFF-LABEL: cir.func {{.*}}@_Z16direct_final_refRK9FinalImpli
// OFF-NOT: cir.get_global @_ZNK9FinalImpl7computeEi

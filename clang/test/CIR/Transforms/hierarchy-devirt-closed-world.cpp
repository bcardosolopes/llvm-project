// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir -mllvm -clangir-class-hierarchy \
// RUN:   %s -o %t.cir
// RUN: cir-opt %t.cir -cir-hierarchy-devirt="closed-world=true remarks=true" \
// RUN:   -o %t.closed.cir 2>&1 | FileCheck %s --check-prefix=CREMARK
// RUN: FileCheck %s --check-prefix=CLOSED --input-file=%t.closed.cir
// RUN: cir-opt %t.cir -cir-hierarchy-devirt="remarks=true" \
// RUN:   -o %t.open.cir 2>&1 | FileCheck %s --check-prefix=OREMARK
// RUN: FileCheck %s --check-prefix=OPEN --input-file=%t.open.cir
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions \
// RUN:   -fcxx-exceptions -pic-level 2 -fexperimental-relative-c++-abi-vtables \
// RUN:   -fclangir -emit-cir -mllvm -clangir-class-hierarchy \
// RUN:   %s -o %t.rel.cir
// RUN: cir-opt %t.rel.cir -cir-hierarchy-devirt="closed-world=true remarks=true" \
// RUN:   -o %t.rel.closed.cir 2>&1 | FileCheck %s --check-prefix=CREMARK
// RUN: FileCheck %s --check-prefix=CLOSED --input-file=%t.rel.closed.cir
//
// Verifies opt-in `-cir-hierarchy-devirt="closed-world=true"` (off by default):
// 1. Abstract external `Iface` with a single concrete subclass `OnlyImpl`
//    devirtualizes `Iface::work` under `closed-world=true` and stays virtual
//    by default.
// 2. Concrete external `BaseNoOverride` whose subclass does not override `id`
//    devirtualizes `BaseNoOverride::id` under `closed-world=true`.
// 3. `this->run()` inside non-final `Mid` (sibling `Other` overrides `run` on
//    `Root`, but `Mid` and `Leaf` both use `Mid::run`) devirtualizes via
//    `devirt_this` under `closed-world=true` while `Root::run` stays multi.
// 4. Negatives: external `MultiBase` with an out-of-line external `ExtB` (never
//    constructed in this TU) stays virtual (`kept_multi`, never filtered out by
//    `mayBeInstalled`); virtual base stays `kept_ambiguous`; default
//    `closed-world=false` leaves all external non-final classes virtual.

struct Iface {
  virtual int work(int x) const = 0;
  virtual ~Iface() = default;
};

struct OnlyImpl : Iface {
  int work(int x) const override { return x + 7; }
};

struct BaseNoOverride {
  virtual int id() const { return 42; }
  virtual ~BaseNoOverride() = default;
};

struct ChildNoOverride : BaseNoOverride {
  int extra = 1;
};

struct Root {
  virtual int run(int x) const { return x; }
  virtual ~Root() = default;
};
struct Other : Root {
  int run(int x) const override { return x * 2; }
};
struct Mid : Root {
  int run(int x) const override { return x + 10; }
  int call_self(int x) const;
};
struct Leaf : Mid {};

struct MultiBase {
  virtual int val() const { return 1; }
  virtual ~MultiBase() = default;
};
struct ExtA : MultiBase {
  int val() const override { return 2; }
};
struct ExtB : MultiBase {
  ExtB(); // Constructed out-of-line: must NOT be dropped by mayBeInstalled!
  int val() const override;
};
// Out-of-line key function emits an exported `cir.alias external @_ZTV4ExtB`
// aliasing `internal @_ZTV4ExtB.local` under relative vtables.
int ExtB::val() const { return 3; }

struct VBase {
  virtual int vf() const { return 1; }
  virtual ~VBase() = default;
};
struct VDerived : virtual VBase {
  int vf() const override { return 2; }
};

// Keep class infos live.
OnlyImpl make_only() { return OnlyImpl{}; }
ChildNoOverride make_child() { return ChildNoOverride{}; }
Other make_other() { return Other{}; }
Leaf make_leaf() { return Leaf{}; }
ExtA make_exta() { return ExtA{}; }
int force_extb(ExtB *p) { return p->val(); }
VDerived make_vderived() { return VDerived{}; }

// 1. Abstract external `Iface` + single concrete `OnlyImpl`: devirtualized
//    under `closed-world=true`, kept virtual by default.
// CREMARK-DAG: [[@LINE+9]]:10: remark: hierarchy devirtualization: devirt_sealed
// OREMARK-DAG: [[@LINE+8]]:10: remark: hierarchy devirtualization: kept_external
// CLOSED-LABEL: cir.func {{.*}}@_Z10call_ifacePK5Ifacei
// CLOSED: cir.get_global @_ZNK8OnlyImpl4workEi
// CLOSED-NOT: cir.vtable.load_virtual_fn
// CLOSED: cir.return
// OPEN-LABEL: cir.func {{.*}}@_Z10call_ifacePK5Ifacei
// OPEN: cir.vtable.load_virtual_fn
int call_iface(const Iface *p, int x) {
  return p->work(x);
}

// 2. Concrete external `BaseNoOverride` + non-overriding `ChildNoOverride`:
//    both share `BaseNoOverride::id`.
// CREMARK-DAG: [[@LINE+9]]:10: remark: hierarchy devirtualization: devirt_sealed
// OREMARK-DAG: [[@LINE+8]]:10: remark: hierarchy devirtualization: kept_external
// CLOSED-LABEL: cir.func {{.*}}@_Z11call_no_ovrPK14BaseNoOverride
// CLOSED: cir.get_global @_ZNK14BaseNoOverride2idEv
// CLOSED-NOT: cir.vtable.load_virtual_fn
// CLOSED: cir.return
// OPEN-LABEL: cir.func {{.*}}@_Z11call_no_ovrPK14BaseNoOverride
// OPEN: cir.vtable.load_virtual_fn
int call_no_ovr(const BaseNoOverride *p) {
  return p->id();
}

// 3. `this->run(x)` inside `Mid::call_self`: `Mid` and `Leaf` both map to
//    `Mid::run`, so `closed-world=true` devirtualizes via `devirt_this` even
//    though sibling `Other` overrides `Root::run`.
// CREMARK-DAG: [[@LINE+9]]:10: remark: hierarchy devirtualization: devirt_this
// OREMARK-DAG: [[@LINE+8]]:10: remark: hierarchy devirtualization: kept_external
// CLOSED-LABEL: cir.func {{.*}}@_ZNK3Mid9call_selfEi
// CLOSED: cir.get_global @_ZNK3Mid3runEi
// CLOSED-NOT: cir.vtable.load_virtual_fn
// CLOSED: cir.return
// OPEN-LABEL: cir.func {{.*}}@_ZNK3Mid9call_selfEi
// OPEN: cir.vtable.load_virtual_fn
int Mid::call_self(int x) const {
  return run(x);
}

// 4. Negative: `Root` has `Root::run`, `Other::run`, `Mid::run` -> kept_multi.
// CREMARK-DAG: [[@LINE+5]]:10: remark: hierarchy devirtualization: kept_multi
// CLOSED-LABEL: cir.func {{.*}}@_Z9call_rootPK4Rooti
// CLOSED: cir.vtable.load_virtual_fn
// CLOSED: cir.return
int call_root(const Root *p, int x) {
  return p->run(x);
}

// 5. Negative: external `ExtB` has out-of-line ctor (not constructed in this
//    module) -> MUST stay in candidate set (`kept_multi`), never dropped by
//    `mayBeInstalled`!
// CREMARK-DAG: [[@LINE+5]]:10: remark: hierarchy devirtualization: kept_multi
// CLOSED-LABEL: cir.func {{.*}}@_Z10call_multiPK9MultiBase
// CLOSED: cir.vtable.load_virtual_fn
// CLOSED: cir.return
int call_multi(const MultiBase *p) {
  return p->val();
}

// 6. Negative: virtual base stays `kept_ambiguous` even under closed-world.
// CREMARK-DAG: [[@LINE+5]]:10: remark: hierarchy devirtualization: kept_ambiguous
// CLOSED-LABEL: cir.func {{.*}}@_Z10call_vbasePK5VBase
// CLOSED: cir.vtable.load_virtual_fn
// CLOSED: cir.return
int call_vbase(const VBase *p) {
  return p->vf();
}

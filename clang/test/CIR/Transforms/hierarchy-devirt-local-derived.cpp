// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm --clangir-hierarchy-devirt %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies ClassHierarchy::walk seeds closed-world `local` (internal-linkage)
// polymorphic classes from parameters, memory loads, calls, `static_cast`, and
// `dynamic_cast` when calling through an external base interface, while keeping
// calls virtual when:
// - a local subclass overrides the method (`KeptMulti`),
// - an external base has a concrete overridden method and `phased = true`
//   protects base construction/destruction phases,
// - the pointer crossed a `bitcast` (`reinterpret_cast`) or `std::launder`, or
// - the class has external non-final linkage.

struct Base {
  virtual ~Base() = default;
  virtual int eval() const = 0;
  virtual int phased_fn() const { return 1; }
};

struct ExtDerived : Base {
  int eval() const override { return 99; }
};

namespace {
struct LocalLeaf : Base {
  int eval() const override { return 42; }
  int phased_fn() const override { return 2; }
};

struct LocalWithSub : Base {
  int eval() const override { return 10; }
};
struct LocalSub : LocalWithSub {
  int eval() const override { return 20; }
};

struct Holder {
  LocalLeaf *p;
  LocalWithSub *m;
};
} // namespace

// 1. Positive: `static_cast<LocalLeaf *>(b)` -> upcast to `Base *` -> devirt!
// CIR-LABEL: cir.func dso_local @_Z21pos_local_static_castP4Base
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK12_GLOBAL__N_19LocalLeaf4evalEv
// CIR: cir.return
int pos_local_static_cast(Base *b) {
  LocalLeaf *p = static_cast<LocalLeaf *>(b);
  Base *b2 = p;
  return b2->eval();
}

// 2. Positive: `dynamic_cast<LocalLeaf *>(b)` proves complete (non-phased)
//    object -> even concrete overridden `phased_fn()` devirtualizes!
// CIR-LABEL: cir.func dso_local @_Z22pos_local_dynamic_castP4Base
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK12_GLOBAL__N_19LocalLeaf9phased_fnEv
// CIR: cir.return
int pos_local_dynamic_cast(Base *b) {
  if (auto *p = dynamic_cast<LocalLeaf *>(b)) {
    Base *b2 = p;
    return b2->phased_fn();
  }
  return 0;
}

// 3. NEGATIVE: `reinterpret_cast` (`bitcast`) -> MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z11neg_bitcastPv
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_bitcast(void *raw) {
  LocalLeaf *p = reinterpret_cast<LocalLeaf *>(raw);
  Base *b = p;
  return b->eval();
}

// 4. NEGATIVE: external non-final `ExtDerived *` -> MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z12neg_ext_loadPP10ExtDerived
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_ext_load(ExtDerived **pp) {
  Base *b = *pp;
  return b->eval();
}

static __attribute__((noinline)) LocalLeaf *get_local_leaf(Holder &h) {
  return h.p;
}

// 5. Positive: `LocalLeaf *` parameter upcast to external `Base *` -> devirt!
// CIR-LABEL: cir.func no_inline internal private dso_local @_ZL15pos_local_paramPN12_GLOBAL__N_19LocalLeafE
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK12_GLOBAL__N_19LocalLeaf4evalEv
// CIR: cir.return
static __attribute__((noinline)) int pos_local_param(LocalLeaf *p) {
  Base *b = p;
  return b->eval();
}

// 6. Positive: `LocalLeaf *` loaded from struct member -> upcast to `Base *` -> devirt!
// CIR-LABEL: cir.func no_inline internal private dso_local @_ZL14pos_local_loadRN12_GLOBAL__N_16HolderE
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK12_GLOBAL__N_19LocalLeaf4evalEv
// CIR: cir.return
static __attribute__((noinline)) int pos_local_load(Holder &h) {
  Base *b = h.p;
  return b->eval();
}

// 7. Positive: `LocalLeaf *` returned by call -> upcast to `Base *` -> devirt!
// CIR-LABEL: cir.func no_inline internal private dso_local @_ZL14pos_local_callRN12_GLOBAL__N_16HolderE
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK12_GLOBAL__N_19LocalLeaf4evalEv
// CIR: cir.return
static __attribute__((noinline)) int pos_local_call(Holder &h) {
  Base *b = get_local_leaf(h);
  return b->eval();
}

// 8. NEGATIVE: `LocalWithSub` has subclass `LocalSub` overriding `eval()` ->
//    MUST stay virtual (`KeptMulti`)!
// CIR-LABEL: cir.func no_inline internal private dso_local @_ZL11neg_has_subRN12_GLOBAL__N_16HolderE
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
static __attribute__((noinline)) int neg_has_sub(Holder &h) {
  Base *b = h.m;
  return b->eval();
}

// 9. NEGATIVE: concrete overridden `Base::phased_fn()` through `LocalLeaf *`
//    parameter MUST stay virtual (`phased = true` protects Base ctor/dtor)!
// CIR-LABEL: cir.func no_inline internal private dso_local @_ZL16neg_phased_paramPN12_GLOBAL__N_19LocalLeafE
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
static __attribute__((noinline)) int neg_phased_param(LocalLeaf *p) {
  Base *b = p;
  return b->phased_fn();
}

int entry_keep(void *hp, void *pp) {
  auto &h = *reinterpret_cast<Holder *>(hp);
  auto *p = reinterpret_cast<LocalLeaf *>(pp);
  LocalLeaf l;
  LocalSub s;
  h.p = &l;
  h.m = &s;
  return pos_local_param(p) + pos_local_load(h) + pos_local_call(h) +
         neg_has_sub(h) + neg_phased_param(p);
}

// OFF-LABEL: cir.func dso_local @_Z21pos_local_static_castP4Base
// OFF: cir.vtable.get_virtual_fn_addr

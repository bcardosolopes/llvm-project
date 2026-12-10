// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-class-hierarchy -mllvm -clangir-hierarchy-devirt \
// RUN:   %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies ClassHierarchy::walk tracks `Final *` / `Final &` values returned
// by calls (`CallOp`/`TryCallOp`) and loaded from memory (`LoadOp`) with
// `phased = true`:
// 1. Pure-virtual interface methods and non-overridden concrete base methods
//    devirtualize to direct calls through `Base *`.
// 2. Concrete overridden base methods stay virtual (`phased = true` preserves
//    dispatch during base ctor/dtor callbacks).
// 3. `reinterpret_cast<Final *>(raw)` stored in a plain local pointer,
//    `__builtin_launder` on `Base *`, non-final classes, and default-off
//    compilation stay virtual.

struct Iface {
  virtual int run(int x) const = 0;
  virtual int common(int x) const;
  virtual ~Iface() = default;
};

int Iface::common(int x) const { return x + 7; }

struct FinalImpl final : Iface {
  int run(int x) const override;
};

int FinalImpl::run(int x) const { return x * 3 + 1; }

struct ConcreteBase {
  virtual int f(int x) const;
  virtual ~ConcreteBase() = default;
};

int ConcreteBase::f(int x) const { return x + 1; }

struct FinalOverride final : ConcreteBase {
  int f(int x) const override;
};

int FinalOverride::f(int x) const { return x + 2; }

struct NonFinal : Iface {
  int run(int x) const override;
};

int NonFinal::run(int x) const { return x + 5; }

FinalImpl *get_final_ptr();
FinalImpl &get_final_ref();
FinalOverride *get_override_ptr();
NonFinal *get_nonfinal_ptr();

struct Holder {
  FinalImpl *fp;
  FinalOverride *op;
  NonFinal *np;
};

extern FinalImpl *g_final;

// 1. CallOp returning `Final *` / `Final &` -> pure virtual devirtualizes!
// CIR-LABEL: cir.func dso_local @_Z13call_from_ptri
// CIR: cir.get_global @_ZNK9FinalImpl3runEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int call_from_ptr(int x) {
  Iface *b = get_final_ptr();
  return b->run(x);
}

// CIR-LABEL: cir.func dso_local @_Z13call_from_refi
// CIR: cir.get_global @_ZNK9FinalImpl3runEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int call_from_ref(int x) {
  Iface &b = get_final_ref();
  return b.run(x);
}

// 2. LoadOp from struct field & global -> pure virtual AND non-overridden
//    concrete base method both devirtualize!
// CIR-LABEL: cir.func dso_local @_Z15load_from_fieldRK6Holderi
// CIR: cir.get_global @_ZNK9FinalImpl3runEi
// CIR: cir.get_global @_ZNK5Iface6commonEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int load_from_field(const Holder &h, int x) {
  Iface *b = h.fp;
  return b->run(x) + b->common(x);
}

// CIR-LABEL: cir.func dso_local @_Z16load_from_globali
// CIR: cir.get_global @_ZNK9FinalImpl3runEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int load_from_global(int x) {
  Iface *b = g_final;
  return b->run(x);
}

// 3. NEGATIVE: concrete overridden method via CallOp/LoadOp MUST stay virtual
//    (`phased = true` guards against `ConcreteBase::~ConcreteBase()` callbacks).
// CIR-LABEL: cir.func dso_local @_Z17neg_override_calli
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_override_call(int x) {
  ConcreteBase *b = get_override_ptr();
  return b->f(x);
}

// CIR-LABEL: cir.func dso_local @_Z17neg_override_loadRK6Holderi
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_override_load(const Holder &h, int x) {
  ConcreteBase *b = h.op;
  return b->f(x);
}

// 4. NEGATIVE: `reinterpret_cast<FinalImpl *>(raw)` stored into a plain local
//    pointer MUST NOT fall through to `load.getType()`.
// CIR-LABEL: cir.func dso_local @_Z11neg_bitcastPvi
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_bitcast(void *raw, int x) {
  FinalImpl *p = reinterpret_cast<FinalImpl *>(raw);
  Iface *b = p;
  return b->run(x);
}

// 5. NEGATIVE: `__builtin_launder` stops walk even on `FinalImpl *` field.
// CIR-LABEL: cir.func dso_local @_Z11neg_launderRK6Holderi
// CIR: cir.invariant_group
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_launder(const Holder &h, int x) {
  Iface *b = __builtin_launder(static_cast<Iface *>(h.fp));
  return b->run(x);
}

// 6. NEGATIVE: non-final external class via CallOp/LoadOp stays virtual.
// CIR-LABEL: cir.func dso_local @_Z12neg_nonfinalRK6Holderi
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_nonfinal(const Holder &h, int x) {
  Iface *a = get_nonfinal_ptr();
  Iface *b = h.np;
  return a->run(x) + b->run(x);
}

// OFF-LABEL: cir.func dso_local @_Z13call_from_ptri
// OFF: cir.vtable.get_virtual_fn_addr
// OFF-LABEL: cir.func dso_local @_Z15load_from_fieldRK6Holderi
// OFF: cir.vtable.get_virtual_fn_addr

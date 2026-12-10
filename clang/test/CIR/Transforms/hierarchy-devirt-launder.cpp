// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -clangir-class-hierarchy -mllvm -clangir-hierarchy-devirt \
// RUN:   %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `__builtin_launder` / `std::launder` emits `cir.invariant_group`
// when `-clangir-class-hierarchy` / `-clangir-hierarchy-devirt` is enabled so
// `CIRClassHierarchy` does not devirtualize across placement-new object
// replacement, while emitting nothing under default flags.

void *operator new(__SIZE_TYPE__, void *p) noexcept { return p; }

struct Base {
  virtual int compute(int x) const { return x + 1; }
  virtual ~Base() = default;
};

struct FinalImpl final : Base {
  int compute(int x) const override { return x + 10; }
};

struct OtherImpl : Base {
  int compute(int x) const override { return x + 200; }
};

// 1. Placement-new replacing a local `FinalImpl` with `OtherImpl` + launder:
//    MUST emit `cir.invariant_group` and keep the virtual call virtual!
// CIR-LABEL: cir.func dso_local @_Z13launder_locali
// CIR: cir.invariant_group
// CIR: cir.vtable.load_virtual_fn
// CIR-NOT: cir.get_global @_ZNK9FinalImpl7computeEi
// CIR: cir.return
int launder_local(int x) {
  FinalImpl obj;
  obj.~FinalImpl();
  new (&obj) OtherImpl();
  Base *p = __builtin_launder(static_cast<Base *>(&obj));
  return p->compute(x);
}

// 2. Placement-new replacing a `FinalImpl *` parameter with `OtherImpl` +
//    launder: MUST keep the virtual call virtual!
// CIR-LABEL: cir.func dso_local @_Z13launder_paramP9FinalImpli
// CIR: cir.invariant_group
// CIR: cir.vtable.load_virtual_fn
// CIR-NOT: cir.get_global @_ZNK9FinalImpl7computeEi
// CIR: cir.return
int launder_param(FinalImpl *fp, int x) {
  fp->~FinalImpl();
  new (fp) OtherImpl();
  Base *p = __builtin_launder(static_cast<Base *>(fp));
  return p->compute(x);
}

// 3. Non-laundered `FinalImpl &` still devirtualizes normally!
// CIR-LABEL: cir.func dso_local @_Z15direct_no_laundRK9FinalImpli
// CIR: cir.get_global @_ZNK9FinalImpl7computeEi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.return
int direct_no_laund(const FinalImpl &f, int x) {
  const Base *p = &f;
  return p->compute(x);
}

// Under default flags (no -fstrict-vtable-pointers and no
// -clangir-class-hierarchy), __builtin_launder emits no cir.invariant_group.
// OFF-LABEL: cir.func dso_local @_Z13launder_locali
// OFF-NOT: cir.invariant_group
// OFF: cir.return

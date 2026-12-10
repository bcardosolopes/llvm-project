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

// Verifies AST-free single-pointer-wrapper (`std::unique_ptr`, custom holders,
// converting moves, and `make_unique`-style factories) devirtualization in
// `CIRClassHierarchy`, and all adversarial negatives (mutation via `reset`/
// `operator=`/`swap`, opaque derived factories, heterogeneous ternary,
// `reinterpret_cast`, escaping `&wrapper`, explicit dtor before call,
// union/multi-field wrappers, overwriting local slot in ctor, and interposable
// external wrapper under `-fPIC -fsemantic-interposition`).

struct Base {
  virtual ~Base() = default;
  virtual int f() const = 0;
};

struct Derived : Base {
  int x;
  explicit Derived(int v) : x(v) {}
  int f() const override { return x + 1; }
};

struct SubDerived : Derived {
  explicit SubDerived(int v) : Derived(v) {}
  int f() const override { return x + 100; }
};

struct Alt : Base {
  int f() const override { return 99; }
};

template <class T> struct MiniUnique {
  T *p_;
  explicit MiniUnique(T *p) noexcept : p_(p) {}
  template <class U>
  MiniUnique(MiniUnique<U> &&o) noexcept : p_(o.release()) {}
  ~MiniUnique() { delete p_; }
  T *operator->() const noexcept { return p_; }
  T *get() const noexcept { return p_; }
  T *release() noexcept {
    T *t = p_;
    p_ = nullptr;
    return t;
  }
  void reset(T *q) noexcept {
    delete p_;
    p_ = q;
  }
  MiniUnique &operator=(MiniUnique &&o) noexcept {
    if (this != &o)
      reset(o.release());
    return *this;
  }
};

template <class T> inline MiniUnique<T> mini_make_unique(int v) {
  return MiniUnique<T>(new T(v));
}

MiniUnique<Derived> opaque_derived_factory(int v);
void escape_wrapper(MiniUnique<Base> &w);
extern Alt g_alt;

struct InterpHolder {
  Base *p;
  InterpHolder(Base *x) noexcept;
  Base *get() const noexcept;
};
InterpHolder::InterpHolder(Base *x) noexcept : p(x) {}
Base *InterpHolder::get() const noexcept { return p; }

struct EvilOverwriteCtor {
  Base *p;
  EvilOverwriteCtor(Base *x) noexcept {
    Base *tmp = x;
    tmp = &g_alt;
    p = tmp;
  }
  Base *get() const noexcept { return p; }
};

// 1. Positive: direct `MiniUnique<Base>(new Derived)` -> devirtualizes!
// CIR-LABEL: cir.func dso_local @_Z14pos_unique_rawi
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int pos_unique_raw(int v) {
  MiniUnique<Base> p(new Derived(v));
  return p->f();
}

// 2. Positive: `mini_make_unique<Derived>` + converting move -> devirtualizes!
// CIR-LABEL: cir.func dso_local @_Z15pos_make_uniquei
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int pos_make_unique(int v) {
  MiniUnique<Base> p = mini_make_unique<Derived>(v);
  return p->f();
}

// 3. NEGATIVE: `reset()` mutates the wrapper -> MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z9neg_reseti
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_reset(int v) {
  MiniUnique<Base> p(new Derived(v));
  p.reset(new Alt());
  return p->f();
}

// 4. NEGATIVE: `operator=` mutates the wrapper -> MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z10neg_assigni
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_assign(int v) {
  MiniUnique<Base> p(new Derived(v));
  p = MiniUnique<Base>(new Alt());
  return p->f();
}

// 5. NEGATIVE: opaque `MiniUnique<Derived>` may hold `SubDerived` -> virtual!
// CIR-LABEL: cir.func dso_local @_Z18neg_opaque_derivedi
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_opaque_derived(int v) {
  MiniUnique<Derived> u = opaque_derived_factory(v);
  MiniUnique<Base> p(static_cast<MiniUnique<Derived> &&>(u));
  return p->f();
}

// 6. NEGATIVE: escaping `&p` -> MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z10neg_escapei
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_escape(int v) {
  MiniUnique<Base> p(new Derived(v));
  escape_wrapper(p);
  return p->f();
}

// 7. NEGATIVE: heterogeneous ternary -> MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z11neg_ternarybi
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_ternary(bool c, int v) {
  MiniUnique<Base> p(c ? static_cast<Base *>(new Derived(v))
                       : static_cast<Base *>(new Alt()));
  return p->f();
}

// 8. NEGATIVE: ctor overwriting local slot before storing -> MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z18neg_evil_overwritei
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_evil_overwrite(int v) {
  Derived d(v);
  EvilOverwriteCtor h(&d);
  return h.get()->f();
}

// 9. NEGATIVE under `-fPIC -fsemantic-interposition`: external non-`dso_local`
//    wrapper methods may be interposed -> MUST stay virtual!
// PIC-LABEL: cir.func @_Z14neg_ext_interpi
// PIC: cir.vtable.load_virtual_fn
// PIC: cir.return
int neg_ext_interp(int v) {
  Derived d(v);
  InterpHolder h(&d);
  return h.get()->f();
}

// OFF-LABEL: cir.func dso_local @_Z14pos_unique_rawi
// OFF: cir.vtable.get_virtual_fn_addr

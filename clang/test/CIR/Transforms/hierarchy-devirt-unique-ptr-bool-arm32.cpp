// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm --clangir-hierarchy-devirt %s -o %t.x64.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.x64.cir
// RUN: %clang_cc1 -std=c++20 -triple armv7a-linux-androideabi24 -O2 -fclangir \
// RUN:   -emit-cir -mllvm --clangir-hierarchy-devirt %s -o %t.a32.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.a32.cir
// RUN: %clang_cc1 -std=c++20 -triple armv7a-linux-androideabi24 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies:
// 1. 32-bit ARM EABI (`armv7a-linux-androideabi24`) C++ constructors returning
//    `this` (`arg0`) instead of `void` devirtualize single-pointer wrappers
//    and `make_unique` factories identically to Itanium `x86_64`/`aarch64`.
// 2. Read-only `operator bool()` queries (`if (p) return p->f();`) preserve
//    single-pointer wrapper provenance (`isPureWrapperBoolQuery`), while a
//    mutating `operator bool()` (`EvilBool`) stays virtual.

struct Base {
  virtual ~Base() = default;
  virtual int f() const = 0;
};

struct Derived : Base {
  int x;
  explicit Derived(int v) : x(v) {}
  int f() const override { return x + 1; }
};

struct Alt : Base {
  int f() const override { return 99; }
};

extern Alt g_alt;

template <class T> struct MiniUnique {
  T *p_;
  explicit MiniUnique(T *p) noexcept : p_(p) {}
  template <class U>
  MiniUnique(MiniUnique<U> &&o) noexcept : p_(o.release()) {}
  ~MiniUnique() { delete p_; }
  T *operator->() const noexcept { return p_; }
  T *get() const noexcept { return p_; }
  explicit operator bool() const noexcept { return get() != nullptr; }
  T *release() noexcept {
    T *t = p_;
    p_ = nullptr;
    return t;
  }
};

template <class T> inline MiniUnique<T> mini_make_unique(int v) {
  return MiniUnique<T>(new T(v));
}

struct EvilBool {
  Base *p_;
  explicit EvilBool(Base *p) noexcept : p_(p) {}
  Base *operator->() const noexcept { return p_; }
  explicit operator bool() noexcept {
    p_ = &g_alt;
    return p_ != nullptr;
  }
};

// 1. Positive on BOTH `x86_64` AND 32-bit ARM EABI `armv7a`: `if (p) p->f()`
//    with raw-pointer ctor AND `make_unique` converting move!
// CIR-LABEL: cir.func dso_local @_Z13pos_if_uniquei
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int pos_if_unique(int v) {
  MiniUnique<Base> p(new Derived(v));
  if (p)
    return p->f();
  return 0;
}

// CIR-LABEL: cir.func dso_local @_Z18pos_if_make_uniquei
// CIR-NOT: cir.vtable.load_virtual_fn
// CIR: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int pos_if_make_unique(int v) {
  MiniUnique<Base> p = mini_make_unique<Derived>(v);
  if (p)
    return p->f();
  return 0;
}

// 2. NEGATIVE: mutating `operator bool()` MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z13neg_evil_booli
// CIR: cir.vtable.load_virtual_fn
// CIR: cir.return
int neg_evil_bool(int v) {
  Derived d(v);
  EvilBool p(&d);
  if (p)
    return p->f();
  return 0;
}

// OFF-LABEL: cir.func dso_local @_Z13pos_if_uniquei
// OFF: cir.vtable.get_virtual_fn_addr

// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fcxx-exceptions \
// RUN:   -fexceptions -O2 -fclangir -emit-cir -mllvm --clangir-hierarchy-devirt \
// RUN:   %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fcxx-exceptions \
// RUN:   -fexceptions -O2 -fclangir -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies single-pointer wrapper devirtualization across three common C++
// guard idioms under `-fexceptions`:
// 1. `if (p) return p->f();` when `f()` is potentially throwing (`cir.try`
//    before early-return `~p()` in the same `cir.if` block).
// 2. `if (!p) return 0; return p->f();` (early-return `~p()` on a non-throwing
//    function-exiting branch that cannot reach `p->f()`).
// 3. `if (p != nullptr) return p->f();` (`operator==(const W&, nullptr_t)` /
//    `operator!=(const W&, nullptr_t)` 2-arg read-only bool queries).
// Negatives verify non-exiting conditional destruction and mutating `operator!=`
// stay virtual.

namespace std {
using nullptr_t = decltype(nullptr);
}

struct Base {
  virtual ~Base() = default;
  virtual int f() const = 0; // non-noexcept (emits cir.try under -fexceptions)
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

template <class T> class MiniUnique {
  T *p_;
public:
  explicit MiniUnique(T *p) noexcept : p_(p) {}
  ~MiniUnique() noexcept { delete p_; }
  T *get() const noexcept { return p_; }
  T *operator->() const noexcept { return p_; }
  explicit operator bool() const noexcept { return p_ != nullptr; }
};

template <class T>
bool operator==(const MiniUnique<T> &x, std::nullptr_t) noexcept {
  return !x;
}
template <class T>
bool operator!=(const MiniUnique<T> &x, std::nullptr_t) noexcept {
  return static_cast<bool>(x);
}

struct EvilCmp {
  Base *p_;
  explicit EvilCmp(Base *p) noexcept : p_(p) {}
  Base *operator->() const noexcept { return p_; }
};
bool operator!=(EvilCmp &x, std::nullptr_t) noexcept {
  x.p_ = &g_alt;
  return x.p_ != nullptr;
}

// 1. Throwing `p->f()` inside `if (p) return p->f();` under `-fexceptions`!
// CIR-LABEL: cir.func dso_local @_Z16pos_throwing_ifpi
// CIR: cir.get_global @_ZNK7Derived1fEv
// CIR-NOT: vtable.load_virtual_fn
// CIR: cir.return
int pos_throwing_ifp(int v) {
  MiniUnique<Base> p(new Derived(v));
  if (p)
    return p->f();
  return 0;
}

// 2. Early-return `if (!p) return 0; return p->f();`!
// CIR-LABEL: cir.func dso_local @_Z16pos_early_returni
// CIR: cir.get_global @_ZNK7Derived1fEv
// CIR-NOT: vtable.load_virtual_fn
// CIR: cir.return
int pos_early_return(int v) {
  MiniUnique<Base> p(new Derived(v));
  if (!p)
    return 0;
  return p->f();
}

// 3. `if (p != nullptr) return p->f();` and `if (p == nullptr) return 0;`!
// CIR-LABEL: cir.func dso_local @_Z15pos_nullptr_cmpi
// CIR: cir.get_global @_ZNK7Derived1fEv
// CIR-NOT: vtable.load_virtual_fn
// CIR: cir.return
int pos_nullptr_cmp(int v) {
  MiniUnique<Base> p(new Derived(v));
  if (p == nullptr)
    return 0;
  if (p != nullptr)
    return p->f();
  return -1;
}

// 4. NEGATIVE: mutating `operator!=(EvilCmp&, nullptr_t)` MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z12neg_evil_cmpi
// CIR: vtable.load_virtual_fn
// CIR-NOT: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int neg_evil_cmp(int v) {
  Derived d(v);
  EvilCmp e(&d);
  if (e != nullptr)
    return e->f();
  return 0;
}

// 5. NEGATIVE: non-exiting conditional dtor before `p->f()` MUST stay virtual!
// CIR-LABEL: cir.func dso_local @_Z17neg_cond_dtor_useib
// CIR: vtable.load_virtual_fn
// CIR-NOT: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int neg_cond_dtor_use(int v, bool cond) {
  MiniUnique<Base> p(new Derived(v));
  if (cond) {
    p.~MiniUnique();
  }
  return p->f();
}

// 6. NEGATIVES: structured `break` / `switch-break` / `continue` between an
//    explicit destructor and a block's `cir.return` terminator MUST NOT be
//    treated as an early return (control escapes back to `w->f()`).
struct ResettingWrapper {
  Base *p_;
  explicit ResettingWrapper(Base *p) noexcept : p_(p) {}
  ~ResettingWrapper() noexcept { p_ = &g_alt; }
  Base *operator->() const noexcept { return p_; }
};

// CIR-LABEL: cir.func dso_local @_Z22neg_break_before_ret_1ibb
// CIR: vtable.load_virtual_fn
// CIR-NOT: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int neg_break_before_ret_1(int v, bool cond, bool jump) {
  Derived d(v);
  ResettingWrapper w(&d);
  while (true) {
    if (cond) {
      w.~ResettingWrapper();
      if (jump)
        break;
      return 0;
    }
    break;
  }
  return w->f();
}

// CIR-LABEL: cir.func dso_local @_Z22neg_switch_break_ret_2ib
// CIR: vtable.load_virtual_fn
// CIR-NOT: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int neg_switch_break_ret_2(int v, bool jump) {
  Derived d(v);
  ResettingWrapper w(&d);
  switch (v) {
  case 0:
    w.~ResettingWrapper();
    if (jump)
      break;
    return 0;
  default:
    break;
  }
  return w->f();
}

// CIR-LABEL: cir.func dso_local @_Z21neg_cont_before_ret_3ib
// CIR: vtable.load_virtual_fn
// CIR-NOT: cir.get_global @_ZNK7Derived1fEv
// CIR: cir.return
int neg_cont_before_ret_3(int v, bool jump) {
  Derived d(v);
  ResettingWrapper w(&d);
  int res = 0;
  for (int i = 0; i < 2; ++i) {
    res = w->f();
    if (i == 0) {
      w.~ResettingWrapper();
      if (jump)
        continue;
      return 0;
    }
  }
  return res;
}

// OFF-LABEL: cir.func dso_local @_Z16pos_early_returni
// OFF: vtable.get_virtual_fn_addr
// OFF-NOT: cir.get_global @_ZNK7Derived1fEv

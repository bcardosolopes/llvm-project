// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all %s -o - \
// RUN:   | FileCheck %s
//
// Verifies `stdCalleeAllowed` in `StructuredInliner.cpp` recognizes `libc++`
// ABI v2 (`std::__2::`) via `cir::consumeLibcxxInlineNamespace`:
// - Positive: `std::__2::move`, `std::__2::min`, `std::__2::addressof`,
//   `std::__2::unique_ptr::get` / `operator*`, and `std::__2::less::operator()`
//   are inlined under `policy=all`.
// - Negative: non-allowlisted `std::__2::` members (such as `vector::size` or
//   custom `std::__2::keep_me`) and non-libc++ inline namespaces
//   (`std::__cxx11::move`) stay as calls.

namespace std {
inline namespace __2 {

template <class T> T &&move(T &x) noexcept { return static_cast<T &&>(x); }

template <class T> const T &min(const T &a, const T &b) noexcept {
  return b < a ? b : a;
}

template <class T> T *addressof(T &x) noexcept { return &x; }

template <class T> struct less {
  bool operator()(const T &a, const T &b) const noexcept { return a < b; }
};

template <class T> struct unique_ptr {
  T *p;
  T *get() const noexcept { return p; }
  T &operator*() const noexcept { return *p; }
};

template <class T> struct vector {
  T *p;
  unsigned long n;
  unsigned long size() const noexcept { return n; }
};

inline int keep_me(int x) noexcept { return x + 1; }

} // namespace __2

inline namespace __cxx11 {
template <class T> struct unique_ptr {
  T *p;
  T *get() const noexcept { return p; }
};
} // namespace __cxx11
} // namespace std

// CHECK-LABEL: cir.func dso_local @_Z13pos_std_v2_fnRii
// CHECK-NOT: cir.call @_ZNSt3__24move
// CHECK-NOT: cir.call @_ZNSt3__23min
// CHECK-NOT: cir.call @_ZNSt3__29addressof
// CHECK-NOT: cir.call @_ZNKSt3__24less
// CHECK: cir.return
int pos_std_v2_fn(int &x, int y) {
  int &&r = std::__2::move(x);
  int m = std::__2::min(r, y);
  int *p = std::__2::addressof(x);
  std::__2::less<int> cmp;
  return cmp(m, *p) ? m : *p;
}

// CHECK-LABEL: cir.func dso_local @_Z15pos_std_v2_uptrRKNSt3__210unique_ptrIiEE
// CHECK-NOT: cir.call @_ZNKSt3__210unique_ptr
// CHECK: cir.return
int pos_std_v2_uptr(const std::__2::unique_ptr<int> &u) {
  int *p = u.get();
  return *p + *u;
}

// CHECK-LABEL: cir.func dso_local @_Z17neg_std_v2_memberRKNSt3__26vectorIiEEi
// CHECK: cir.call @_ZNKSt3__26vectorIiE4sizeEv
// CHECK: cir.call @_ZNSt3__27keep_meEi
// CHECK: cir.return
unsigned long neg_std_v2_member(const std::__2::vector<int> &v, int x) {
  return v.size() + static_cast<unsigned long>(std::__2::keep_me(x));
}

// CHECK-LABEL: cir.func dso_local @_Z18neg_std_cxx11_uptrRKNSt7__cxx1110unique_ptrIiEE
// CHECK: cir.call @_ZNKSt7__cxx1110unique_ptrIiE3getEv
// CHECK: cir.return
int *neg_std_cxx11_uptr(const std::__cxx11::unique_ptr<int> &u) {
  return u.get();
}

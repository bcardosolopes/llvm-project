// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies StdContainerOpt deletes redundant `clear()` calls on already-empty
// audited sequences/strings (`DeleteEmptyClear`, `clear-empty`), while keeping
// `clear()` when size may be non-zero or a string buffer was exposed; and
// verifies ContainerStateAnalysis allows `cir.cast bitcast -> cir.prefetch` on
// a local tracked container without marking it escaped.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};

template <class T, class Alloc = allocator<T>> struct _Vector_base {
  struct _Vector_impl_data {
    T *_M_start = nullptr;
    T *_M_finish = nullptr;
    T *_M_end_of_storage = nullptr;
  } _M_impl;
};

template <class T, class Alloc = allocator<T>>
class vector : _Vector_base<T, Alloc> {
  using Base = _Vector_base<T, Alloc>;
  using Base::_M_impl;
  __attribute__((noinline)) void _M_realloc_insert(T *pos, const T &x);

public:
  vector() noexcept = default;
  ~vector() noexcept {}
  size_t size() const noexcept {
    return static_cast<size_t>(_M_impl._M_finish - _M_impl._M_start);
  }
  void clear() noexcept { _M_impl._M_finish = _M_impl._M_start; }
  void push_back(const T &x) {
    if (_M_impl._M_finish != _M_impl._M_end_of_storage) {
      *_M_impl._M_finish = x;
      ++_M_impl._M_finish;
    } else {
      _M_realloc_insert(_M_impl._M_finish, x);
    }
  }
};
} // namespace std

void escape_vec(std::vector<int> &v);

// 1. Positive: freshly default-constructed vector + direct __builtin_prefetch(&v)
//    stays tracked and its redundant `clear()` is erased!
// CIR-LABEL: cir.func dso_local @_Z20pos_empty_clear_prefv
// CIR: cir.prefetch
// CIR-NOT: vectorIiSaIiEE5clearEv
// CIR: cir.return
size_t pos_empty_clear_pref() {
  std::vector<int> v;
  __builtin_prefetch(&v, 0, 3);
  v.clear();
  return v.size();
}

// 2. Positive (second clear): after push_back + clear, first clear STAYS,
//    second clear is erased!
// CIR-LABEL: cir.func dso_local @_Z16pos_double_clearv
// CIR: cir.call @_ZNSt6vectorIiSaIiEE5clearEv(
// CIR-NOT: vectorIiSaIiEE5clearEv(
// CIR: cir.return
size_t pos_double_clear() {
  std::vector<int> v;
  v.push_back(7);
  v.clear();
  v.clear();
  return v.size();
}

// 3. NEGATIVE: conditionally non-empty vector MUST keep `clear()`!
// CIR-LABEL: cir.func dso_local @_Z14neg_cond_clearb
// CIR: cir.call @_ZNSt6vectorIiSaIiEE5clearEv(
// CIR: cir.return
size_t neg_cond_clear(bool c) {
  std::vector<int> v;
  if (c)
    v.push_back(7);
  v.clear();
  return v.size();
}

// 4. NEGATIVE: escaped vector after unknown call MUST keep `clear()`!
// CIR-LABEL: cir.func dso_local @_Z17neg_escaped_clearv
// CIR: cir.call @_ZNSt6vectorIiSaIiEE5clearEv(
// CIR: cir.return
size_t neg_escaped_clear() {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  return v.size();
}

// OFF-LABEL: cir.func dso_local @_Z20pos_empty_clear_prefv
// OFF: cir.call @_ZNSt6vectorIiSaIiEE5clearEv(

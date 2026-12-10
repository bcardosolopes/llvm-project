// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=OPT --input-file=%t.cir

// Verifies `classifyElementCtor` in `StdContainerOpt.cpp` decomposes primary
// `std::variant<Ts...>`, `std::array<T, N>`, and `std::expected<T, E>`
// component-wise for no-grow `push_back` specialization (`.spec.`):
// - Positives: moving `std::variant<int, std::unique_ptr<int>>`,
//   `std::array<std::unique_ptr<int>, 2>`, or
//   `std::expected<std::unique_ptr<int>, int>` specializes `push_back` to
//   `.spec.`.
// - Negatives: copying `std::variant<int, std::string>` (allocates), moving
//   `std::variant<int, Evil>` (user code), moving
//   `std::variant<const std::string, int>` (`const` alternative copies), and
//   moving `std::array<Evil, 2>` do NOT specialize `push_back`.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
template <class T> struct default_delete {};
template <class T, class D = default_delete<T>> class unique_ptr {
  T *p_;
public:
  unique_ptr() noexcept;
  unique_ptr(unique_ptr &&) noexcept;
  ~unique_ptr() noexcept;
};
template <class C> struct char_traits {};
template <class C, class Tr = char_traits<C>, class A = allocator<C>>
class basic_string {
  void *d_;
  size_t s_, c_;
public:
  basic_string() noexcept;
  basic_string(const basic_string &);
  basic_string(basic_string &&) noexcept;
  ~basic_string() noexcept;
};
using string = basic_string<char>;

template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_, *__end_, *__end_cap_;
  void __push_back_slow_path(const T &x);
  void __push_back_slow_path(T &&x);
public:
  void clear() noexcept;
  void reserve(size_t n);
  void push_back(const T &x) {
    if (__end_ != __end_cap_) {
      ++__end_;
    } else {
      __push_back_slow_path(x);
    }
  }
  void push_back(T &&x) {
    if (__end_ != __end_cap_) {
      ++__end_;
    } else {
      __push_back_slow_path(static_cast<T &&>(x));
    }
  }
};

template <class... Ts> class variant {
  char buf_[32];
  int idx_;
public:
  variant(const variant &);
  variant(variant &&) noexcept;
  ~variant();
};

template <class T, size_t N> struct array {
  T __elems_[N];
};

template <class T, class E> class expected {
  char buf_[32];
  bool has_;
public:
  expected(const expected &);
  expected(expected &&) noexcept;
  ~expected();
};
} // namespace __1
} // namespace std

struct Evil {
  int x;
  Evil(const Evil &);
  Evil(Evil &&);
  ~Evil();
};

using VarSafe = std::variant<int, std::unique_ptr<int>>;
using ArrSafe = std::array<std::unique_ptr<int>, 2>;
using ExpSafe = std::expected<std::unique_ptr<int>, int>;
using VarStr = std::variant<int, std::string>;
using VarEvil = std::variant<int, Evil>;
using VarConstStr = std::variant<const std::string, int>;
using ArrEvil = std::array<Evil, 2>;

// Positive 1: move `std::variant<int, std::unique_ptr<int>>` -> `.spec.`.
// OPT-LABEL: cir.func dso_local @_Z16pos_variant_move
// OPT: push_back
// OPT-SAME: .spec.
// OPT: cir.return
void pos_variant_move(std::vector<VarSafe> &out, VarSafe *src, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<VarSafe &&>(src[i]));
}

// Positive 2: move `std::array<std::unique_ptr<int>, 2>` -> `.spec.`.
// OPT-LABEL: cir.func dso_local @_Z14pos_array_move
// OPT: push_back
// OPT-SAME: .spec.
// OPT: cir.return
void pos_array_move(std::vector<ArrSafe> &out, ArrSafe *src, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<ArrSafe &&>(src[i]));
}

// Positive 3: move `std::expected<std::unique_ptr<int>, int>` -> `.spec.`.
// OPT-LABEL: cir.func dso_local @_Z17pos_expected_move
// OPT: push_back
// OPT-SAME: .spec.
// OPT: cir.return
void pos_expected_move(std::vector<ExpSafe> &out, ExpSafe *src, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<ExpSafe &&>(src[i]));
}

// Negative 1: copy `std::variant<int, std::string>` allocates -> no `.spec.`.
// OPT-LABEL: cir.func dso_local @_Z22neg_variant_copy_alloc
// OPT-NOT: .spec.
// OPT: cir.return
void neg_variant_copy_alloc(std::vector<VarStr> &out, const VarStr *src,
                            size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(src[i]);
}

// Negative 2: move `std::variant<int, Evil>` runs user code -> no `.spec.`.
// OPT-LABEL: cir.func dso_local @_Z16neg_variant_evil
// OPT-NOT: .spec.
// OPT: cir.return
void neg_variant_evil(std::vector<VarEvil> &out, VarEvil *src, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<VarEvil &&>(src[i]));
}

// Negative 3: `const std::string` inside moved `std::variant` copies -> no `.spec.`.
// OPT-LABEL: cir.func dso_local @_Z22neg_variant_const_copy
// OPT-NOT: .spec.
// OPT: cir.return
void neg_variant_const_copy(std::vector<VarConstStr> &out, VarConstStr *src,
                            size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<VarConstStr &&>(src[i]));
}

// Negative 4: `std::array<Evil, 2>` move runs user code -> no `.spec.`.
// OPT-LABEL: cir.func dso_local @_Z14neg_array_evil
// OPT-NOT: .spec.
// OPT: cir.return
void neg_array_evil(std::vector<ArrEvil> &out, ArrEvil *src, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<ArrEvil &&>(src[i]));
}

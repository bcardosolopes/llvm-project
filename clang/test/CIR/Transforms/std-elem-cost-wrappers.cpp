// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies StdContainerOpt `classifyElementCtor` & `FollyModel::elementCost`
// specialize `push_back(std::move(...))` inside reserved loops (`NoGrowPush`)
// for standard/folly value wrappers (`std::pair`, `std::tuple`,
// `std::optional`, `folly::Optional`, `folly::Expected`, `folly::small_vector`)
// when every component move is `NoUserCode`, while conservatively skipping:
// - `const`-qualified movable members (`std::pair<const std::string, int>`),
// - lvalue copy of allocating wrappers (`const std::pair<int, std::string> &`),
// - user-defined non-trivial component types (`UserObj`), and
// - default-off compilation.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
template <class T> struct remove_reference { using type = T; };
template <class T> struct remove_reference<T &> { using type = T; };
template <class T> struct remove_reference<T &&> { using type = T; };
template <class T>
constexpr typename remove_reference<T>::type &&move(T &&t) noexcept {
  return static_cast<typename remove_reference<T>::type &&>(t);
}

inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider : Alloc { C *_M_p; } _M_dataplus;
  size_t _M_string_length;
  union { C _M_local_buf[16]; size_t _M_allocated_capacity; };
public:
  basic_string() noexcept;
  basic_string(const basic_string &);
  basic_string(basic_string &&) noexcept;
  ~basic_string();
  void reserve();
};
} // namespace __cxx11
using string = __cxx11::basic_string<char>;

template <class T1, class T2> struct pair {
  T1 first;
  T2 second;
  pair() = default;
  pair(const pair &) = default;
  pair(pair &&) = default;
};

template <class... Ts> struct tuple {
  tuple() = default;
  tuple(const tuple &);
  tuple(tuple &&) noexcept;
};

template <class T> struct optional {
  bool has;
  T val;
  optional() = default;
  optional(const optional &) = default;
  optional(optional &&) = default;
};

template <class T, class Alloc> struct _Vector_base {
  struct _Vector_impl_data {
    T *_M_start;
    T *_M_finish;
    T *_M_end_of_storage;
  };
  struct _Vector_impl : Alloc, _Vector_impl_data {
  } _M_impl;
};

template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
  using _Vector_base<T, Alloc>::_M_impl;
  void _M_realloc_insert(T *, T &&);
  void _M_realloc_insert(T *, const T &);
public:
  vector() noexcept {
    _M_impl._M_start = nullptr;
    _M_impl._M_finish = nullptr;
    _M_impl._M_end_of_storage = nullptr;
  }
  ~vector();
  void reserve(size_t n);
  void clear() noexcept;
  void push_back(T &&v) {
    if (_M_impl._M_finish != _M_impl._M_end_of_storage) {
      ++_M_impl._M_finish;
    } else {
      _M_realloc_insert(_M_impl._M_finish, std::move(v));
    }
  }
  void push_back(const T &v) {
    if (_M_impl._M_finish != _M_impl._M_end_of_storage) {
      ++_M_impl._M_finish;
    } else {
      _M_realloc_insert(_M_impl._M_finish, v);
    }
  }
};
} // namespace std

namespace folly {
template <class T> struct Optional {
  bool has;
  T val;
  Optional() = default;
  Optional(Optional &&) noexcept;
};
template <class V, class E> struct Expected {
  unsigned char which;
  V val;
  E err;
  Expected() = default;
  Expected(Expected &&) noexcept;
};
template <class Value, size_t MaxInline = 1, class Policy = void>
struct small_vector {
  size_t size_;
  Value buf[MaxInline ? MaxInline : 1];
  small_vector() = default;
  small_vector(small_vector &&) noexcept;
  ~small_vector();
};
} // namespace folly

struct UserObj {
  int x;
  UserObj();
  UserObj(UserObj &&) noexcept;
  UserObj(const UserObj &);
};

// 1. Positives on escaped `vector &out` (`regionLocalRoom` ->
//    `appendElementIsSafe` -> `classifyElementCtor` / `FollyModel::elementCost`):
//    std::pair<int, string>, std::tuple<int, string>, std::optional<string>,
//    folly::Optional<string>, folly::Expected<string, int>, and
//    folly::small_vector<int, 8> all specialize `push_back` to `.spec.`!

// CIR-LABEL: cir.func dso_local @_Z12pos_pair_movRSt6vectorISt4pairIiNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEESaIS7_EEmPS7_
// CIR: push_back
// CIR-SAME: .spec.
void pos_pair_mov(std::vector<std::pair<int, std::string>> &out, size_t n,
                  std::pair<int, std::string> *src) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(std::move(src[i]));
}

// CIR-LABEL: cir.func dso_local @_Z13pos_tuple_movRSt6vectorISt5tupleIJiNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEEESaIS7_EEmPS7_
// CIR: push_back
// CIR-SAME: .spec.
void pos_tuple_mov(std::vector<std::tuple<int, std::string>> &out, size_t n,
                   std::tuple<int, std::string> *src) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(std::move(src[i]));
}

// CIR-LABEL: cir.func dso_local @_Z11pos_opt_movRSt6vectorISt8optionalINSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEESaIS7_EEmPS7_
// CIR: push_back
// CIR-SAME: .spec.
void pos_opt_mov(std::vector<std::optional<std::string>> &out, size_t n,
                 std::optional<std::string> *src) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(std::move(src[i]));
}

// CIR-LABEL: cir.func dso_local @_Z17pos_folly_opt_movRSt6vectorIN5folly8OptionalINSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEEESaIS8_EEmPS8_
// CIR: push_back
// CIR-SAME: .spec.
void pos_folly_opt_mov(std::vector<folly::Optional<std::string>> &out, size_t n,
                       folly::Optional<std::string> *src) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(std::move(src[i]));
}

// CIR-LABEL: cir.func dso_local @_Z17pos_folly_exp_movRSt6vectorIN5folly8ExpectedINSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEiEESaIS8_EEmPS8_
// CIR: push_back
// CIR-SAME: .spec.
void pos_folly_exp_mov(std::vector<folly::Expected<std::string, int>> &out,
                       size_t n, folly::Expected<std::string, int> *src) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(std::move(src[i]));
}

// CIR-LABEL: cir.func dso_local @_Z16pos_smallvec_movRSt6vectorIN5folly12small_vectorIiLm8EvEESaIS2_EEmPS2_
// CIR: push_back
// CIR-SAME: .spec.
void pos_smallvec_mov(std::vector<folly::small_vector<int, 8>> &out, size_t n,
                      folly::small_vector<int, 8> *src) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(std::move(src[i]));
}

// 2. Negatives on escaped `vector &out`: const string member (move copies ->
//    Allocates!), lvalue copy of pair<int, string> (Allocates!), UserObj in
//    pair/small_vector -> NO .spec.!

// CIR-LABEL: cir.func dso_local @_Z19neg_pair_const_move
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_pair_const_move(std::vector<std::pair<const std::string, int>> &out,
                         size_t n, std::pair<const std::string, int> *src) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(std::move(src[i]));
}

// CIR-LABEL: cir.func dso_local @_Z13neg_pair_copy
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_pair_copy(std::vector<std::pair<int, std::string>> &out, size_t n,
                   const std::pair<int, std::string> *src) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(src[i]);
}

// CIR-LABEL: cir.func dso_local @_Z13neg_pair_user
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_pair_user(std::vector<std::pair<int, UserObj>> &out, size_t n,
                   std::pair<int, UserObj> *src) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(std::move(src[i]));
}

// CIR-LABEL: cir.func dso_local @_Z17neg_smallvec_user
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_smallvec_user(std::vector<folly::small_vector<UserObj, 8>> &out,
                       size_t n, folly::small_vector<UserObj, 8> *src) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(std::move(src[i]));
}

// OFF-NOT: .spec.

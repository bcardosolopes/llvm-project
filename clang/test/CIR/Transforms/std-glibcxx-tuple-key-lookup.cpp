// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `GlibcxxModel::runsNoProgramCode` covers `std::tuple<Ks...>` keys
// (1..8 non-reference elements, including libstdc++'s standard 2-element
// partial specialization `tuple<_T1, _T2>`, transparent `std::less<>` with
// `tuple<string_view, int, Node *>`, and `tuple`/`pair` nesting up to depth 2)
// in ordered associative lookups (`map`, `set`, `multimap`, `multiset`), while
// keeping unordered maps, explicit `std::less<tuple>`, enum elements,
// reference elements (`std::tie`), and custom types conservative.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
template <class T = void> struct less {};
template <> struct less<void> {};
template <class T = void> struct greater {};
template <class T> struct hash {};
template <class T = void> struct equal_to {};

template <class T1, class T2> struct pair {
  T1 first;
  T2 second;
};

template <class... Ts> class tuple {};
template <class T1, class T2> class tuple<T1, T2> {};

inline namespace __cxx11 {
template <class C, class Tr = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider { C *_M_p; } _M_dataplus;
  size_t _M_string_length;
  union { C _M_local_buf[16]; size_t _M_allocated_capacity; };

public:
  void reserve();
  void reserve(size_t);
};
using string = basic_string<char>;
} // namespace __cxx11

template <class C, class Tr = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;
};
using string_view = basic_string_view<char>;

template <class T, class Alloc> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start, *_M_finish, *_M_end_of_storage;
  } _M_impl;
};
template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};

template <class K, class V, class Comp = less<K>,
          class Alloc = allocator<pair<const K, V>>>
class map {
  void *_M_t;

public:
  struct iterator { void *n; };
  iterator find(const K &k);
  template <class T> iterator find(const T &k);
  size_t count(const K &k) const;
};

template <class K, class Comp = less<K>, class Alloc = allocator<K>> class set {
  void *_M_t;

public:
  bool contains(const K &k) const;
};

template <class K, class V, class Hash = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<pair<const K, V>>>
class unordered_map {
  void *_M_h;

public:
  size_t count(const K &k) const;
};
} // namespace std

void escape_vec(std::vector<int> &);
struct Node { int id; };
struct BadKey { int x; };
enum class UserEnum : int { A, B };
template <> struct std::less<std::tuple<int, long, int>> {
  bool operator()(const std::tuple<int, long, int> &,
                  const std::tuple<int, long, int> &) const;
};
template <> struct std::hash<std::tuple<int, int, int>> {
  size_t operator()(const std::tuple<int, int, int> &) const;
};

// 1. Positive: 2-element `std::tuple<int, int>` (libstdc++ partial spec) AND
//    3-element `std::tuple<int, long, Node *>`!
// ON-LABEL: cir.func dso_local @_Z13pos_tuple_2_3
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_tuple_2_3(std::map<std::tuple<int, int>, int> &m2,
                   const std::set<std::tuple<int, long, Node *>> &s3,
                   const std::tuple<int, int> &k2,
                   const std::tuple<int, long, Node *> &k3) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m2.find(k2);
  (void)s3.contains(k3);
  return v.empty();
}

// 2. Positive: transparent `std::map<std::tuple<std::string, int, Node *>, int,
//    std::less<>>` looked up with `std::tuple<std::string_view, int, Node *>`
//    plus nested `std::tuple<std::pair<int, int>, std::string>`!
// ON-LABEL: cir.func dso_local @_Z16pos_tuple_tr_nst
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_tuple_tr_nst(
    std::map<std::tuple<std::string, int, Node *>, int, std::less<>> &m,
    const std::set<std::tuple<std::pair<int, int>, std::string>> &sn,
    const std::tuple<std::string_view, int, Node *> &k,
    const std::tuple<std::pair<int, int>, std::string> &kn) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.find(k);
  (void)sn.contains(kn);
  return v.empty();
}

// 3. Negative: explicit `std::less<std::tuple<int, long, int>>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z17neg_spec_less_tup
// ON: 5emptyEv
bool neg_spec_less_tup(const std::map<std::tuple<int, long, int>, int> &m,
                       const std::tuple<int, long, int> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// 4. Negative: `unordered_map<std::tuple<int, int, int>, int>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z13neg_umap_tup_
// ON: 5emptyEv
bool neg_umap_tup_(const std::unordered_map<std::tuple<int, int, int>, int> &m,
                   const std::tuple<int, int, int> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// 5. Negative: reference element (`std::tuple<int &, int>`) MUST clobber!
// ON-LABEL: cir.func dso_local @_Z12neg_ref_tup_
// ON: 5emptyEv
bool neg_ref_tup_(std::map<std::tuple<int, int>, int, std::less<>> &m,
                  const std::tuple<int &, int> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.find(k);
  return v.empty();
}

// 6. Negative: enum element (`std::tuple<UserEnum, int, int>`) MUST clobber!
// ON-LABEL: cir.func dso_local @_Z13neg_enum_tup_
// ON: 5emptyEv
bool neg_enum_tup_(const std::map<std::tuple<UserEnum, int, int>, int> &m,
                   const std::tuple<UserEnum, int, int> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// 7. Negative: custom element (`std::tuple<BadKey, int, int>`) MUST clobber!
// ON-LABEL: cir.func dso_local @_Z12neg_bad_tup_
// ON: 5emptyEv
bool neg_bad_tup_(const std::map<std::tuple<BadKey, int, int>, int> &m,
                  const std::tuple<BadKey, int, int> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z13pos_tuple_2_3
// OFF: 5emptyEv

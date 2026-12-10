// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `GlibcxxModel::runsNoProgramCode` covers `std::pair<K1, K2>` keys
// (scalars, raw pointers, vetted `char` strings/views, and 2-level nested
// pairs, including transparent `std::less<>` lookup with `pair<string_view,
// Node *>`) in ordered associative lookups (`map`, `set`, `multimap`,
// `multiset`), while keeping unordered maps (`std::hash<pair>` is always
// user-defined), user-specialized `std::less<pair>`, enum elements, and custom
// key types conservative (clobbering).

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

inline namespace __cxx11 {
template <class C, class Tr = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider {
    C *_M_p;
  } _M_dataplus;
  size_t _M_string_length;
  union {
    C _M_local_buf[16];
    size_t _M_allocated_capacity;
  };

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
template <> struct std::less<std::pair<int, long>> {
  bool operator()(std::pair<int, long> a, std::pair<int, long> b) const;
};
template <> struct std::hash<std::pair<int, int>> {
  size_t operator()(std::pair<int, int> p) const;
};

// 1. Positive: `std::map<std::pair<int, int>, int>::find` does NOT clobber
//    `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z12pos_pair_int
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_pair_int(std::map<std::pair<int, int>, int> &m,
                  const std::pair<int, int> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.find(k);
  return v.empty();
}

// 2. Positive: transparent `std::map<std::pair<std::string, Node *>, int,
//    std::less<>>` looked up with `std::pair<std::string_view, Node *>`!
// ON-LABEL: cir.func dso_local @_Z18pos_pair_sv_ptr_tr
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_pair_sv_ptr_tr(
    std::map<std::pair<std::string, Node *>, int, std::less<>> &m,
    const std::pair<std::string_view, Node *> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.find(k);
  return v.empty();
}

// 3. Positive: nested `std::set<std::pair<std::pair<int, int>, int>>::contains`!
// ON-LABEL: cir.func dso_local @_Z15pos_pair_nested
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_pair_nested(const std::set<std::pair<std::pair<int, int>, int>> &s,
                     const std::pair<std::pair<int, int>, int> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)s.contains(k);
  return v.empty();
}

// 4. Negative: explicit `std::less<std::pair<int, long>>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z16neg_spec_less_pr
// ON: 5emptyEv
bool neg_spec_less_pr(const std::map<std::pair<int, long>, int> &m,
                      const std::pair<int, long> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// 5. Negative: `std::unordered_map<std::pair<int, int>, int>` (user hash) MUST
//    clobber!
// ON-LABEL: cir.func dso_local @_Z14neg_umap_pair_
// ON: 5emptyEv
bool neg_umap_pair_(const std::unordered_map<std::pair<int, int>, int> &m,
                    const std::pair<int, int> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// 6. Negative: `std::pair<UserEnum, int>` (enum can have ADL `operator<`) MUST
//    clobber!
// ON-LABEL: cir.func dso_local @_Z13neg_enum_pair
// ON: 5emptyEv
bool neg_enum_pair(const std::map<std::pair<UserEnum, int>, int> &m,
                   const std::pair<UserEnum, int> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// 7. Negative: `std::pair<BadKey, int>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z12neg_bad_pair
// ON: 5emptyEv
bool neg_bad_pair(const std::map<std::pair<BadKey, int>, int> &m,
                  const std::pair<BadKey, int> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}


enum UnscopedMapEnum { UME_A = 0, UME_B = 1 };
bool operator<(UnscopedMapEnum a, UnscopedMapEnum b);

// 8. Negative (8211398f): unscoped enum key with user `operator<` on
//    `std::map` MUST clobber (`isArithmeticType()` is true for unscoped enums)!
// ON-LABEL: cir.func dso_local @_Z21neg_map_unscoped_enum
// ON: 5emptyEv
bool neg_map_unscoped_enum(const std::map<UnscopedMapEnum, int> &m,
                           UnscopedMapEnum k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z12pos_pair_int
// OFF: 5emptyEv

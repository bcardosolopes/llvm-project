// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -DTEST_GLIBCXX_DEBUG=1 -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=DBG
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `--cir-map-lookup-opt` (off by default) on vetted
// `std::unordered_map` and `std::map` (both `libstdc++`-style and
// `libc++`-style iterator/node shapes):
// 1. Fuses `contains(k)` + `at(k)`, `count(k)` + `operator[](k)`, and
//    early-exit `!contains(k)` + `at(k)` into a single `find(k)` lookup.
// 2. Refuses custom hasher, custom comparator, `std::multimap`, floating-point
//    keys, mutating fall-through `then`-region (`erase`), opaque calls, and
//    `optnone` functions.

namespace std {
using size_t = __SIZE_TYPE__;

template <class T1, class T2> struct pair {
  T1 first;
  T2 second;
};

template <class T> struct allocator {};
template <class C> struct char_traits {};
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  const C *p_ = nullptr;
  size_t n_ = 0;
};
using string = basic_string<char>;
template <class C, class Traits = char_traits<C>>
class basic_string_view {
  const C *p_ = nullptr;
  size_t n_ = 0;
};
using string_view = basic_string_view<char>;
template <class T> struct hash;
template <> struct hash<int> { size_t operator()(int x) const noexcept { return static_cast<size_t>(x); } };
template <> struct hash<double> { size_t operator()(double x) const noexcept { return static_cast<size_t>(x); } };
template <> struct hash<string> { size_t operator()(const string &) const noexcept { return 0; } };
template <> struct hash<string_view> { size_t operator()(const string_view &) const noexcept { return 0; } };
template <class T> struct equal_to { bool operator()(const T &a, const T &b) const { return a == b; } };
template <class T> struct less { bool operator()(const T &a, const T &b) const { return a < b; } };

void __throw_out_of_range(const char *);

namespace __detail {
template <class V> struct _Hash_node { V val; };

template <class V> struct _Node_const_iterator {
  _Hash_node<V> *_M_cur;
  const V *operator->() const noexcept { return &_M_cur->val; }
};

template <class V> struct _Node_iterator {
  _Hash_node<V> *_M_cur;
  V *operator->() const noexcept { return &_M_cur->val; }
};

template <class V>
bool operator==(const _Node_const_iterator<V> &a,
                const _Node_const_iterator<V> &b) noexcept {
  return a._M_cur == b._M_cur;
}
} // namespace __detail

#ifdef TEST_GLIBCXX_DEBUG
inline namespace __debug {
#endif
template <class K, class V, class Hash = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<pair<const K, V>>>
class unordered_map {
  using P = pair<const K, V>;
  using CIt = __detail::_Node_const_iterator<P>;
  using It = __detail::_Node_iterator<P>;
  __detail::_Hash_node<P> *head_ = nullptr;

public:
  CIt find(const K &k) const;
  CIt end() const noexcept { return CIt{nullptr}; }
  It find_mut(const K &k);
  void erase(const K &k);

  bool contains(const K &k) const {
    return !(find(k) == end());
  }

  size_t count(const K &k) const {
    return (find(k) == end()) ? 0 : 1;
  }

  const V &at(const K &k) const {
    CIt it = find(k);
    if (it == end())
      __throw_out_of_range("unordered_map::at");
    return it->second;
  }

  V &operator[](const K &k) {
    It it = find_mut(k);
    return it->second;
  }
};
#ifdef TEST_GLIBCXX_DEBUG
} // namespace __debug
#endif

struct __tree_node_base { __tree_node_base *left; };
template <class V> struct __tree_node : __tree_node_base {
  V val;
  const V *__get_value() const noexcept { return &val; }
};

template <class V> struct __map_const_iterator {
  const __tree_node_base *__ptr_;
};

template <class V>
bool operator!=(const __map_const_iterator<V> &a,
                const __map_const_iterator<V> &b) noexcept {
  return a.__ptr_ != b.__ptr_;
}

template <class K, class V, class Comp = less<K>,
          class Alloc = allocator<pair<const K, V>>>
class map {
  using P = pair<const K, V>;
  using CIt = __map_const_iterator<P>;
  __tree_node_base end_node_{nullptr};

public:
  CIt find(const K &k) const;
  CIt end() const noexcept { return CIt{&end_node_}; }
  void erase(const K &k);

  bool contains(const K &k) const {
    return find(k) != end();
  }

  const V &at(const K &k) const {
    CIt it = find(k);
    if (!(it != end()))
      __throw_out_of_range("map::at");
    const auto *nd = static_cast<const __tree_node<P> *>(it.__ptr_);
    return nd->__get_value()->second;
  }
};

template <class K, class V, class Comp = less<K>,
          class Alloc = allocator<pair<const K, V>>>
class multimap {
  using P = pair<const K, V>;
  using CIt = __map_const_iterator<P>;
  __tree_node_base end_node_{nullptr};

public:
  CIt find(const K &k) const;
  CIt end() const noexcept { return CIt{&end_node_}; }
  bool contains(const K &k) const { return find(k) != end(); }
  const V &at(const K &k) const {
    CIt it = find(k);
    const auto *nd = static_cast<const __tree_node<P> *>(it.__ptr_);
    return nd->__get_value()->second;
  }
};
} // namespace std

struct CustomHash {
  std::size_t operator()(int x) const;
};
struct CustomLess {
  bool operator()(int a, int b) const;
};
void opaque();

// 1. Positive: `unordered_map` `contains` + `at` fused into single `find`.
// ON-LABEL: cir.func dso_local @_Z16umap_contains_at
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON-NOT: cir.call {{.*}}2atE
// ON: cir.call @_ZNKSt13unordered_mapIiiSt4hashIiESt8equal_toIiESaISt4pairIKiiEEE4findERS5_
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON-NOT: cir.call {{.*}}2atE
// ON: cir.return
// DBG-LABEL: cir.func dso_local @_Z16umap_contains_at
// DBG: cir.call {{.*}}__debug13unordered_map{{.*}}contains
// DBG: cir.call {{.*}}__debug13unordered_map{{.*}}2atE
// OFF-LABEL: cir.func dso_local @_Z16umap_contains_at
// OFF: cir.call {{.*}}contains
// OFF: cir.call {{.*}}2atE
int umap_contains_at(const std::unordered_map<int, int> &m, int k) {
  if (m.contains(k))
    return m.at(k);
  return -1;
}

// 2. Positive: `unordered_map` `count` + `operator[]` fused (`const_iterator`
//    -> `iterator` verified single-pointer layout).
// ON-LABEL: cir.func dso_local @_Z14umap_count_sub
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5count
// ON-NOT: cir.call {{.*}}ixE
// ON: cir.call @_ZNKSt13unordered_mapIiiSt4hashIiESt8equal_toIiESaISt4pairIKiiEEE4findERS5_
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5count
// ON-NOT: cir.call {{.*}}ixE
// ON: cir.return
int umap_count_sub(std::unordered_map<int, int> &m, int k) {
  if (m.count(k))
    return m[k];
  return -1;
}

// 3. Positive: `std::map` `contains` + `at` (libc++ `__tree_node::__get_value`
//    shape + early-exit `!contains`).
// ON-LABEL: cir.func dso_local @_Z14map_early_exit
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON-NOT: cir.call {{.*}}2atE
// ON: cir.call @_ZNKSt3mapIiiSt4lessIiESaISt4pairIKiiEEE4findERS3_
// ON-NOT: cir.func
// ON: __get_value
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON-NOT: cir.call {{.*}}2atE
// ON: cir.return
int map_early_exit(const std::map<int, int> &m, int k) {
  if (!m.contains(k))
    return -1;
  return m.at(k);
}

// 4. Negative: custom hasher MUST stay untouched!
// ON-LABEL: cir.func dso_local @_Z16custom_hash_kept
// ON: contains
// ON: 2atE
int custom_hash_kept(const std::unordered_map<int, int, CustomHash> &m, int k) {
  if (m.contains(k))
    return m.at(k);
  return -1;
}

// 5. Negative: custom comparator MUST stay untouched!
// ON-LABEL: cir.func dso_local @_Z16custom_less_kept
// ON: contains
// ON: 2atE
int custom_less_kept(const std::map<int, int, CustomLess> &m, int k) {
  if (m.contains(k))
    return m.at(k);
  return -1;
}

// 6. Negative: `std::multimap` MUST stay untouched!
// ON-LABEL: cir.func dso_local @_Z13multimap_kept
// ON: contains
// ON: 2atE
int multimap_kept(const std::multimap<int, int> &m, int k) {
  if (m.contains(k))
    return m.at(k);
  return -1;
}

// 7. Negative: floating-point key MUST stay untouched!
// ON-LABEL: cir.func dso_local @_Z15double_key_kept
// ON: contains
// ON: 2atE
int double_key_kept(const std::unordered_map<double, int> &m, double k) {
  if (m.contains(k))
    return m.at(k);
  return -1;
}

// 8. Negative: `erase` inside fall-through `then` of `else`-exits guard MUST
//    NOT fuse!
// ON-LABEL: cir.func dso_local @_Z22fallthrough_erase_kept
// ON: contains
// ON: 2atE
int fallthrough_erase_kept(std::unordered_map<int, int> &m, int k) {
  if (m.contains(k)) {
    m.erase(k);
  } else {
    return -1;
  }
  return m.at(k);
}

// 9. Negative: opaque call between guard and `at` MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z11opaque_kept
// ON: contains
// ON: 2atE
int opaque_kept(const std::unordered_map<int, int> &m, int k) {
  if (m.contains(k)) {
    opaque();
    return m.at(k);
  }
  return -1;
}

// 10. Negative: `optnone` MUST stay untouched!
// ON-LABEL: cir.func {{.*}}@_Z12optnone_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}2atE
__attribute__((optnone))
int optnone_kept(const std::unordered_map<int, int> &m, int k) {
  if (m.contains(k))
    return m.at(k);
  return -1;
}

// 11. Wave 20 positive: vetted `std::string` key `contains` + `at` fused!
// ON-LABEL: cir.func dso_local @_Z11umap_str_at
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON-NOT: cir.call {{.*}}2atE
// ON: cir.call {{.*}}4findE
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON-NOT: cir.call {{.*}}2atE
// ON: cir.return
int umap_str_at(const std::unordered_map<std::string, int> &m,
                const std::string &k) {
  if (m.contains(k))
    return m.at(k);
  return -1;
}

// 12. Wave 20 positive: vetted `std::string_view` key on `std::map` fused!
// ON-LABEL: cir.func dso_local @_Z9map_sv_at
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON-NOT: cir.call {{.*}}2atE
// ON: cir.call {{.*}}4findE
// ON-NOT: cir.func
// ON: __get_value
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON-NOT: cir.call {{.*}}2atE
// ON: cir.return
int map_sv_at(const std::map<std::string_view, int> &m, std::string_view k) {
  if (m.contains(k))
    return m.at(k);
  return -1;
}

// 13. Wave 20 negative: `std::basic_string` with custom `char_traits` MUST be
//     refused!
struct CustomTraits {};
namespace std {
template <> struct hash<basic_string<char, CustomTraits>> {
  size_t operator()(const basic_string<char, CustomTraits> &) const;
};
} // namespace std
// ON-LABEL: cir.func dso_local @_Z18custom_traits_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}2atE
int custom_traits_kept(
    const std::unordered_map<std::basic_string<char, CustomTraits>, int> &m,
    const std::basic_string<char, CustomTraits> &k) {
  if (m.contains(k))
    return m.at(k);
  return -1;
}

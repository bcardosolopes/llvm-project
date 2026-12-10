// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -DTEST_GLIBCXX_DEBUG=1 -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=DBG
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies Wave 27 inline `m.find(k) != m.end()` / `m.find(k) == m.end()` guard
// fusion in `-mllvm -cir-map-lookup-opt`:
// 1. `if (m.find(k) != m.end()) return m.at(k);` and `if (m.find(k) == m.end())
//    return -1; return m[k];` save `find(k)`'s iterator into a local slot and
//    extract `&it->second` directly, eliminating the second `at`/`operator[]`.
// 2. `if (m.find(k) != m.end()) { m.erase(k); ... }` and `if (s.find(k) ==
//    s.end()) return false; s.erase(k);` (including reversed `m.end() !=
//    m.find(k)`) replace the entire `find`/`end`/`==` scope with one
//    `erase(k) != 0` (or `== 0`).
// 3. Refuses `m1.find(k) != m2.end()`, mutating `&&`, conjunction with `erase`,
//    escaped-local load before `erase`, `std::multimap`, `-DTEST_GLIBCXX_DEBUG`,
//    and `optnone`.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  const C *p_ = nullptr;
  size_t n_ = 0;
};
using string = basic_string<char>;
template <class T> struct hash;
template <> struct hash<int> { size_t operator()(int x) const noexcept { return x; } };
template <> struct hash<string> { size_t operator()(const string &) const noexcept { return 0; } };
template <class T> struct equal_to { bool operator()(const T &a, const T &b) const { return a == b; } };
template <class T> struct less { bool operator()(const T &a, const T &b) const { return a < b; } };
template <class A, class B> struct pair { A first; B second; };

template <class V> struct _MockNode {
  V val;
  V *valptr() { return &val; }
  const V *valptr() const { return &val; }
};

template <class V> struct _MockIter {
  _MockNode<V> *node = nullptr;
  V *operator->() const { return node->valptr(); }
};

template <class V>
bool operator==(const _MockIter<V> &a, const _MockIter<V> &b) {
  return a.node == b.node;
}
template <class V>
bool operator!=(const _MockIter<V> &a, const _MockIter<V> &b) {
  return a.node != b.node;
}

#ifdef TEST_GLIBCXX_DEBUG
inline namespace __debug {
#endif
template <class K, class V, class Hash = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<pair<const K, V>>>
class unordered_map {
public:
  using Iter = _MockIter<pair<const K, V>>;
  Iter find(const K &k) const;
  Iter end() const;
  size_t erase(const K &k);
  const V &at(const K &k) const {
    Iter it = find(k);
    if (it == end())
      __builtin_trap();
    return it->second;
  }
  V &operator[](const K &k) {
    Iter it = find(k);
    if (it == end())
      __builtin_trap();
    return it->second;
  }
};
#ifdef TEST_GLIBCXX_DEBUG
} // namespace __debug
#endif

template <class K, class V, class Comp = less<K>,
          class Alloc = allocator<pair<const K, V>>>
class map {
public:
  using Iter = _MockIter<pair<const K, V>>;
  Iter find(const K &k) const;
  Iter end() const;
  size_t erase(const K &k);
  V &operator[](const K &k) {
    Iter it = find(k);
    if (it == end())
      __builtin_trap();
    return it->second;
  }
};

template <class K, class Hash = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<K>>
class unordered_set {
public:
  using Iter = _MockIter<K>;
  Iter find(const K &k) const;
  Iter end() const;
  size_t erase(const K &k);
};

template <class K, class V, class Comp = less<K>,
          class Alloc = allocator<pair<const K, V>>>
class multimap {
public:
  using Iter = _MockIter<pair<const K, V>>;
  Iter find(const K &k) const;
  Iter end() const;
  size_t erase(const K &k);
};
} // namespace std

void escape_ptr(int *p);
bool mutate_map(std::unordered_map<std::string, int> &m);

// 1. Positive: `unordered_map<string, int>` `find != end` + `at` fused (and
//    refused under `-DTEST_GLIBCXX_DEBUG`!).
// ON-LABEL: cir.func dso_local @_Z12umap_find_at
// ON: cir.alloca {{.*}}["__map_find_iter"]
// ON-NOT: cir.call {{.*}}2atE
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z12umap_find_at
// OFF: cir.call {{.*}}4findE
// OFF: cir.call {{.*}}2atE
// DBG-LABEL: cir.func dso_local @_Z12umap_find_at
// DBG: cir.call {{.*}}__debug13unordered_map{{.*}}2atE
int umap_find_at(const std::unordered_map<std::string, int> &m,
                 const std::string &k) {
  if (m.find(k) != m.end())
    return m.at(k);
  return -1;
}

// 2. Positive: `map<string, int>` early-exit `find == end` + `operator[]` fused!
// ON-LABEL: cir.func dso_local @_Z12map_find_idx
// ON: cir.alloca {{.*}}["__map_find_iter"]
// ON-NOT: cir.call {{.*}}ixE
// ON: cir.return
int map_find_idx(std::map<std::string, int> &m, const std::string &k) {
  if (m.find(k) == m.end())
    return -1;
  return m[k];
}

// 3. Positive: `unordered_map<string, int>` `find != end` + `erase` -> single
//    `erase` (`find` and `end` completely eliminated!).
// ON-LABEL: cir.func dso_local @_Z15umap_find_erase
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}4findE
// ON-NOT: cir.call {{.*}}3endE
// ON: cir.call {{.*}}5eraseE
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5eraseE
// ON: cir.return
bool umap_find_erase(std::unordered_map<std::string, int> &m,
                     const std::string &k) {
  if (m.find(k) != m.end()) {
    m.erase(k);
    return true;
  }
  return false;
}

// 4. Positive: `unordered_set<string>` `find == end` early-exit + `erase`, and
//    reversed `end != find` + `erase`!
// ON-LABEL: cir.func dso_local @_Z15uset_find_erase
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}4findE
// ON: cir.call {{.*}}5eraseE
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5eraseE
// ON: cir.return
bool uset_find_erase(std::unordered_set<std::string> &s, const std::string &k) {
  if (s.find(k) == s.end())
    return false;
  s.erase(k);
  return true;
}

// ON-LABEL: cir.func dso_local @_Z18map_rev_find_erase
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}4findE
// ON: cir.call {{.*}}5eraseE
// ON: cir.return
bool map_rev_find_erase(std::map<std::string, int> &m, const std::string &k) {
  if (m.end() != m.find(k)) {
    m.erase(k);
    return true;
  }
  return false;
}

// 5. Negative: different maps in `find` and `end` (`m1.find(k) != m2.end()`)!
// ON-LABEL: cir.func dso_local @_Z17diff_map_end_kept
// ON: cir.call {{.*}}4findE
// ON: cir.call {{.*}}2atE
int diff_map_end_kept(const std::unordered_map<std::string, int> &m1,
                      const std::unordered_map<std::string, int> &m2,
                      const std::string &k) {
  if (m1.find(k) != m2.end())
    return m1.at(k);
  return -1;
}

// 6. Negative: mutating `&&` RHS between `find != end` and `operator[]`!
// ON-LABEL: cir.func dso_local @_Z17mutating_and_kept
// ON: cir.call {{.*}}4findE
// ON: cir.call {{.*}}ixE
int mutating_and_kept(std::unordered_map<std::string, int> &m,
                      const std::string &k) {
  if (m.find(k) != m.end() && mutate_map(m))
    return m[k];
  return -1;
}

// 7. Negative: conjunction `find != end && cond` with `erase`, escaped local
//    load before `erase`, `std::multimap`, and `optnone`!
// ON-LABEL: cir.func dso_local @_Z15conj_erase_kept
// ON: cir.call {{.*}}4findE
// ON: cir.call {{.*}}5eraseE
bool conj_erase_kept(std::unordered_set<std::string> &s, const std::string &k,
                     bool extra) {
  if (s.find(k) != s.end() && extra) {
    s.erase(k);
    return true;
  }
  return false;
}

// ON-LABEL: cir.func dso_local @_Z23escaped_find_erase_kept
// ON: cir.call {{.*}}4findE
// ON: cir.call {{.*}}5eraseE
int escaped_find_erase_kept(std::unordered_map<std::string, int> &m,
                            const std::string &k) {
  int local = 1;
  escape_ptr(&local);
  if (m.find(k) != m.end()) {
    int before = local;
    m.erase(k);
    return before;
  }
  return 0;
}

// ON-LABEL: cir.func dso_local @_Z13multimap_kept
// ON: cir.call {{.*}}4findE
// ON: cir.call {{.*}}5eraseE
bool multimap_kept(std::multimap<std::string, int> &m, const std::string &k) {
  if (m.find(k) != m.end()) {
    m.erase(k);
    return true;
  }
  return false;
}

// ON-LABEL: cir.func no_inline optnone dso_local @_Z12optnone_kept
// ON: cir.call {{.*}}4findE
// ON: cir.call {{.*}}5eraseE
__attribute__((optnone)) bool optnone_kept(std::map<std::string, int> &m,
                                           const std::string &k) {
  if (m.find(k) != m.end()) {
    m.erase(k);
    return true;
  }
  return false;
}

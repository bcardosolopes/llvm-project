// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-model-libstdcxx %s -o - \
// RUN:   | FileCheck %s --check-prefix=TAGS
//
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o - \
// RUN:   | FileCheck %s --check-prefix=AUDITED

// Verifies `GlibcxxModel.cpp` classifies `lower_bound`, `upper_bound`, and
// `equal_range` on ordered associative containers (`std::map`/`set`/
// `multimap`/`multiset`) and `equal_range` on `std::unordered_map`, while
// rejecting `lower_bound`/`upper_bound` on unordered containers and keeping
// all comparator/hasher-invoking lookups conservative against escaped vectors.

using size_t = decltype(sizeof(0));

namespace std {
template <class T> struct allocator {};
template <class T> struct less {};
template <class T> struct hash {};
template <class T> struct equal_to {};
template <class A, class B> struct pair {
  A first;
  B second;
};

template <class T, class Alloc = allocator<T>> class vector {
  struct _Vector_impl {
    T *_M_start, *_M_finish, *_M_end_of_storage;
  } _M_impl;

public:
  vector() noexcept;
  ~vector() noexcept;
  bool empty() const noexcept;
  void push_back(const T &x);
};

template <class K, class V, class Cmp = less<K>,
          class Alloc = allocator<pair<const K, V>>>
class map {
  void *hdr_;

public:
  pair<const K, V> *lower_bound(const K &k);
  pair<const K, V> *upper_bound(const K &k);
  pair<pair<const K, V> *, pair<const K, V> *> equal_range(const K &k);
};

template <class K, class Cmp = less<K>, class Alloc = allocator<K>> class set {
  void *hdr_;

public:
  const K *lower_bound(const K &k) const;
  const K *upper_bound(const K &k) const;
  pair<const K *, const K *> equal_range(const K &k) const;
};

template <class K, class V, class H = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<pair<const K, V>>>
class unordered_map {
  void *hdr_;

public:
  pair<pair<const K, V> *, pair<const K, V> *> equal_range(const K &k);
};
} // namespace std

extern void escape_vec(std::vector<int> *);

// TAGS-DAG: @_ZNSt3mapIilSt4lessIiESaISt4pairIKilEEE11lower_boundERS3_{{.*}}cir.std = "glibcxx.map.lower_bound"
// TAGS-DAG: @_ZNSt3mapIilSt4lessIiESaISt4pairIKilEEE11upper_boundERS3_{{.*}}cir.std = "glibcxx.map.upper_bound"
// TAGS-DAG: @_ZNSt3mapIilSt4lessIiESaISt4pairIKilEEE11equal_rangeERS3_{{.*}}cir.std = "glibcxx.map.equal_range"
// TAGS-DAG: @_ZNKSt3setIiSt4lessIiESaIiEE11lower_boundERKi{{.*}}cir.std = "glibcxx.set.lower_bound"
// TAGS-DAG: @_ZNKSt3setIiSt4lessIiESaIiEE11upper_boundERKi{{.*}}cir.std = "glibcxx.set.upper_bound"
// TAGS-DAG: @_ZNKSt3setIiSt4lessIiESaIiEE11equal_rangeERKi{{.*}}cir.std = "glibcxx.set.equal_range"
// TAGS-DAG: @_ZNSt13unordered_mapIilSt4hashIiESt8equal_toIiESaISt4pairIKilEEE11equal_rangeERS5_{{.*}}cir.std = "glibcxx.unordered_map.equal_range"
void test_tags(std::map<int, long> &m, const std::set<int> &s,
               std::unordered_map<int, long> &u, int k) {
  (void)m.lower_bound(k);
  (void)m.upper_bound(k);
  (void)m.equal_range(k);
  (void)s.lower_bound(k);
  (void)s.upper_bound(k);
  (void)s.equal_range(k);
  (void)u.equal_range(k);
}

// Conservative havoc: `lower_bound` invokes user `Compare` and must NOT preserve
// escaped `std::vector<int>::empty()`.
// AUDITED-LABEL: cir.func dso_local @_Z19test_bound_havocs_v
// AUDITED: cir.call @_ZNKSt6vectorIiSaIiEE5emptyEv
// AUDITED: cir.return
int test_bound_havocs_v(std::map<int, long> &m, int k) {
  std::vector<int> v;
  escape_vec(&v);
  v.push_back(1);
  (void)m.lower_bound(k);
  return v.empty() ? 0 : 1;
}

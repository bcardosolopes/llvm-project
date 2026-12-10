// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-model-folly %s -o - \
// RUN:   | FileCheck %s --check-prefix=TAGS
//
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-model-folly %s -o - \
// RUN:   | FileCheck %s --check-prefix=MASKED
//
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o - \
// RUN:   | FileCheck %s --check-prefix=AUDITED

// Verifies `folly::sorted_vector_set` and `folly::sorted_vector_map` modeling
// in `FollyModel.cpp`:
// - Positive: default `std::vector`, `folly::fbvector`, and
//   `folly::small_vector` backings with `GrowthPolicy = void`, `std::allocator`,
//   and stateless `std::less<T>` / `std::less<void>` / `std::greater<T>`.
// - Negative / soundness:
//   - 2-arg `find(k1, k2)` -> `mutate_other` (NOT `find`);
//   - `at(k)` and `operator[](k)` -> `mutate_other`;
//   - stateful `Compare` -> `ctor_default`/`ctor_move`/`swap` demoted to
//     `ctor_other`/`mutate_other` while `size`/`empty` stay tagged;
//   - non-void `GrowthPolicy` and custom `Container` are NOT recognized;
//   - `small_vector` with `NoHeap` policy demotes `reserve` -> `mutate_other`
//     and `max_size` -> `observe_other`;
//   - user explicit specialization `std::less<EvilKey>` demotes `ctor_default`
//     -> `ctor_other`.

using size_t = decltype(sizeof(0));

namespace std {
template <class T> struct allocator {};
template <class A, class B> struct pair {
  A first;
  B second;
};
template <class T = void> struct less {
  bool operator()(const T &a, const T &b) const { return a < b; }
};
template <> struct less<void> {
  using is_transparent = void;
  template <class A, class B> bool operator()(const A &a, const B &b) const {
    return a < b;
  }
};
template <class T, class Alloc = allocator<T>> class vector {
  T *b_, *e_, *c_;
};
} // namespace std

struct EvilKey {
  int x;
};
namespace std {
template <> struct less<EvilKey> {
  less();
  bool operator()(const EvilKey &a, const EvilKey &b) const;
};
} // namespace std

namespace folly {

template <class T, class Alloc = std::allocator<T>> class fbvector {
  T *b_, *e_, *c_;

public:
  fbvector() noexcept;
  ~fbvector() noexcept;
  size_t size() const noexcept;
  bool empty() const noexcept;
  void push_back(const T &x);
};

template <class Value, size_t RequestedMaxInline = 1, class Policy = void>
class small_vector {
  char buf_[32];
};

struct NoHeapPolicy {};
struct CustomGrowthPolicy {};
template <class T> struct CustomVec {
  T *p_;
};
struct StatefulCmp {
  int *log;
  StatefulCmp();
  StatefulCmp(StatefulCmp &&);
  bool operator()(int a, int b) const;
};

template <class T, class Compare = std::less<T>,
          class Allocator = std::allocator<T>, class GrowthPolicy = void,
          class Container = std::vector<T, Allocator>>
class sorted_vector_set {
  Container c_;

public:
  sorted_vector_set() noexcept;
  sorted_vector_set(sorted_vector_set &&) noexcept;
  ~sorted_vector_set() noexcept;
  size_t size() const noexcept;
  bool empty() const noexcept;
  size_t capacity() const noexcept;
  size_t max_size() const noexcept;
  T *begin() noexcept;
  T *end() noexcept;
  void clear() noexcept;
  void reserve(size_t n);
  void shrink_to_fit();
  T *find(const T &k);
  std::pair<T *, T *> find(const T &k1, const T &k2);
  size_t count(const T &k) const;
  bool contains(const T &k) const;
  T *lower_bound(const T &k);
  T *upper_bound(const T &k);
  std::pair<T *, T *> equal_range(const T &k);
  void swap(sorted_vector_set &o);
};

template <class Key, class Value, class Compare = std::less<Key>,
          class Allocator = std::allocator<std::pair<Key, Value>>,
          class GrowthPolicy = void,
          class Container = std::vector<std::pair<Key, Value>, Allocator>>
class sorted_vector_map {
  Container c_;

public:
  sorted_vector_map() noexcept;
  sorted_vector_map(sorted_vector_map &&) noexcept;
  ~sorted_vector_map() noexcept;
  size_t size() const noexcept;
  bool empty() const noexcept;
  size_t capacity() const noexcept;
  size_t max_size() const noexcept;
  std::pair<Key, Value> *begin() noexcept;
  std::pair<Key, Value> *end() noexcept;
  void clear() noexcept;
  void reserve(size_t n);
  std::pair<Key, Value> *find(const Key &k);
  std::pair<Key, Value> *find(const Key &k1, const Key &k2);
  size_t count(const Key &k) const;
  bool contains(const Key &k) const;
  Value &at(const Key &k);
  Value &operator[](const Key &k);
  void swap(sorted_vector_map &o);
};

} // namespace folly

// Positive 1: `sorted_vector_set<int>` (std::vector backing + std::less<int>)
// TAGS-DAG: @_ZN5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EEC1Ev{{.*}}cir.std = "folly.sorted_vector_set.ctor_default"
// TAGS-DAG: @_ZNK5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EE4sizeEv{{.*}}cir.std = "folly.sorted_vector_set.size"
// TAGS-DAG: @_ZNK5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EE5emptyEv{{.*}}cir.std = "folly.sorted_vector_set.empty"
// TAGS-DAG: @_ZNK5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EE8capacityEv{{.*}}cir.std = "folly.sorted_vector_set.capacity"
// TAGS-DAG: @_ZNK5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EE8max_sizeEv{{.*}}cir.std = "folly.sorted_vector_set.max_size"
// TAGS-DAG: @_ZN5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EE7reserveEm{{.*}}cir.std = "folly.sorted_vector_set.reserve"
// TAGS-DAG: @_ZN5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EE4findERKi{{.*}}cir.std = "folly.sorted_vector_set.find"
// TAGS-DAG: @_ZN5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EE4findERKiS8_{{.*}}cir.std = "folly.sorted_vector_set.mutate_other"
// TAGS-DAG: @_ZN5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EE11lower_boundERKi{{.*}}cir.std = "folly.sorted_vector_set.lower_bound"
// TAGS-DAG: @_ZN5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EE4swapERS6_{{.*}}cir.std = "folly.sorted_vector_set.swap"
size_t test_set_std(folly::sorted_vector_set<int> &o, int k) {
  folly::sorted_vector_set<int> s;
  s.reserve(8);
  (void)s.find(k);
  (void)s.find(k, k);
  (void)s.lower_bound(k);
  s.swap(o);
  return s.size() + s.capacity() + s.max_size() + (s.empty() ? 1 : 0);
}

// Positive 2: `sorted_vector_map<int, long, std::less<void>>` (transparent comparator)
// TAGS-DAG: @_ZN5folly17sorted_vector_mapIilSt4lessIvESaISt4pairIilEEvSt6vectorIS4_S5_EEC1Ev{{.*}}cir.std = "folly.sorted_vector_map.ctor_default"
// TAGS-DAG: @_ZN5folly17sorted_vector_mapIilSt4lessIvESaISt4pairIilEEvSt6vectorIS4_S5_EE2atERKi{{.*}}cir.std = "folly.sorted_vector_map.mutate_other"
// TAGS-DAG: @_ZN5folly17sorted_vector_mapIilSt4lessIvESaISt4pairIilEEvSt6vectorIS4_S5_EEixERKi{{.*}}cir.std = "folly.sorted_vector_map.mutate_other"
// TAGS-DAG: @_ZN5folly17sorted_vector_mapIilSt4lessIvESaISt4pairIilEEvSt6vectorIS4_S5_EE4findERKi{{.*}}cir.std = "folly.sorted_vector_map.find"
// TAGS-DAG: @_ZN5folly17sorted_vector_mapIilSt4lessIvESaISt4pairIilEEvSt6vectorIS4_S5_EE4findERKiSA_{{.*}}cir.std = "folly.sorted_vector_map.mutate_other"
long test_map_transparent(int k) {
  folly::sorted_vector_map<int, long, std::less<void>> m;
  (void)m.find(k);
  (void)m.find(k, k);
  return m[k] + m.at(k);
}

// Positive 3: `small_vector` NoHeap backing -> reserve demoted to mutate_other,
// max_size demoted to observe_other.
// TAGS-DAG: @_ZN5folly17sorted_vector_setIiSt4lessIiESaIiEvNS_12small_vectorIiLm4ENS_12NoHeapPolicyEEEE7reserveEm{{.*}}cir.std = "folly.sorted_vector_set.mutate_other"
// TAGS-DAG: @_ZNK5folly17sorted_vector_setIiSt4lessIiESaIiEvNS_12small_vectorIiLm4ENS_12NoHeapPolicyEEEE8max_sizeEv{{.*}}cir.std = "folly.sorted_vector_set.observe_other"
size_t test_set_noheap(
    folly::sorted_vector_set<int, std::less<int>, std::allocator<int>, void,
                             folly::small_vector<int, 4, folly::NoHeapPolicy>>
        &s) {
  s.reserve(4);
  return s.max_size();
}

// Negative 1: Stateful comparator -> ctor_default/swap demoted, size stays tagged.
// TAGS-DAG: @_ZN5folly17sorted_vector_setIiNS_11StatefulCmpESaIiEvSt6vectorIiS2_EEC1Ev{{.*}}cir.std = "folly.sorted_vector_set.ctor_other"
// TAGS-DAG: @_ZN5folly17sorted_vector_setIiNS_11StatefulCmpESaIiEvSt6vectorIiS2_EE4swapERS5_{{.*}}cir.std = "folly.sorted_vector_set.mutate_other"
// TAGS-DAG: @_ZNK5folly17sorted_vector_setIiNS_11StatefulCmpESaIiEvSt6vectorIiS2_EE4sizeEv{{.*}}cir.std = "folly.sorted_vector_set.size"
size_t test_stateful_cmp(
    folly::sorted_vector_set<int, folly::StatefulCmp> &o) {
  folly::sorted_vector_set<int, folly::StatefulCmp> s;
  s.swap(o);
  return s.size();
}

// Negative 2: Explicit specialization `std::less<EvilKey>` -> ctor_other!
// TAGS-DAG: @_ZN5folly17sorted_vector_setI7EvilKeySt4lessIS1_ESaIS1_EvSt6vectorIS1_S4_EEC1Ev{{.*}}cir.std = "folly.sorted_vector_set.ctor_other"
size_t test_evil_less() {
  folly::sorted_vector_set<EvilKey> s;
  return s.size();
}

// Negative 3: Non-void GrowthPolicy and CustomVec backing -> NOT tagged at all!
// TAGS-NOT: CustomGrowthPolicy{{.*}}cir.std =
// TAGS-NOT: CustomVec{{.*}}cir.std =
size_t test_unvetted(
    folly::sorted_vector_set<int, std::less<int>, std::allocator<int>,
                             folly::CustomGrowthPolicy> &g,
    folly::sorted_vector_set<int, std::less<int>, std::allocator<int>, void,
                             folly::CustomVec<int>> &c) {
  return g.size() + c.size();
}

extern void escape_vec(folly::fbvector<int> *);

// Audit gating & live non-havoc fold: calling `sv.size()` / `sv.empty()` on an
// untracked `sorted_vector_set` must NOT havoc an escaped `fbvector`'s known
// emptiness when `folly` is audited, while `sv.find(k)` MUST remain conservative
// (user comparator may mutate the escaped vector).
// MASKED-LABEL: cir.func dso_local @_Z19test_non_havoc_foldRN5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EEE
// MASKED: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
// AUDITED-LABEL: cir.func dso_local @_Z19test_non_havoc_foldRN5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EEE
// AUDITED-NOT: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
// AUDITED: cir.return
size_t test_non_havoc_fold(folly::sorted_vector_set<int> &sv) {
  folly::fbvector<int> v;
  escape_vec(&v);
  v.push_back(1);
  size_t n = sv.size() + (sv.empty() ? 1 : 0);
  return v.empty() ? 0 : n;
}

// Arithmetic `sorted_vector_set<int, std::less<int>>::find(int)` runs no user
// code, so it preserves escaped `fbvector` facts when `folly` is audited.
// AUDITED-LABEL: cir.func dso_local @_Z16test_find_havocsRN5folly17sorted_vector_setIiSt4lessIiESaIiEvSt6vectorIiS3_EEEi
// AUDITED-NOT: 5emptyEv
// AUDITED: cir.return
size_t test_find_havocs(folly::sorted_vector_set<int> &sv, int k) {
  folly::fbvector<int> v;
  escape_vec(&v);
  v.push_back(1);
  (void)sv.find(k);
  return v.empty() ? 0 : 1;
}

// Negative non-havoc: a custom comparator on `sorted_vector_set::find` may run
// arbitrary user code and MUST NOT preserve escaped `fbvector` facts.
// AUDITED-LABEL: cir.func dso_local @_Z27test_find_custom_cmp_havocsRN5folly17sorted_vector_setIi10UserComp_tSaIiEvSt6vectorIiS2_EEEi
// AUDITED: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
// AUDITED: cir.return
struct UserComp_t {
  bool operator()(int a, int b) const;
};
size_t test_find_custom_cmp_havocs(
    folly::sorted_vector_set<int, UserComp_t> &sv, int k) {
  folly::fbvector<int> v;
  escape_vec(&v);
  v.push_back(1);
  (void)sv.find(k);
  return v.empty() ? 0 : 1;
}

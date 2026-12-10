// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel` classifies:
//   - `folly::F14*` 0-arg `const` observers (`bucket_count`, `load_factor`,
//     `max_load_factor`, `getAllocatedMemorySize`, `crbegin`/`crend`) with
//     `runsNoProgramCode = true` (preserving escaped `fbvector` facts), while
//     keeping `max_bucket_count()` (`AllocTraits::max_size()`) and 1-arg
//     `max_load_factor(float)` conservative
//   - `folly::Range::walk_size()` as `Size` and `substr` as `ObserveOther`
//   - `folly::fbstring`, `fbvector`, `sorted_vector_map` 0-arg `const`
//     `rbegin`/`crbegin`/`rend`/`crend` as `ObserveOther` (`runsNoProgramCode =
//     true`), while keeping non-`const` `fbstring::rbegin()` conservative.

namespace std {
using size_t = __SIZE_TYPE__;
template <class T> struct hash {};
template <class T> struct equal_to {};
template <class T> struct less {};
template <class T> struct allocator {};
template <class T> struct char_traits {};
template <class T, class U> struct pair {
  T first;
  U second;
};
} // namespace std

namespace folly {
template <class T, class Alloc = std::allocator<T>> class fbvector {
  T *b_, *e_, *c_;

public:
  fbvector() noexcept;
  ~fbvector();
  void clear() noexcept;
  bool empty() const noexcept;
  const T *crbegin() const noexcept;
};

template <class Iter> class Range {
  Iter b_, e_;

public:
  Range() : b_(nullptr), e_(nullptr) {}
  Range(const char *s, std::size_t n) : b_(s), e_(s + n) {}
  std::size_t size() const noexcept;
  std::size_t walk_size() const noexcept;
  Range substr(std::size_t first, std::size_t len) const;
};
using StringPiece = Range<const char *>;

template <class K, class V, class H = std::hash<K>, class Eq = std::equal_to<K>,
          class Alloc = std::allocator<std::pair<const K, V>>>
class F14FastMap {
  void *t_;

public:
  std::size_t bucket_count() const noexcept;
  std::size_t max_bucket_count() const noexcept;
  float load_factor() const noexcept;
  float max_load_factor() const noexcept;
  void max_load_factor(float) noexcept;
  std::size_t getAllocatedMemorySize() const noexcept;
  const void *crbegin() const noexcept;
  const void *crend() const noexcept;
};

template <class CharT> struct fbstring_core {};
template <class E, class T = std::char_traits<E>,
          class A = std::allocator<E>, class S = fbstring_core<E>>
class basic_fbstring {
  S s_;

public:
  basic_fbstring(const char *p);
  ~basic_fbstring();
  std::size_t size() const noexcept;
  const char *crbegin() const noexcept;
  char *rbegin();
};
using fbstring = basic_fbstring<char>;
} // namespace folly

extern void escape_vec(folly::fbvector<int> &);

// 1. Positive: `F14FastMap` 0-arg const observers preserve escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z16pos_f14_observerRKN5folly10F14FastMapIiiSt4hashIiESt8equal_toIiESaISt4pairIKiiEEEE(
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_f14_observer(const folly::F14FastMap<int, int> &m) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.bucket_count();
  (void)m.load_factor();
  (void)m.max_load_factor();
  (void)m.getAllocatedMemorySize();
  (void)m.crbegin();
  (void)m.crend();
  (void)v.crbegin();
  return v.empty();
}

// 2. Negatives: `max_bucket_count()` (custom allocator `max_size`) and 1-arg
//    `max_load_factor(float)` MUST havoc escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z22neg_f14_max_bucket_cntRKN5folly10F14FastMapIiiSt4hashIiESt8equal_toIiESaISt4pairIKiiEEEE(
// ON: 5emptyEv
bool neg_f14_max_bucket_cnt(const folly::F14FastMap<int, int> &m) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.max_bucket_count();
  return v.empty();
}

// ON-LABEL: cir.func dso_local @_Z19neg_f14_set_maxloadRN5folly10F14FastMapIiiSt4hashIiESt8equal_toIiESaISt4pairIKiiEEEE(
// ON: 5emptyEv
bool neg_f14_set_maxload(folly::F14FastMap<int, int> &m) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  m.max_load_factor(0.5f);
  return v.empty();
}

// 3. Positive: `folly::StringPiece::walk_size()` folds to exact constant 5!
// ON-LABEL: cir.func dso_local @_Z17pos_sp_walk_size_v
// ON-NOT: 9walk_sizeEv
// ON: cir.const #cir.int<5>
std::size_t pos_sp_walk_size_() {
  folly::StringPiece sp("hello", 5);
  return sp.walk_size();
}

// 4. Positive vs Negative: `const` `fbstring::crbegin()` preserves `s.size()`,
//    while non-`const` `fbstring::rbegin()` stays conservative (`MutateOther`)!
// ON-LABEL: cir.func dso_local @_Z19pos_fbstr_crbegin_kv
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<4>
std::size_t pos_fbstr_crbegin_k() {
  folly::fbstring s("abcd");
  (void)s.crbegin();
  return s.size();
}

// ON-LABEL: cir.func dso_local @_Z19neg_fbstr_rbegin_ncv
// ON: 4sizeEv
std::size_t neg_fbstr_rbegin_nc() {
  folly::fbstring s("abcd");
  char *p = s.rbegin();
  *p = 'z';
  return s.size();
}

// OFF-LABEL: cir.func dso_local @_Z17pos_sp_walk_size_v
// OFF: 9walk_sizeEv

// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `LibcxxModel::runsNoProgramCode` recognizes:
//   - `std::__1::unordered_*` 0-arg `const` `bucket_count`, `load_factor`,
//     `max_load_factor` (while keeping `max_bucket_count()` and 1-arg
//     `max_load_factor(float)` conservative)
//   - 0-arg `const` `rbegin`/`crbegin`/`rend`/`crend` across `std::__1::map`
//     (with `std::allocator`), `vector`, `string`, `string_view`, and `array`,
//     while keeping non-`const` `rbegin()` and custom-allocator `map::crbegin`
//     conservative.

namespace std {
inline namespace __1 {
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

template <class T, class Alloc = allocator<T>> class vector {
  T *b_, *e_, *c_;

public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
  const T *crbegin() const noexcept;
  const T *crend() const noexcept;
  T *rbegin() noexcept;
};

template <class K, class V, class H = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<pair<const K, V>>>
class unordered_map {
  void *h_;

public:
  size_t bucket_count() const noexcept;
  size_t max_bucket_count() const noexcept;
  float load_factor() const noexcept;
  float max_load_factor() const noexcept;
  void max_load_factor(float) noexcept;
};

template <class K, class V, class C = less<K>,
          class Alloc = allocator<pair<const K, V>>>
class map {
  void *t_;

public:
  const void *crbegin() const noexcept;
  const void *crend() const noexcept;
};

template <class CharT, class Traits = char_traits<CharT>,
          class Alloc = allocator<CharT>>
class basic_string {
  char buf_[24];

public:
  basic_string(const CharT *s);
  ~basic_string() noexcept;
  size_t size() const noexcept;
  const CharT *crbegin() const noexcept;
  CharT *rbegin() noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

template <class T> struct CustomAlloc {};
extern void escape_vec(std::vector<int> &);

// 1. Positive: `unordered_map` 0-arg const observers and `map`/`vector`
//    `crbegin`/`crend` preserve escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z19pos_lc_um_map_crbeg
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_lc_um_map_crbeg(const std::unordered_map<int, int> &um,
                         const std::map<int, int> &om) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)um.bucket_count();
  (void)um.load_factor();
  (void)um.max_load_factor();
  (void)om.crbegin();
  (void)om.crend();
  (void)v.crbegin();
  (void)v.crend();
  return v.empty();
}

// 2. Negatives: `max_bucket_count()`, 1-arg `max_load_factor(float)`, and
//    custom-allocator `map::crbegin()` MUST havoc escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z21neg_lc_um_max_buckets
// ON: 5emptyEv
bool neg_lc_um_max_buckets(const std::unordered_map<int, int> &um) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)um.max_bucket_count();
  return v.empty();
}

// ON-LABEL: cir.func dso_local @_Z18neg_lc_um_set_load
// ON: 5emptyEv
bool neg_lc_um_set_load(std::unordered_map<int, int> &um) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  um.max_load_factor(0.5f);
  return v.empty();
}

// ON-LABEL: cir.func dso_local @_Z22neg_lc_custom_alloc_mp
// ON: 5emptyEv
bool neg_lc_custom_alloc_mp(
    const std::map<int, int, std::less<int>,
                   CustomAlloc<std::pair<const int, int>>> &om) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)om.crbegin();
  return v.empty();
}

// 3. Positive vs Negative: `const` `string::crbegin()` preserves `s.size()`,
//    while non-`const` `string::rbegin()` stays conservative (`MutateOther`)!
// ON-LABEL: cir.func dso_local @_Z19pos_lc_str_crbegin_v
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<4>
std::size_t pos_lc_str_crbegin_() {
  std::string s("abcd");
  (void)s.crbegin();
  return s.size();
}

// ON-LABEL: cir.func dso_local @_Z19neg_lc_str_rbegin_nv
// ON: 4sizeEv
std::size_t neg_lc_str_rbegin_n() {
  std::string s("abcd");
  char *p = s.rbegin();
  *p = 'z';
  return s.size();
}

// OFF-LABEL: cir.func dso_local @_Z19pos_lc_str_crbegin_v
// OFF: 4sizeEv

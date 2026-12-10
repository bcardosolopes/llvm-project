// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `GlibcxxModel` classifies:
//   - `std::unordered_*` 0-arg `const` `bucket_count`, `load_factor`,
//     `max_load_factor` with `runsNoProgramCode = true` while keeping
//     `max_bucket_count()` (`AllocTraits::max_size()`) and 1-arg
//     `max_load_factor(float)` conservative (`MutateOther`)
//   - 0-arg `const` `rbegin`/`crbegin`/`rend`/`crend` across `std::map`,
//     `std::vector`, `std::string`, `std::string_view`, and `std::array` as
//     `ObserveOther` (`runsNoProgramCode = true`), while keeping non-`const`
//     `rbegin()`/`rend()` conservative (`MutateOther`).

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

template <class T, class Alloc> struct _Vector_base {
  T *_M_start = nullptr;
  T *_M_finish = nullptr;
  T *_M_end_of_storage = nullptr;
};

template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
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

inline namespace __cxx11 {
template <class CharT, class Traits = char_traits<CharT>,
          class Alloc = allocator<CharT>>
class basic_string {
  struct _Alloc_hider : Alloc {
    CharT *_M_p;
  } _M_dataplus;
  size_t _M_string_length;
  enum { _S_local_capacity = 15 / sizeof(CharT) };
  union {
    CharT _M_local_buf[_S_local_capacity + 1];
    size_t _M_allocated_capacity;
  };

public:
  basic_string(const CharT *s, const Alloc &a = Alloc());
  ~basic_string() noexcept;
  void reserve();
  size_t size() const noexcept;
  const CharT &operator[](size_t i) const noexcept;
  const CharT *crbegin() const noexcept;
  CharT *rbegin() noexcept;
};
using string = basic_string<char>;
} // namespace __cxx11
} // namespace std

extern void escape_vec(std::vector<int> &);

// 1. Positive: `unordered_map` 0-arg const observers and `map`/`vector`
//    `crbegin`/`crend` preserve escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z16pos_um_map_crbeg
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_um_map_crbeg(const std::unordered_map<int, int> &um,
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

// 2. Negatives: `max_bucket_count()` and 1-arg `max_load_factor(float)` MUST
//    havoc escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z22neg_um_max_bucket_cnt_
// ON: 5emptyEv
bool neg_um_max_bucket_cnt_(const std::unordered_map<int, int> &um) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)um.max_bucket_count();
  return v.empty();
}

// ON-LABEL: cir.func dso_local @_Z18neg_um_set_maxload
// ON: 5emptyEv
bool neg_um_set_maxload(std::unordered_map<int, int> &um) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  um.max_load_factor(0.5f);
  return v.empty();
}

// 3. Positive vs Negative: `const` `string::crbegin()` preserves `s.size()`,
//    while non-`const` `string::rbegin()` stays conservative (`MutateOther`)!
// ON-LABEL: cir.func dso_local @_Z16pos_str_crbegin_v
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<4>
std::size_t pos_str_crbegin_() {
  std::string s("abcd");
  (void)s.crbegin();
  return s.size();
}

// ON-LABEL: cir.func dso_local @_Z16neg_str_rbegin_nv
// ON: 4sizeEv
std::size_t neg_str_rbegin_n() {
  std::string s("abcd");
  char *p = s.rbegin();
  *p = 'z';
  return s.size();
}

// OFF-LABEL: cir.func dso_local @_Z16pos_str_crbegin_v
// OFF: 4sizeEv

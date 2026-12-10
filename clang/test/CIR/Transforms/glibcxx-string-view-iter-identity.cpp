// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ \
// RUN:   -mllvm -clangir-loop-opt=bounds,parallel,licm \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=LOOP
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fno-builtin \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats %s \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=STATS
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,parallel,licm \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OFF --allow-empty

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct remove_reference {
  using type = T;
};
template <class T> struct remove_reference<T &> {
  using type = T;
};
template <class T> struct remove_reference<T &&> {
  using type = T;
};
template <class T>
constexpr typename remove_reference<T>::type &&move(T &&t) noexcept {
  return static_cast<typename remove_reference<T>::type &&>(t);
}
template <class T> constexpr T *addressof(T &t) noexcept {
  return __builtin_addressof(t);
}
template <class T> constexpr const T &as_const(T &t) noexcept { return t; }
template <class C> struct char_traits {
  static int compare(const C *, const C *, size_t);
};
template <class T> struct allocator {};
template <class T, class A> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start;
    T *_M_finish;
    T *_M_end_of_storage;
  } _M_impl;
};
} // namespace std

namespace __gnu_cxx {
template <class Iter, class Container> class __normal_iterator {
  Iter _M_current;

public:
  constexpr explicit __normal_iterator(const Iter &i) noexcept
      : _M_current(i) {}
  constexpr decltype(*Iter{}) operator*() const noexcept { return *_M_current; }
  constexpr __normal_iterator &operator++() noexcept {
    ++_M_current;
    return *this;
  }
  constexpr const Iter &base() const noexcept { return _M_current; }
};
template <class I, class C>
constexpr bool operator!=(const __normal_iterator<I, C> &a,
                          const __normal_iterator<I, C> &b) noexcept {
  return a.base() != b.base();
}
template <class I, class C>
constexpr int operator<=>(const __normal_iterator<I, C> &a,
                          const __normal_iterator<I, C> &b) noexcept {
  return a.base() < b.base() ? -1 : (a.base() > b.base() ? 1 : 0);
}
} // namespace __gnu_cxx

namespace std {
template <class T, class A = allocator<T>>
class vector : protected _Vector_base<T, A> {
public:
  using iterator = __gnu_cxx::__normal_iterator<T *, vector>;
  vector() noexcept;
  vector(vector &&) noexcept;
  ~vector();
  size_t size() const noexcept;
  bool empty() const noexcept;
  iterator begin() noexcept;
  iterator end() noexcept;
};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  constexpr size_t size() const noexcept { return _M_len; }
  constexpr size_t length() const noexcept { return _M_len; }
  constexpr bool empty() const noexcept { return _M_len == 0; }
  constexpr const C *data() const noexcept { return _M_str; }
  constexpr const C *begin() const noexcept { return _M_str; }
  constexpr const C *end() const noexcept { return _M_str + _M_len; }
  constexpr const C &operator[](size_t i) const noexcept { return _M_str[i]; }
  constexpr void remove_prefix(size_t n) {
    _M_str += n;
    _M_len -= n;
  }
};
using string_view = basic_string_view<char>;

template <class K, class V> class map {
  void *_M_t;

public:
  map();
  ~map();
  size_t size() const noexcept;
  bool empty() const noexcept;
};

template <class K, class V> class unordered_map {
  void *_M_h;

public:
  unordered_map();
  ~unordered_map();
  size_t size() const noexcept;
  bool empty() const noexcept;
};
} // namespace std

namespace folly {
template <class T, class A = std::allocator<T>> class fbvector {
  T *b_;
  T *e_;
  T *z_;

public:
  fbvector() noexcept;
  fbvector(fbvector &&) noexcept;
  ~fbvector();
  size_t size() const noexcept;
};
} // namespace folly

// 1. std::string_view indexed loop: bounds hoisting + parallel.
int sv_indexed_sum(std::string_view sv) {
  int sum = 0;
  for (size_t i = 0; i < sv.size(); ++i)
    sum += sv[i];
  return sum;
}

// 2. std::string_view range-for: parallel.
int sv_range_sum(std::string_view sv) {
  int sum = 0;
  for (char c : sv)
    sum += c;
  return sum;
}

// 3. std::string_view LICM: length() hoisted out of loop.
size_t sv_licm_length(const std::string_view &sv, size_t n) {
  size_t acc = 0;
  for (size_t i = 0; i < n; ++i)
    acc += sv.length();
  return acc;
}

// 4. Negative: remove_prefix mutates header, blocks bounds/parallel/licm.
int neg_sv_mutated(std::string_view sv) {
  int sum = 0;
  for (size_t i = 0; i < sv.size(); ++i) {
    sum += sv[i];
    sv.remove_prefix(0);
  }
  return sum;
}

// 5. std::move on libstdc++ vector & folly::fbvector: identity call, not escape.
size_t move_vec_not_escaped() {
  std::vector<int> a;
  std::vector<int> b(std::move(a));
  return b.size() + (std::addressof(b) != nullptr ? 1 : 0);
}

size_t move_fbvec_not_escaped() {
  folly::fbvector<int> a;
  folly::fbvector<int> b(std::move(a));
  return b.size();
}

// 6. __gnu_cxx::__normal_iterator origin tracing (incl. C++20 operator<=>) +
// associative raising.
int iter_trace_and_assoc(std::vector<int> &v) {
  int s = 0;
  for (auto it = v.begin(); it != v.end(); ++it)
    s += *it;
  for (auto it = v.begin(); (it <=> v.end()) < 0; ++it)
    s += *it;
  std::map<int, int> m;
  std::unordered_map<int, int> u;
  return s + int(m.size()) + int(u.empty());
}

// 7. Negative: explicit specialization of std::as_const is not classified as
// identity, so its vector argument escapes and size() is not folded.
struct CustomTag {};
namespace std {
template <>
const vector<CustomTag> &
as_const<vector<CustomTag>>(vector<CustomTag> &t) noexcept;
} // namespace std
size_t neg_explicit_as_const_spec() {
  std::vector<CustomTag> v;
  (void)std::as_const(v);
  return v.size();
}

// OFF: remark: iterations touch disjoint memory: marked parallel
// OFF: remark: moved the loop bound out of the condition
// OFF-NOT: remark:

// LOOP: remark: moved the loop bound out of the condition
// LOOP: remark: iterations touch disjoint memory: marked parallel
// LOOP: remark: iterations touch disjoint memory: marked parallel
// LOOP: remark: moved the loop bound out of the condition
// LOOP: remark: moved 1 container accessor call(s) the loop cannot change out of it
// LOOP: remark: iterations touch disjoint memory: marked parallel
// LOOP-NOT: remark:

// STATS: CIR-STD-STATS {"clones":
// STATS-SAME: "facts.not_escaped.folly.fbvector":
// STATS-SAME: "facts.not_escaped.glibcxx.vector":
// STATS-SAME: "iter_ops.traced.glibcxx.vector":
// STATS-SAME: "raised.glibcxx.map.size":1
// STATS-SAME: "raised.glibcxx.seq_iter.iter_cmp":1
// STATS-SAME: "raised.glibcxx.string_view.size":
// STATS-SAME: "raised.glibcxx.unordered_map.empty":1
// STATS-SAME: "xform.size_folded":2

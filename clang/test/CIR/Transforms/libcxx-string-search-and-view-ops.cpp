// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.opt.cir
// RUN: FileCheck --input-file=%t.opt.cir --check-prefix=OPT %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags %s \
// RUN:   -o %t.tags.cir
// RUN: FileCheck --input-file=%t.tags.cir --check-prefix=TAGS %s
//
// Verifies `LibcxxModel` improvements:
// - `basic_string` audited search observers (`starts_with`, `ends_with`,
//   `contains`, `find`, `rfind`, `find_*_of`) run no program code, preserving
//   escaped container facts while rejecting `StringViewLike` and `substr`;
// - `basic_string` `operator<=>` is classified unconditionally (without `stage`),
//   preserving `b.size()` across `a <=> b`;
// - `basic_string_view::operator=` (`CopyAssign`), `swap` (`Swap`), and
//   `__wrap_iter` `operator<=>` (`IterCmp`) are tagged and classified.

using size_t = __SIZE_TYPE__;

namespace std {
struct strong_ordering {
  int v;
};
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};

template <class Iter> class __wrap_iter {
  Iter __i_;

public:
  explicit __wrap_iter(Iter i) noexcept : __i_(i) {}
};
template <class Iter>
strong_ordering operator<=>(__wrap_iter<Iter> a, __wrap_iter<Iter> b) noexcept;

template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *__data_;
  size_t __size_;

public:
  basic_string_view() noexcept : __data_(nullptr), __size_(0) {}
  basic_string_view(const C *s, size_t n) noexcept : __data_(s), __size_(n) {}
  basic_string_view(const basic_string_view &) noexcept = default;
  basic_string_view &operator=(const basic_string_view &o) noexcept {
    __data_ = o.__data_;
    __size_ = o.__size_;
    return *this;
  }
  void swap(basic_string_view &o) noexcept {
    const C *p = __data_;
    size_t n = __size_;
    __data_ = o.__data_;
    __size_ = o.__size_;
    o.__data_ = p;
    o.__size_ = n;
  }
  size_t size() const noexcept { return __size_; }
};
using string_view = basic_string_view<char>;

template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct __long {
    size_t __cap_, __size_;
    C *__data_;
  };
  struct __short {
    unsigned char __size_;
    C __data_[23];
  };
  union {
    __long __l;
    __short __s;
  };

public:
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  size_t size() const noexcept;
  bool starts_with(const C *s) const noexcept;
  bool ends_with(basic_string_view<C, Traits> sv) const noexcept;
  bool contains(C c) const noexcept;
  size_t find(const C *s, size_t pos = 0) const noexcept;
  template <class T> size_t find(const T &t, size_t pos = 0) const;
  basic_string substr(size_t pos, size_t n) const;
};
using string = basic_string<char>;

template <class C, class Traits, class Alloc>
strong_ordering operator<=>(const basic_string<C, Traits, Alloc> &a,
                            const basic_string<C, Traits, Alloc> &b) noexcept;

template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_;
  T *__end_;
  T *__cap_;

public:
  vector() noexcept : __begin_(nullptr), __end_(nullptr), __cap_(nullptr) {}
  ~vector();
  void clear() noexcept { __end_ = __begin_; }
  bool empty() const noexcept { return __begin_ == __end_; }
  __wrap_iter<T *> begin() noexcept { return __wrap_iter<T *>(__begin_); }
  __wrap_iter<T *> end() noexcept { return __wrap_iter<T *>(__end_); }
};
} // namespace __1
} // namespace std

struct EvilViewLike {
  operator std::string_view() const;
};

extern void escape_vec(std::vector<int> *);
extern void sink_ord(std::strong_ordering);

// TAGS-DAG: @_ZNSt3__117basic_string_viewIcNS_11char_traitsIcEEEaSERKS3_{{.*}}cir.std = "string_view.copy_assign"
// TAGS-DAG: @_ZNSt3__117basic_string_viewIcNS_11char_traitsIcEEE4swapERS3_{{.*}}cir.std = "string_view.swap"
// TAGS-DAG: @_ZNSt3__1ssIPiEESt15strong_orderingNS_11__wrap_iterIT_EES5_{{.*}}cir.std = "seq_iter.iter_cmp"
// TAGS-DAG: @_ZNSt3__1ssIcNS_11char_traitsIcEENS_9allocatorIcEEEE{{.*}}cir.std = "basic_string.three_way_str_str"

// 1. Positive: `basic_string` C++20/23 `starts_with`/`ends_with`/`contains`
//    preserve escaped `v.empty() -> true`!
// OPT-LABEL: cir.func dso_local @_Z25fold_across_string_searchRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEENS_17basic_string_viewIcS2_EE
// OPT-NOT: @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
// OPT: cir.const #true
// OPT: cir.return
bool fold_across_string_search(const std::string &s, std::string_view sv) {
  std::vector<int> v;
  escape_vec(&v);
  v.clear();
  bool a = s.starts_with("hi");
  bool b = s.ends_with(sv);
  bool c = s.contains('x');
  bool em = v.empty();
  std::string_view tmp;
  tmp = sv;
  tmp.swap(sv);
  auto itcmp = v.begin() <=> v.end();
  sink_ord(itcmp);
  return em && (a || b || c);
}

// 2. Positive: `a <=> b` on `basic_string` preserves `b.size() -> 3`!
// OPT-LABEL: cir.func dso_local @_Z23fold_rhs_across_3way_svv()
// OPT: cir.const #cir.int<3> : !u64i
// OPT-NOT: @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv
// OPT: cir.return
size_t fold_rhs_across_3way_sv() {
  std::string a("hello");
  std::string b("xyz");
  sink_ord(a <=> b);
  return b.size();
}

// 3. Negative: `StringViewLike` `s.find(EvilViewLike{})` may run user code, so
//    escaped `v.empty()` must NOT fold!
// OPT-LABEL: cir.func dso_local @_Z21neg_evil_viewlike_strRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE
// OPT: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
// OPT: cir.return
bool neg_evil_viewlike_str(const std::string &s) {
  std::vector<int> v;
  escape_vec(&v);
  v.clear();
  EvilViewLike e;
  size_t pos = s.find(e, 0);
  return v.empty() && pos == 0;
}

// 4. Negative: `s.substr(...)` allocates via replaceable `::operator new`, so
//    escaped `v.empty()` must NOT fold!
// OPT-LABEL: cir.func dso_local @_Z19neg_substr_alloc_svRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE
// OPT: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
// OPT: cir.return
bool neg_substr_alloc_sv(const std::string &s) {
  std::vector<int> v;
  escape_vec(&v);
  v.clear();
  std::string sub = s.substr(0, 2);
  return v.empty() && sub.size() == 2;
}

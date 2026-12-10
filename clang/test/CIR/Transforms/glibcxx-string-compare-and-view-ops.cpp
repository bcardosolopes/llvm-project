// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.opt.cir
// RUN: FileCheck --input-file=%t.opt.cir --check-prefix=OPT %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-model-libstdcxx %s -o %t.tags.cir
// RUN: FileCheck --input-file=%t.tags.cir --check-prefix=TAGS %s
//
// Verifies `GlibcxxModel` parity improvements:
// - `readsSourceOnly` covers `CompareStr`, `LessStrStr`..`GreaterEqStrStr`,
//   and `ThreeWayStrStr`, preserving `b.size()` across `a < b`, `a <=> b`,
//   and `a.compare(b)`;
// - `copyReadsSourceOnly` recurses through `std::array<T, N>`, preserving
//   source `std::vector<std::array<std::string, 2>>::size()` across copies;
// - `basic_string_view::operator=` (`CopyAssign`), `swap` (`Swap`), and
//   unconditional `operator<=>` / `viewView` comparisons run no user code,
//   preserving escaped container facts in `-cir-std-containers`.

using size_t = __SIZE_TYPE__;

namespace std {
struct strong_ordering {
  int v;
};
template <class C> struct char_traits {
  static int compare(const C *a, const C *b, size_t n);
  static size_t length(const C *s);
};
template <class T> struct allocator {};

template <class T, size_t N> struct array {
  T _M_elems[N];
};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  basic_string_view() noexcept : _M_len(0), _M_str(nullptr) {}
  basic_string_view(const C *s) noexcept
      : _M_len(Traits::length(s)), _M_str(s) {}
  basic_string_view(const C *s, size_t n) noexcept : _M_len(n), _M_str(s) {}
  basic_string_view(const basic_string_view &) noexcept = default;
  basic_string_view &operator=(const basic_string_view &o) noexcept {
    _M_len = o._M_len;
    _M_str = o._M_str;
    return *this;
  }
  void swap(basic_string_view &o) noexcept {
    size_t l = _M_len;
    const C *p = _M_str;
    _M_len = o._M_len;
    _M_str = o._M_str;
    o._M_len = l;
    o._M_str = p;
  }
  size_t size() const noexcept { return _M_len; }
};

using string_view = basic_string_view<char>;

template <class C, class Traits>
bool operator==(basic_string_view<C, Traits> a,
                basic_string_view<C, Traits> b) noexcept;
template <class C, class Traits>
strong_ordering operator<=>(basic_string_view<C, Traits> a,
                            basic_string_view<C, Traits> b) noexcept;

inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  enum { _S_local_capacity = 15 / sizeof(C) };
  C *_M_p;
  size_t _M_len;
  C _M_local_buf[_S_local_capacity + 1];

public:
  basic_string() noexcept : _M_p(_M_local_buf), _M_len(0) {
    _M_local_buf[0] = 0;
  }
  basic_string(const C *s);
  basic_string(const basic_string &);
  ~basic_string();
  void reserve() {}
  void reserve(size_t);
  size_t size() const noexcept { return _M_len; }
  int compare(const basic_string &o) const noexcept;
};
} // namespace __cxx11

using string = basic_string<char>;

template <class C, class Traits, class Alloc>
bool operator<(const basic_string<C, Traits, Alloc> &a,
               const basic_string<C, Traits, Alloc> &b) noexcept;
template <class C, class Traits, class Alloc>
strong_ordering operator<=>(const basic_string<C, Traits, Alloc> &a,
                            const basic_string<C, Traits, Alloc> &b) noexcept;

template <class T, class Alloc> struct _Vector_base {};
template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
  T *_M_start;
  T *_M_finish;
  T *_M_end;

public:
  vector() noexcept : _M_start(nullptr), _M_finish(nullptr), _M_end(nullptr) {}
  vector(const vector &);
  ~vector();
  void clear() noexcept { _M_finish = _M_start; }
  size_t size() const noexcept { return _M_finish - _M_start; }
  bool empty() const noexcept { return _M_start == _M_finish; }
};
} // namespace std

extern void escape_vec(std::vector<int> *);
extern void sink_int(int);
extern void sink_ord(std::strong_ordering);

// TAGS-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEaSERKS2_{{.*}}cir.std = "glibcxx.string_view.copy_assign"
// TAGS-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEE4swapERS2_{{.*}}cir.std = "glibcxx.string_view.swap"
// TAGS-DAG: @_ZStssIcSt11char_traitsIcEESt15strong_orderingSt17basic_string_viewIT_T0_ES6_{{.*}}cir.std = "glibcxx.string_view.three_way_view_view"
// TAGS-DAG: @_ZStssIcSt11char_traitsIcESaIcEESt15strong_orderingRKNSt7__cxx1112basic_stringIT_T0_T1_EESB_{{.*}}cir.std = "glibcxx.basic_string.three_way_str_str"

// 1. `a < b`, `a <=> b`, `a.compare(b)` only read `b`: `b.size()` folds to 3.
// OPT-LABEL: cir.func dso_local @_Z25fold_rhs_size_across_cmpsv()
// OPT: cir.const #cir.int<3> : !u64i
// OPT-NOT: @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE4sizeEv
// OPT: cir.return
size_t fold_rhs_size_across_cmps() {
  std::string a("hello");
  std::string b("xyz");
  sink_int(a < b ? 1 : 0);
  sink_ord(a <=> b);
  sink_int(a.compare(b));
  return b.size();
}

// 2. Copying `std::vector<std::array<std::string, 2>>` only reads the source:
//    `src.size()` folds to 0 across the copy.
// OPT-LABEL: cir.func dso_local @_Z26fold_src_vec_of_array_copyv()
// OPT: cir.const #cir.int<0> : !u64i
// OPT-NOT: @_ZNKSt6vectorISt5arrayINSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEELm2EESaIS7_EE4sizeEv
// OPT: cir.return
size_t fold_src_vec_of_array_copy() {
  std::vector<std::array<std::string, 2>> src;
  std::vector<std::array<std::string, 2>> dst(src);
  return src.size();
}

// 3. `string_view` `==` and `<=>` run no user code: escaped `v.empty()` still
//    folds to `true` after both comparisons.
// OPT-LABEL: cir.func dso_local @_Z26fold_escaped_across_sv_opsPKcS0_
// OPT-NOT: @_ZNKSt6vectorIiSaIiEE5emptyEv
// OPT: cir.const #true
// OPT: cir.return
bool fold_escaped_across_sv_ops(const char *p, const char *q) {
  std::string_view a(p, 3);
  std::string_view b(q, 3);
  std::vector<int> v;
  escape_vec(&v);
  v.clear();
  bool eq = (a == b);
  auto ord = (a <=> b);
  bool em = v.empty();
  a = b;
  a.swap(b);
  sink_int(eq ? 1 : 0);
  sink_ord(ord);
  return em;
}

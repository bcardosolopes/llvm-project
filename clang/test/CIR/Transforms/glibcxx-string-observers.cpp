// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s \
// RUN:   -o %t.cir 2>&1 | FileCheck %s --check-prefix=STATS
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats %s \
// RUN:   -o %t.off.cir 2>&1 | FileCheck %s --check-prefix=OFF

// Verifies that GlibcxxModel classifies basic_string::operator string_view()
// (ToView), compare() overloads (CompareStr/CStr/View/Sub), and const search /
// prefix / suffix observers (starts_with, ends_with, contains, find, rfind,
// find_first_of, ...) as non-mutating observers when parameters are built-in /
// string / string_view types, preserving Short/size/contents facts and enabling
// short-string dtor elision and size folding while keeping template _Tp
// user-conversion overloads conservative (MutateOther).

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  constexpr basic_string_view(const C *s, size_t n) noexcept
      : _M_len(n), _M_str(s) {}
  constexpr size_t size() const noexcept { return _M_len; }
  constexpr const C *data() const noexcept { return _M_str; }
  int compare(basic_string_view other) const noexcept;
  bool starts_with(const C *s) const noexcept;
};
using string_view = basic_string_view<char>;

inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider {
    C *_M_p;
  } _M_dataplus;
  size_t _M_string_length;
  enum { _S_local_capacity = 15 };
  union {
    C _M_local_buf[16];
    size_t _M_allocated_capacity;
  };

  bool _M_is_local() const noexcept { return _M_dataplus._M_p == _M_local_buf; }
  void _M_destroy(size_t) noexcept;
  void _M_dispose() {
    if (!_M_is_local())
      _M_destroy(_M_allocated_capacity);
  }

public:
  basic_string(const C *s);
  ~basic_string() noexcept { _M_dispose(); }
  void reserve();
  void reserve(size_t n);
  size_t size() const noexcept { return _M_string_length; }
  const C *data() const noexcept { return _M_dataplus._M_p; }
  operator basic_string_view<C, Traits>() const noexcept {
    return basic_string_view<C, Traits>(data(), size());
  }
  bool starts_with(const C *s) const noexcept;
  bool ends_with(const C *s) const noexcept;
  size_t find(C c, size_t pos = 0) const noexcept;
  size_t find(const C *s, size_t pos = 0) const noexcept;
  size_t rfind(const C *s, size_t pos = static_cast<size_t>(-1)) const noexcept;
  template <class Tp> size_t find(const Tp &t, size_t pos = 0) const {
    return find(static_cast<basic_string_view<C, Traits>>(t).data(), pos);
  }
  int compare(const basic_string &other) const noexcept;
  int compare(const C *s) const noexcept;
  int compare(basic_string_view<C, Traits> sv) const noexcept;
  int compare(size_t pos, size_t n, const C *s) const;
};
using string = basic_string<char>;
} // namespace __cxx11
template <class C, class Traits, class Alloc>
bool operator==(const basic_string<C, Traits, Alloc> &a, const C *b) noexcept;
} // namespace std

struct EvilView {
  std::string *target;
  operator std::string_view() const;
};

// 1. Short string stays Short across ToView, starts_with, ends_with, find,
//    rfind, compare -> size() folds to 5 and normal-path ~basic_string() is
//    elided (only the unwind cleanup for throwing compare(pos, n, s) remains).
// CIR-LABEL: cir.func dso_local @_Z19short_str_observersv
// CIR: unwind {
// CIR: cir.const #cir.int<5> : !u64i
// CIR-NOT: _ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEED1Ev(
// CIR: cir.return
int short_str_observers() {
  std::string s("hello");
  std::string_view sv = s;
  int r = static_cast<int>(sv.size());
  if (s.starts_with("he"))
    r += 1;
  if (s.ends_with("lo"))
    r += 2;
  if (s.find('l') == 2)
    r += 3;
  if (s.rfind("l") == 3)
    r += 4;
  if (s.compare("hello") == 0)
    r += 5;
  if (s.compare(sv) == 0)
    r += 6;
  if (s.compare(0, 2, "he") == 0)
    r += 7;
  if (sv.starts_with("he") && sv.compare(sv) == 0)
    r += 8;
  return r + static_cast<int>(s.size());
}

// 2. NEGATIVE: template _Tp conversion in s.find(EvilView{&s}) may mutate s ->
//    classified as MutateOther, so ~basic_string() MUST NOT be elided.
// CIR-LABEL: cir.func dso_local @_Z13adv_evil_findv
// CIR: _ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEED1Ev(
// CIR: cir.return
int adv_evil_find() {
  std::string s("hi");
  size_t pos = s.find(EvilView{&s});
  return static_cast<int>(pos) + static_cast<int>(s.size());
}

// 3. NEGATIVE: ToView exposes the character buffer to well-defined
//    `const_cast<char *>` writes, so `s == "hello"` MUST NOT fold to true,
//    while `size()` folding and `~basic_string()` elision still fire.
// CIR-LABEL: cir.func dso_local @_Z20adv_toview_constcastv
// CIR: _ZSteqIcSt11char_traitsIcESaIcEEbRKNSt7__cxx1112basic_stringIT_T0_T1_EEPKS5_(
// CIR: cir.const #cir.int<5> : !u64i
// CIR-NOT: _ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEED1Ev(
// CIR: cir.return
int adv_toview_constcast() {
  std::string s("hello");
  std::string_view sv = s;
  const_cast<char *>(sv.data())[0] = 'X';
  bool eq = (s == "hello");
  return (eq ? 100 : 0) + static_cast<int>(s.size());
}

// STATS: "raised.glibcxx.basic_string.compare_cstr":1
// STATS: "raised.glibcxx.basic_string.compare_sub":1
// STATS: "raised.glibcxx.basic_string.compare_view":1
// STATS: "raised.glibcxx.basic_string.observe_other":5
// STATS: "raised.glibcxx.basic_string.to_view":2
// STATS: "raised.glibcxx.string_view.compare_view":1
// STATS: "raised.glibcxx.string_view.observe_other":1
// STATS: "xform.dtor_elided":2
// STATS: "xform.size_folded":3
// OFF-NOT: glibcxx.basic_string

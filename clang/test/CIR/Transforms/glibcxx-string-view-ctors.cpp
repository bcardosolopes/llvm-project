// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-model-libstdcxx %s -o - \
// RUN:   | FileCheck %s --check-prefix=TAGS
//
// RUN: %clang -target x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-std-tags-fat \
// RUN:   -mllvm -cir-std-model-libstdcxx -c %s -o %t.stage.o
// RUN: llvm-objcopy --dump-section=.cir=%t.stage.cir %t.stage.o /dev/null
// RUN: cir-opt %t.stage.cir | FileCheck %s --check-prefix=STAGE
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o - \
// RUN:   | FileCheck %s --check-prefix=OPT
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=OFF
//
// Verifies `GlibcxxModel` parity with `LibcxxModel` for libstdc++
// `std::basic_string_view<char>`:
// - classifies `CtorDefault`, `CtorCopy`, `CtorCStr`, `CtorCStrLen`,
//   `CtorOther`, and `Dtor`;
// - stamps stage tags `EqualViewView`..`ThreeWayViewView` while rejecting
//   non-const lvalue-reference `operator==` and custom `char_traits`;
// - preserves escaped `std::vector` facts across `string_view` observers.

using size_t = __SIZE_TYPE__;

namespace std {
template <class C> struct char_traits {};
template <> struct char_traits<char> {};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  basic_string_view() noexcept : _M_len(0), _M_str(nullptr) {}
  basic_string_view(const basic_string_view &o) noexcept
      : _M_len(o._M_len), _M_str(o._M_str) {}
  basic_string_view(const C *s) noexcept : _M_len(0), _M_str(s) {}
  basic_string_view(const C *s, size_t n) noexcept : _M_len(n), _M_str(s) {}
  basic_string_view(int, int) noexcept : _M_len(0), _M_str(nullptr) {}
  ~basic_string_view() {}
  size_t size() const noexcept { return _M_len; }
  int compare(const C *s) const noexcept;
  size_t find(C ch, size_t pos = 0) const noexcept;
};

using string_view = basic_string_view<char>;

bool operator==(string_view a, string_view b) noexcept;
bool operator<(string_view a, string_view b) noexcept;
bool operator<=(string_view a, string_view b) noexcept;
bool operator>(string_view a, string_view b) noexcept;
bool operator>=(string_view a, string_view b) noexcept;
int operator<=>(string_view a, string_view b) noexcept;
bool operator==(string_view &a, string_view &b);

template <class T> struct allocator {};
template <class T, class A> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start;
    T *_M_finish;
    T *_M_end_of_storage;
  } _M_impl;
};
template <class T, class A = allocator<T>> struct vector : _Vector_base<T, A> {
  vector() {
    this->_M_impl._M_start = nullptr;
    this->_M_impl._M_finish = nullptr;
    this->_M_impl._M_end_of_storage = nullptr;
  }
  void clear() noexcept {
    this->_M_impl._M_finish = this->_M_impl._M_start;
  }
  bool empty() const noexcept {
    return this->_M_impl._M_start == this->_M_impl._M_finish;
  }
};
} // namespace std

struct CustomTraits {};
extern void escape(std::vector<int> &);

// 1. Tags on constructors and destructor (`-cir-std-raise`).
// TAGS-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEC1Ev({{.*}}cir.std = "glibcxx.string_view.ctor_default"
// TAGS-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEC1ERKS2_({{.*}}cir.std = "glibcxx.string_view.ctor_copy"
// TAGS-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEC1EPKc({{.*}}cir.std = "glibcxx.string_view.ctor_cstr"
// TAGS-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEC1EPKcm({{.*}}cir.std = "glibcxx.string_view.ctor_cstr_len"
// TAGS-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEC1Eii({{.*}}cir.std = "glibcxx.string_view.ctor_other"
// TAGS-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEED1Ev({{.*}}cir.std = "glibcxx.string_view.dtor"
// TAGS-NOT: @_ZNSt17basic_string_viewIc12CustomTraitsEC1EPKc({{.*}}cir.std =
//
// 2. Stage tags on constructors, destructor, and non-member view comparisons
//    (`-fclangir-fat-objects`); non-const-ref `operator==` stays untagged.
// STAGE-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEC{{[12]}}Ev({{.*}}cir.std = "glibcxx.string_view.ctor_default"
// STAGE-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEC{{[12]}}ERKS2_({{.*}}cir.std = "glibcxx.string_view.ctor_copy"
// STAGE-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEC{{[12]}}EPKc({{.*}}cir.std = "glibcxx.string_view.ctor_cstr"
// STAGE-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEC{{[12]}}EPKcm({{.*}}cir.std = "glibcxx.string_view.ctor_cstr_len"
// STAGE-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEEC{{[12]}}Eii({{.*}}cir.std = "glibcxx.string_view.ctor_other"
// STAGE-DAG: @_ZNSt17basic_string_viewIcSt11char_traitsIcEED{{[12]}}Ev({{.*}}cir.std = "glibcxx.string_view.dtor"
// STAGE-DAG: @_ZSteqSt17basic_string_viewIcSt11char_traitsIcEES2_({{.*}}cir.std = "glibcxx.string_view.equal_view_view"
// STAGE-DAG: @_ZStltSt17basic_string_viewIcSt11char_traitsIcEES2_({{.*}}cir.std = "glibcxx.string_view.less_view_view"
// STAGE-DAG: @_ZStleSt17basic_string_viewIcSt11char_traitsIcEES2_({{.*}}cir.std = "glibcxx.string_view.less_eq_view_view"
// STAGE-DAG: @_ZStgtSt17basic_string_viewIcSt11char_traitsIcEES2_({{.*}}cir.std = "glibcxx.string_view.greater_view_view"
// STAGE-DAG: @_ZStgeSt17basic_string_viewIcSt11char_traitsIcEES2_({{.*}}cir.std = "glibcxx.string_view.greater_eq_view_view"
// STAGE-DAG: @_ZStssSt17basic_string_viewIcSt11char_traitsIcEES2_({{.*}}cir.std = "glibcxx.string_view.three_way_view_view"
// STAGE-NOT: @_ZSteqRSt17basic_string_viewIcSt11char_traitsIcEES3_({{.*}}cir.std =
// STAGE-NOT: @_ZNSt17basic_string_viewIc12CustomTraitsEC1EPKc({{.*}}cir.std =
int tag_exercise() {
  std::string_view a;
  std::string_view b("hello");
  std::string_view c("abcdef", 3);
  std::string_view d(b);
  std::string_view e(1, 2);
  std::basic_string_view<char, CustomTraits> custom("x");
  const std::string_view ca = a;
  int r = (ca == b) + (b < c) + (c <= d) + (d > e) + (e >= ca) + (b <=> c);
  auto nonConstEq =
      static_cast<bool (*)(std::string_view &, std::string_view &)>(
          &std::operator==);
  r += nonConstEq(a, b);
  return r + (int)custom.size();
}

// 3. Escaped vector keeps `empty() == true` across `string_view` observers.
// OPT-LABEL: cir.func {{.*}}@_Z19sv_obs_keeps_vectorRKSt17basic_string_viewIcSt11char_traitsIcEE
// OPT: cir.call @_ZNSt6vectorIiSaIiEE5clearEv
// OPT: cir.call @_ZNKSt17basic_string_viewIcSt11char_traitsIcEE7compareEPKc
// OPT-NOT: cir.call @_ZNKSt6vectorIiSaIiEE5emptyEv
// OPT: cir.const #cir.int<10> : !s32i
// OPT-NOT: cir.select
// OFF-LABEL: cir.func {{.*}}@_Z19sv_obs_keeps_vectorRKSt17basic_string_viewIcSt11char_traitsIcEE
// OFF: cir.call @_ZNKSt6vectorIiSaIiEE5emptyEv
int sv_obs_keeps_vector(const std::string_view &sv) {
  std::vector<int> v;
  escape(v);
  v.clear();
  int r = sv.compare("abc") + (int)sv.find('a');
  return r + (v.empty() ? 10 : 0);
}

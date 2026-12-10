// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-model-libstdcxx %s -o - \
// RUN:   | FileCheck %s --check-prefix=TAGS
//
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx %s -o - \
// RUN:   | FileCheck %s --check-prefix=MASKED
//
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o - \
// RUN:   | FileCheck %s --check-prefix=AUDITED
//
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o - \
// RUN:   | FileCheck %s --check-prefix=SUMMARIES
//
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -DPRE_GCC11 -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -mllvm -cir-std-model-libstdcxx %s -o - \
// RUN:   | FileCheck %s --check-prefix=PREGCC11

// GNU libstdc++ library model: recognizes GCC 11+ std::__cxx11::basic_string
// (P0966 separate 0-arg reserve(), local capacity 15, _M_is_local() tagged as
// rep_is_local) and std::vector inheriting std::_Vector_base. Unrecognized
// const members map to mutate_other, never observe_other.

using size_t = decltype(sizeof(0));

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};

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
  basic_string() noexcept;
  basic_string(const CharT *s, const Alloc &a = Alloc());
  basic_string(const CharT *s, size_t n, const Alloc &a = Alloc());
  basic_string(const basic_string &);
  basic_string(basic_string &&) noexcept;
  ~basic_string() noexcept {
    if (!_M_is_local())
      _M_destroy(_M_allocated_capacity);
  }
  basic_string &operator=(basic_string &&) noexcept;
  bool _M_is_local() const noexcept;
  void _M_destroy(size_t) noexcept;
  size_t size() const noexcept;
  bool empty() const noexcept;
  size_t unknown_const_query() const noexcept;
#ifndef PRE_GCC11
  void reserve();
  void reserve(size_t n);
#else
  void reserve(size_t n = 0);
#endif
};
using string = basic_string<char>;
} // namespace __cxx11

template <class T, class Alloc> struct _Vector_base {
  T *_M_start = nullptr;
  T *_M_finish = nullptr;
  T *_M_end_of_storage = nullptr;
};

template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
public:
  vector() noexcept;
  vector(const vector &);
  explicit vector(size_t n, const Alloc &a = Alloc());
  ~vector() noexcept;
  size_t size() const noexcept;
  bool empty() const noexcept;
  void push_back(const T &x);
};

template <class T> class shared_ptr {
  void *ptr = nullptr;
  void *ctrl = nullptr;
public:
  shared_ptr() noexcept;
  shared_ptr(const shared_ptr &);
  ~shared_ptr() noexcept;
};

template <class A, class B> struct pair {
  A first;
  B second;
};

template <class CharT, class Traits, class Alloc>
bool operator==(const __cxx11::basic_string<CharT, Traits, Alloc> &lhs,
                const __cxx11::basic_string<CharT, Traits, Alloc> &rhs) noexcept;

template <class CharT, class Traits, class Alloc>
bool operator==(const __cxx11::basic_string<CharT, Traits, Alloc> &lhs,
                const CharT *rhs);

template <class CharT, class Traits, class Alloc>
bool operator==(const CharT *lhs,
                const __cxx11::basic_string<CharT, Traits, Alloc> &rhs);
} // namespace std

size_t short_str_len() {
  std::string s("hello");
  return s.size() + s.unknown_const_query();
}

bool str_eq_folds() {
  std::string a("hello");
  std::string b("hello");
  return (a == "hello") && ("hello" == b) && (a == b);
}

size_t copy_str_readonly(const std::string &src) {
  std::string copy(src);
  return copy.size();
}

size_t copy_int_vec_readonly(const std::vector<int> &src) {
  std::vector<int> copy(src);
  return copy.size();
}

struct NonConstCopy {
  int x = 0;
  NonConstCopy() = default;
  NonConstCopy(NonConstCopy &) = default;
  NonConstCopy &operator=(const NonConstCopy &) = default;
};

struct RvalQualAssign {
  int x = 0;
  RvalQualAssign() = default;
  RvalQualAssign(const RvalQualAssign &) = default;
  RvalQualAssign &operator=(const RvalQualAssign &) && = default;
};

struct PackBase {
  template <class U> PackBase &operator=(const U &) { return *this; }
};
template <class... Bases> struct PackDerived : Bases... {
  int x = 0;
  PackDerived() = default;
  PackDerived(const PackDerived &) = default;
  PackDerived &operator=(PackDerived &) = default;
  using Bases::operator=...;
};

size_t copy_sp_vec_not_readonly(const std::vector<std::shared_ptr<int>> &src) {
  std::vector<std::shared_ptr<int>> copy(src);
  return copy.size();
}

size_t copy_nonconst_vec_not_readonly(const std::vector<NonConstCopy> &src) {
  std::vector<NonConstCopy> copy(src);
  return copy.size();
}

size_t copy_rvalqual_vec_not_readonly(const std::vector<RvalQualAssign> &src) {
  std::vector<RvalQualAssign> copy(src);
  return copy.size();
}

size_t copy_pack_vec_not_readonly(
    const std::vector<PackDerived<PackBase>> &src) {
  std::vector<PackDerived<PackBase>> copy(src);
  return copy.size();
}

struct PlainPod {
  int x = 0;
};

struct AtomicField {
  _Atomic(int) x;
};

size_t copy_volatile_pair_not_readonly(
    const std::vector<std::pair<volatile int, int>> &src) {
  std::vector<std::pair<volatile int, int>> copy(src);
  return copy.size();
}

size_t copy_const_record_pair_not_readonly(
    const std::vector<std::pair<const PlainPod, int>> &src) {
  std::vector<std::pair<const PlainPod, int>> copy(src);
  return copy.size();
}

size_t copy_array_nonconst_pair_not_readonly(
    const std::vector<std::pair<NonConstCopy[2], int>> &src) {
  std::vector<std::pair<NonConstCopy[2], int>> copy(src);
  return copy.size();
}

size_t copy_atomic_field_not_readonly(const std::vector<AtomicField> &src) {
  std::vector<AtomicField> copy(src);
  return copy.size();
}

bool vec_empty() {
  std::vector<int> v;
  return v.empty();
}

bool move_assign_heap_stays_unknown() {
  std::string dst("01234567890123456789");
  std::string src("hi");
  dst = static_cast<std::string &&>(src);
  return dst._M_is_local();
}

size_t cstr_len_with_default_alloc() {
  std::string s("hello world", 7);
  return s.size();
}

// TAGS-DAG: "std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char>>" = {family = "glibcxx.basic_string", sso_cap = 15 : i64}
// TAGS-DAG: "std::vector<int, std::allocator<int>>" = {family = "glibcxx.vector"}
// TAGS-DAG: @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE11_M_is_localEv({{.*}}cir.std = "glibcxx.basic_string.rep_is_local"
// TAGS-DAG: @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE19unknown_const_queryEv({{.*}}cir.std = "glibcxx.basic_string.mutate_other"
// TAGS-DAG: @_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEaSEOS4_({{.*}}cir.std = "glibcxx.basic_string.assign_other"
// TAGS-DAG: @_ZNKSt6vectorIiSaIiEE5emptyEv({{.*}}cir.std = "glibcxx.vector.empty"
// TAGS-DAG: @_ZSteqIcSt11char_traitsIcESaIcEEbRKNSt7__cxx1112basic_stringIT_T0_T1_EESA_({{.*}}cir.std = "glibcxx.basic_string.equal_str_str"
// TAGS-DAG: @_ZSteqIcSt11char_traitsIcESaIcEEbRKNSt7__cxx1112basic_stringIT_T0_T1_EEPKS5_({{.*}}cir.std = "glibcxx.basic_string.equal_str_cstr"
// TAGS-DAG: @_ZSteqIcSt11char_traitsIcESaIcEEbPKT_RKNSt7__cxx1112basic_stringIS3_T0_T1_EE({{.*}}cir.std = "glibcxx.basic_string.equal_cstr_str"

// MASKED-LABEL: cir.func dso_local @_Z13short_str_lenv()
// MASKED: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE4sizeEv(
// MASKED-LABEL: cir.func dso_local @_Z12str_eq_foldsv()
// MASKED: cir.call {{.*}}@_ZSteqIcSt11char_traitsIcESaIcEEbRKNSt7__cxx1112basic_stringIT_T0_T1_EEPKS5_(
// MASKED-LABEL: cir.func dso_local @_Z9vec_emptyv()
// MASKED: cir.call @_ZNKSt6vectorIiSaIiEE5emptyEv(

// AUDITED-LABEL: cir.func dso_local @_Z13short_str_lenv()
// AUDITED-NOT: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE4sizeEv(
// AUDITED: cir.const #cir.int<5> : !u64i
// AUDITED-LABEL: cir.func dso_local @_Z12str_eq_foldsv()
// AUDITED-NOT: @_ZSteq
// AUDITED: cir.const #true
// AUDITED-LABEL: cir.func dso_local @_Z9vec_emptyv()
// AUDITED-NOT: cir.call @_ZNKSt6vectorIiSaIiEE5emptyEv(
// AUDITED: cir.const #true
// AUDITED-LABEL: cir.func dso_local @_Z30move_assign_heap_stays_unknownv()
// AUDITED: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE11_M_is_localEv(
// AUDITED-LABEL: cir.func dso_local @_Z27cstr_len_with_default_allocv()
// AUDITED-NOT: cir.call @_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE4sizeEv(
// AUDITED: cir.const #cir.int<7> : !u64i

// SUMMARIES-LABEL: cir.func dso_local @_Z17copy_str_readonlyRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE(
// SUMMARIES-SAME: cir.std_readonly_nocapture = array<i32: 0>
// SUMMARIES-LABEL: cir.func dso_local @_Z21copy_int_vec_readonlyRKSt6vectorIiSaIiEE(
// SUMMARIES-SAME: cir.std_readonly_nocapture = array<i32: 0>
// SUMMARIES-LABEL: cir.func dso_local @_Z24copy_sp_vec_not_readonlyRKSt6vectorISt10shared_ptrIiESaIS1_EE(
// SUMMARIES-NOT: cir.std_readonly_nocapture
// SUMMARIES-LABEL: cir.func dso_local @_Z30copy_nonconst_vec_not_readonlyRKSt6vectorI12NonConstCopySaIS0_EE(
// SUMMARIES-NOT: cir.std_readonly_nocapture
// SUMMARIES-LABEL: cir.func dso_local @_Z30copy_rvalqual_vec_not_readonlyRKSt6vectorI14RvalQualAssignSaIS0_EE(
// SUMMARIES-NOT: cir.std_readonly_nocapture
// SUMMARIES-LABEL: cir.func dso_local @_Z26copy_pack_vec_not_readonlyRKSt6vectorI11PackDerivedIJ8PackBaseEESaIS2_EE(
// SUMMARIES-NOT: cir.std_readonly_nocapture
// SUMMARIES-LABEL: cir.func dso_local @_Z31copy_volatile_pair_not_readonlyRKSt6vectorISt4pairIViiESaIS2_EE(
// SUMMARIES-NOT: cir.std_readonly_nocapture
// SUMMARIES-LABEL: cir.func dso_local @_Z35copy_const_record_pair_not_readonlyRKSt6vectorISt4pairIK8PlainPodiESaIS3_EE(
// SUMMARIES-NOT: cir.std_readonly_nocapture
// SUMMARIES-LABEL: cir.func dso_local @_Z37copy_array_nonconst_pair_not_readonlyRKSt6vectorISt4pairIA2_12NonConstCopyiESaIS3_EE(
// SUMMARIES-NOT: cir.std_readonly_nocapture
// SUMMARIES-LABEL: cir.func dso_local @_Z30copy_atomic_field_not_readonlyRKSt6vectorI11AtomicFieldSaIS0_EE(
// SUMMARIES-NOT: cir.std_readonly_nocapture
// SUMMARIES-LABEL: cir.func dso_local @_Z9vec_emptyv()

// PREGCC11-NOT: glibcxx.basic_string
// PREGCC11: "std::vector<int, std::allocator<int>>" = {family = "glibcxx.vector"}

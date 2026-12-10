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

// folly library model: verifies real folly template shapes, COW
// soundness for fbstring (reserve/capacity/non-const accessors -> mutate_other),
// fbvector move-assign -> assign_other + by-value ctor_fill + emplace_back_aux,
// small_vector Policy=void reserve gating and real MaxInline, F14BasicMap
// base-class method tagging, IOBuf chain-empty/move soundness, and audit gating.

using size_t = decltype(sizeof(0));
using uint8_t = unsigned char;

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
} // namespace std

namespace folly {
template <class Char> class fbstring_core {
  char buf[24];
};

template <class E, class T = std::char_traits<E>,
          class A = std::allocator<E>, class Storage = fbstring_core<E>>
class basic_fbstring {
  Storage store_;

public:
  basic_fbstring() noexcept;
  basic_fbstring(const E *s, const A &a = A());
  basic_fbstring(const basic_fbstring &);
  ~basic_fbstring() noexcept;
  size_t size() const noexcept;
  bool empty() const noexcept;
  size_t capacity() const noexcept;
  void reserve(size_t n = 0);
  E &operator[](size_t i);
  const E &operator[](size_t i) const;
  E *data();
  const E *data() const noexcept;
  size_t custom_const() const;
};
using fbstring = basic_fbstring<char>;

template <class E, class T, class A, class S>
bool operator==(const basic_fbstring<E, T, A, S> &lhs,
                const basic_fbstring<E, T, A, S> &rhs);
template <class E, class T, class A, class S>
bool operator==(const basic_fbstring<E, T, A, S> &lhs, const E *rhs);
template <class E, class T, class A, class S>
bool operator==(const E *lhs, const basic_fbstring<E, T, A, S> &rhs);

template <class T, class Alloc = std::allocator<T>> class fbvector {
  T *b = nullptr, *e = nullptr, *z = nullptr;

public:
  fbvector() noexcept;
  fbvector(const fbvector &);
  fbvector(size_t n, T value, const Alloc &a = Alloc());
  fbvector &operator=(fbvector &&) noexcept;
  ~fbvector() noexcept;
  size_t size() const noexcept;
  bool empty() const noexcept;
  void push_back(const T &x);
  void emplace_back_aux(const T &x);
};

namespace small_vector_policy {
template <class SizeType> struct policy_size_type {};
} // namespace small_vector_policy

template <class Value, size_t RequestedMaxInline = 1, class Policy = void>
class small_vector {
  Value inline_buf[RequestedMaxInline ? RequestedMaxInline : 1];
  size_t sz = 0;

public:
  small_vector() noexcept;
  small_vector(const small_vector &);
  ~small_vector() noexcept;
  size_t size() const noexcept;
  bool empty() const noexcept;
  void reserve(size_t n);
};

namespace f14 {
namespace detail {
template <class Policy> class F14BasicMap {
  void *chunks = nullptr;

public:
  F14BasicMap() noexcept;
  ~F14BasicMap() noexcept;
  size_t size() const noexcept;
  bool contains(int k) const;
};
} // namespace detail
} // namespace f14

template <class K, class V>
class F14FastMap : public f14::detail::F14BasicMap<K> {
public:
  F14FastMap() noexcept;
  ~F14FastMap() noexcept;
};

class IOBuf {
  size_t len_ = 0;

public:
  IOBuf() noexcept;
  IOBuf(const IOBuf &);
  IOBuf(IOBuf &&) noexcept;
  ~IOBuf() noexcept;
  size_t length() const noexcept;
  bool empty() const noexcept;
  const char *data() const noexcept;
  char *writableData();
  void reserve(size_t head, size_t tail);
};
} // namespace folly

size_t fbstr_cow_check(folly::fbstring &s, const folly::fbstring &cs) {
  folly::fbstring copy(cs);
  s.reserve(0);
  return s[0] + cs[0] + *s.data() + *cs.data() + cs.capacity() +
         cs.custom_const() + copy.size();
}

bool fbvec_checks(folly::fbvector<int> &a, folly::fbvector<int> &b) {
  folly::fbvector<int> filled(4, 99);
  a = static_cast<folly::fbvector<int> &&>(b);
  a.emplace_back_aux(7);
  folly::fbvector<int> v;
  return v.empty() || filled.size() == 0;
}

size_t smallvec_policies(
    folly::small_vector<int, 8> &a,
    folly::small_vector<int, 4,
                        folly::small_vector_policy::policy_size_type<uint8_t>>
        &narrow,
    folly::small_vector<char, 1> &tiny) {
  a.reserve(16);
  narrow.reserve(200);
  folly::small_vector<int, 8> local;
  return local.size() + tiny.size();
}

size_t f14_and_iobuf(folly::F14FastMap<int, int> &m, folly::IOBuf &b,
                     const folly::IOBuf &cb) {
  folly::IOBuf c(cb);
  folly::IOBuf mv(static_cast<folly::IOBuf &&>(c));
  b.reserve(8, 8);
  return m.size() + (m.contains(3) ? 1 : 0) + b.length() + (b.empty() ? 1 : 0) +
         *b.writableData() + *cb.data() + mv.length();
}

struct Pod {
  int a;
  double b;
};

struct NonConstCopy {
  int x = 0;
  NonConstCopy() = default;
  NonConstCopy(NonConstCopy &) = default;
  NonConstCopy &operator=(const NonConstCopy &) = default;
};

struct VolatileField {
  volatile int x;
};

bool eq_fbstrings(const folly::fbstring &a, const folly::fbstring &b) {
  return (a == b) || (a == "lit") || ("lit" == b);
}

size_t copy_fbvec_pod(const folly::fbvector<Pod> &src) {
  folly::fbvector<Pod> c(src);
  return c.size();
}

size_t copy_smallvec_pod(const folly::small_vector<Pod, 4> &src) {
  folly::small_vector<Pod, 4> c(src);
  return c.size();
}

size_t copy_fbvec_fbstring_no_ro(const folly::fbvector<folly::fbstring> &src) {
  folly::fbvector<folly::fbstring> c(src);
  return c.size();
}

size_t copy_fbvec_nonconst_no_ro(const folly::fbvector<NonConstCopy> &src) {
  folly::fbvector<NonConstCopy> c(src);
  return c.size();
}

size_t copy_fbvec_volatile_no_ro(const folly::fbvector<VolatileField> &src) {
  folly::fbvector<VolatileField> c(src);
  return c.size();
}

size_t copy_smallvec_narrow_no_ro(
    const folly::small_vector<
        Pod, 4, folly::small_vector_policy::policy_size_type<uint8_t>> &src) {
  folly::small_vector<Pod, 4,
                      folly::small_vector_policy::policy_size_type<uint8_t>>
      c(src);
  return c.size();
}

// TAGS-DAG: "folly::basic_fbstring<char, std::char_traits<char>, std::allocator<char>, folly::fbstring_core<char>>" = {family = "folly.fbstring", sso_cap = 23 : i64}
// TAGS-DAG: "folly::fbvector<int, std::allocator<int>>" = {family = "folly.fbvector"}
// TAGS-DAG: "folly::small_vector<int, 8UL, void>" = {family = "folly.small_vector", sso_cap = 8 : i64}
// TAGS-DAG: "folly::small_vector<char, 1UL, void>" = {family = "folly.small_vector", sso_cap = 8 : i64}
// TAGS-DAG: "folly::f14::detail::F14BasicMap<int>" = {family = "folly.f14_basic_map"}
// TAGS-DAG: "folly::IOBuf" = {family = "folly.iobuf"}
// TAGS-DAG: @_ZN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEC1ERKS6_({{.*}}cir.std = "folly.fbstring.ctor_other"
// TAGS-DAG: @_ZN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE7reserveEm({{.*}}cir.std = "folly.fbstring.mutate_other"
// TAGS-DAG: @_ZNK5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE8capacityEv({{.*}}cir.std = "folly.fbstring.mutate_other"
// TAGS-DAG: @_ZN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEixEm({{.*}}cir.std = "folly.fbstring.mutate_other"
// TAGS-DAG: @_ZNK5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEixEm({{.*}}cir.std = "folly.fbstring.index"
// TAGS-DAG: @_ZN5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE4dataEv({{.*}}cir.std = "folly.fbstring.mutate_other"
// TAGS-DAG: @_ZNK5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE4dataEv({{.*}}cir.std = "folly.fbstring.data"
// TAGS-DAG: @_ZNK5folly14basic_fbstringIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEE12custom_constEv({{.*}}cir.std = "folly.fbstring.mutate_other"
// TAGS-DAG: @_ZN5folly8fbvectorIiSaIiEEC1EmiRKS1_({{.*}}cir.std = "folly.fbvector.ctor_fill"
// TAGS-DAG: @_ZN5folly8fbvectorIiSaIiEEaSEOS2_({{.*}}cir.std = "folly.fbvector.assign_other"
// TAGS-DAG: @_ZN5folly8fbvectorIiSaIiEE16emplace_back_auxERKi({{.*}}cir.std = "folly.fbvector.grow_slow_path"
// TAGS-DAG: @_ZN5folly12small_vectorIiLm8EvE7reserveEm({{.*}}cir.std = "folly.small_vector.reserve"
// TAGS-DAG: @_ZN5folly12small_vectorIiLm4ENS_19small_vector_policy16policy_size_typeIhEEE7reserveEm({{.*}}cir.std = "folly.small_vector.mutate_other"
// TAGS-DAG: @_ZNK5folly3f146detail11F14BasicMapIiE4sizeEv({{.*}}cir.std = "folly.f14_basic_map.size"
// TAGS-DAG: @_ZNK5folly3f146detail11F14BasicMapIiE8containsEi({{.*}}cir.std = "folly.f14_basic_map.contains"
// TAGS-DAG: @_ZN5folly5IOBufC1ERKS0_({{.*}}cir.std = "folly.iobuf.ctor_other"
// TAGS-DAG: @_ZN5folly5IOBufC1EOS0_({{.*}}cir.std = "folly.iobuf.ctor_other"
// TAGS-DAG: @_ZNK5folly5IOBuf5emptyEv({{.*}}cir.std = "folly.iobuf.mutate_other"
// TAGS-DAG: @_ZN5folly5IOBuf12writableDataEv({{.*}}cir.std = "folly.iobuf.mutate_other"
// TAGS-DAG: @_ZNK5folly5IOBuf4dataEv({{.*}}cir.std = "folly.iobuf.data"
// TAGS-DAG: @_ZN5folly5IOBuf7reserveEmm({{.*}}cir.std = "folly.iobuf.mutate_other"
// TAGS-DAG: @_ZN5follyeqIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEbRKNS_14basic_fbstringIT_T0_T1_T2_EESD_({{.*}}cir.std = "folly.fbstring.equal_str_str"
// TAGS-DAG: @_ZN5follyeqIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEbRKNS_14basic_fbstringIT_T0_T1_T2_EEPKS7_({{.*}}cir.std = "folly.fbstring.equal_str_cstr"
// TAGS-DAG: @_ZN5follyeqIcSt11char_traitsIcESaIcENS_13fbstring_coreIcEEEEbPKT_RKNS_14basic_fbstringIS6_T0_T1_T2_EE({{.*}}cir.std = "folly.fbstring.equal_cstr_str"

// MASKED-LABEL: cir.func dso_local @_Z12fbvec_checks
// MASKED: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv(

// AUDITED-LABEL: cir.func dso_local @_Z12fbvec_checks
// AUDITED-NOT: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv(
// AUDITED-LABEL: cir.func dso_local @_Z17smallvec_policies
// AUDITED-NOT: cir.call @_ZNK5folly12small_vectorIiLm8EvE4sizeEv(
// AUDITED: cir.const #cir.int<0> : !u64i
// AUDITED-LABEL: cir.func dso_local @_Z12eq_fbstrings
// AUDITED-SAME: cir.std_readonly_nocapture = array<i32: 0, 1>
// AUDITED-LABEL: cir.func dso_local @_Z14copy_fbvec_pod
// AUDITED-SAME: cir.std_readonly_nocapture = array<i32: 0>
// AUDITED-LABEL: cir.func dso_local @_Z17copy_smallvec_pod
// AUDITED-SAME: cir.std_readonly_nocapture = array<i32: 0>
// AUDITED-LABEL: cir.func dso_local @_Z25copy_fbvec_fbstring_no_ro
// AUDITED-NOT: cir.std_readonly_nocapture
// AUDITED-LABEL: cir.func dso_local @_Z25copy_fbvec_nonconst_no_ro
// AUDITED-NOT: cir.std_readonly_nocapture
// AUDITED-LABEL: cir.func dso_local @_Z25copy_fbvec_volatile_no_ro
// AUDITED-NOT: cir.std_readonly_nocapture
// AUDITED-LABEL: cir.func dso_local @_Z26copy_smallvec_narrow_no_ro
// AUDITED-NOT: cir.std_readonly_nocapture
// AUDITED: cir.return

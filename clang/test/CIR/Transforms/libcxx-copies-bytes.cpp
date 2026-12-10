// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-raise -mllvm -cir-std-keep-tags %s -o - \
// RUN:   | FileCheck %s

// Verifies the shared `elementCopiesBytes` / `elementMovesAsBytes` rules in
// `LibcxxModel`: positive controls receive `cir.std_readonly_nocapture`, while
// non-const / rvalue-ref-qualified / constrained copy members, operator=
// templates, variadic `using Bases::operator=...;` (`UsingPackDecl`),
// `volatile` / `_Atomic` types, `const`-qualified records in `std::pair`, and
// arrays of non-trivial-copy-selectable records do not.

using size_t = decltype(sizeof(0));
namespace std {
inline namespace __1 {
template <class T> struct allocator {
  using value_type = T;
};
template <class A, class B> struct pair {
  A first;
  B second;
};
template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_ = nullptr;
  T *__end_ = nullptr;
  T *__cap_ = nullptr;
  [[no_unique_address]] Alloc __alloc_;

public:
  vector() noexcept;
  vector(const vector &);
  ~vector() noexcept;
  size_t size() const noexcept;
};
} // namespace __1
} // namespace std

struct GoodPod {
  int x = 0;
};

struct NonConstCopy {
  int x = 0;
  NonConstCopy() = default;
  NonConstCopy(NonConstCopy &) = default;
  NonConstCopy &operator=(const NonConstCopy &) = default;
};

struct TemplateAssign {
  int x = 0;
  TemplateAssign() = default;
  TemplateAssign(const TemplateAssign &) = default;
  TemplateAssign &operator=(TemplateAssign &) = default;
  template <class U> TemplateAssign &operator=(const U &) { return *this; }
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

template <bool B> struct ConstrainedCopy {
  int x = 0;
  ConstrainedCopy() = default;
  ConstrainedCopy(ConstrainedCopy &) = default;
  ConstrainedCopy(const ConstrainedCopy &) requires B = default;
  ConstrainedCopy &operator=(const ConstrainedCopy &) = default;
};

struct VolatileField {
  volatile int x;
};

struct AtomicField {
  _Atomic(int) x;
};

size_t ok_pod(const std::vector<GoodPod> &src) {
  std::vector<GoodPod> copy(src);
  return copy.size();
}

size_t ok_const_scalar_pair(const std::vector<std::pair<const int, int>> &src) {
  (void)sizeof(std::pair<const int, int>);
  std::vector<std::pair<const int, int>> copy(src);
  return copy.size();
}

size_t bad_nonconst_copy(const std::vector<NonConstCopy> &src) {
  std::vector<NonConstCopy> copy(src);
  return copy.size();
}

size_t bad_template_assign(const std::vector<TemplateAssign> &src) {
  std::vector<TemplateAssign> copy(src);
  return copy.size();
}

size_t bad_rval_qual_assign(const std::vector<RvalQualAssign> &src) {
  std::vector<RvalQualAssign> copy(src);
  return copy.size();
}

size_t bad_pack_using_assign(const std::vector<PackDerived<PackBase>> &src) {
  std::vector<PackDerived<PackBase>> copy(src);
  return copy.size();
}

size_t bad_constrained_copy(const std::vector<ConstrainedCopy<false>> &src) {
  std::vector<ConstrainedCopy<false>> copy(src);
  return copy.size();
}

size_t bad_volatile_pair(const std::vector<std::pair<volatile int, int>> &src) {
  std::vector<std::pair<volatile int, int>> copy(src);
  return copy.size();
}

size_t bad_volatile_field(const std::vector<VolatileField> &src) {
  std::vector<VolatileField> copy(src);
  return copy.size();
}

size_t bad_atomic_field(const std::vector<AtomicField> &src) {
  std::vector<AtomicField> copy(src);
  return copy.size();
}

size_t bad_const_record_pair(
    const std::vector<std::pair<const GoodPod, int>> &src) {
  std::vector<std::pair<const GoodPod, int>> copy(src);
  return copy.size();
}

struct PairTag {
  int x = 0;
};
template <class T> struct PairWrap {
  T x = 0;
};

namespace std {
inline namespace __1 {
template <> struct pair<PairTag, int> {
  PairTag first{};
  int second = 0;
  pair() = default;
  pair(const pair &);
};
template <class T> struct pair<PairWrap<T>, int> {
  PairWrap<T> first{};
  int second = 0;
  pair() = default;
  pair(const pair &);
};
} // namespace __1
} // namespace std

size_t bad_const_nested_pair(
    const std::vector<std::pair<const std::pair<GoodPod, GoodPod>, int>> &src) {
  (void)sizeof(std::pair<const std::pair<GoodPod, GoodPod>, int>);
  (void)sizeof(std::pair<GoodPod, GoodPod>);
  std::vector<std::pair<const std::pair<GoodPod, GoodPod>, int>> copy(src);
  return copy.size();
}

size_t bad_explicit_std_pair(
    const std::vector<std::pair<PairTag, int>> &src) {
  (void)sizeof(std::pair<PairTag, int>);
  std::vector<std::pair<PairTag, int>> copy(src);
  return copy.size();
}

size_t bad_partial_std_pair(
    const std::vector<std::pair<PairWrap<int>, int>> &src) {
  (void)sizeof(std::pair<PairWrap<int>, int>);
  std::vector<std::pair<PairWrap<int>, int>> copy(src);
  return copy.size();
}

size_t bad_array_in_pair(
    const std::vector<std::pair<NonConstCopy[2], int>> &src) {
  std::vector<std::pair<NonConstCopy[2], int>> copy(src);
  return copy.size();
}

// CHECK-LABEL: cir.func dso_local @_Z6ok_pod
// CHECK-SAME: cir.std_readonly_nocapture = array<i32: 0>
// CHECK-LABEL: cir.func dso_local @_Z20ok_const_scalar_pair
// CHECK-SAME: cir.std_readonly_nocapture = array<i32: 0>
// CHECK-LABEL: cir.func dso_local @_Z17bad_nonconst_copy
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z19bad_template_assign
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z20bad_rval_qual_assign
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z21bad_pack_using_assign
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z20bad_constrained_copy
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z17bad_volatile_pair
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z18bad_volatile_field
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z16bad_atomic_field
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z21bad_const_record_pair
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z21bad_const_nested_pair
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z21bad_explicit_std_pair
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z20bad_partial_std_pair
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-LABEL: cir.func dso_local @_Z17bad_array_in_pair
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK: cir.return

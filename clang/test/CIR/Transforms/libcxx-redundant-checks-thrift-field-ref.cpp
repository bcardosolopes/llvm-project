// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -mllvm -cir-libcxx-redundant-checks \
// RUN:   -emit-cir %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=OFF
//
// Verifies `-cir-libcxx-redundant-checks` eliminates redundant `throw_if_unset`
// checks on `apache::thrift::optional_field_ref<T>` and
// `apache::thrift::union_field_ref<T, Alloc>` when dominated by `has_value()`
// or `operator bool()` with no intervening mutation, while preserving checks
// on unguarded accesses, after `reset()` / unknown calls / aliased owner
// writes, across distinct union fields, and on explicit specializations.

using uint8_t = unsigned char;
using int16_t = short;

namespace std {
template <typename T, T V>
struct integral_constant {
  static constexpr T value = V;
};
using true_type = integral_constant<bool, true>;
using false_type = integral_constant<bool, false>;
template <bool B, typename T, typename F>
struct conditional { using type = T; };
template <typename T, typename F>
struct conditional<false, T, F> { using type = F; };
template <bool B, typename T, typename F>
using conditional_t = typename conditional<B, T, F>::type;
template <typename T>
struct remove_reference { using type = T; };
template <typename T>
struct remove_reference<T&> { using type = T; };
template <typename T>
using remove_reference_t = typename remove_reference<T>::type;
template <typename T>
inline constexpr bool is_const_v = false;
template <typename T>
inline constexpr bool is_const_v<const T> = true;
template <typename T>
inline constexpr bool is_reference_v = false;
template <typename T>
inline constexpr bool is_reference_v<T&> = true;
struct string_view {
  const char* p;
  __SIZE_TYPE__ n;
  constexpr string_view(const char* s) : p(s), n(0) {}
};
} // namespace std

namespace apache::thrift {
namespace detail {

[[noreturn]] void throw_on_bad_optional_field_access();
[[noreturn]] void throw_on_bad_union_field_access();
[[noreturn]] void throw_on_bad_union_field_access(std::string_view union_name,
                                                  int16_t accessed_field_id,
                                                  int16_t active_field_id);
[[noreturn]] void throw_on_nullptr_dereferencing();

template <bool kIsConst>
class BitRef {
  using Isset = std::conditional_t<kIsConst, const uint8_t, uint8_t>;
  Isset* ptr_;
  uint8_t bit_;

 public:
  BitRef(Isset& isset, uint8_t bit) : ptr_(&isset), bit_(bit) {}
  explicit operator bool() const { return (*ptr_ & (uint8_t(1) << bit_)) != 0; }
  void operator=(bool flag) {
    if constexpr (!kIsConst) {
      if (flag)
        *ptr_ |= (uint8_t(1) << bit_);
      else
        *ptr_ &= ~(uint8_t(1) << bit_);
    }
  }
};

struct UnionVTable {
  const char* (*get_class_name)();
  int16_t (*get_active_field)(const void*);
  void (*reset)(void*);
};

template <typename T>
class boxed_value_ptr {
  T* ptr_;

 public:
  using element_type = T;
  explicit boxed_value_ptr(T* p = nullptr) : ptr_(p) {}
  explicit operator bool() const noexcept { return ptr_ != nullptr; }
  T& operator*() noexcept { return *ptr_; }
  const T& operator*() const noexcept { return *ptr_; }
  void reset() noexcept { ptr_ = nullptr; }
};

} // namespace detail

template <typename T>
class optional_field_ref {
  static_assert(std::is_reference_v<T>);
  using value_type = std::remove_reference_t<T>;
  using reference_type = T;
  using BitRef = detail::BitRef<std::is_const_v<value_type>>;

 public:
  optional_field_ref(reference_type value,
                     std::conditional_t<std::is_const_v<value_type>,
                                        const uint8_t, uint8_t>& isset,
                     uint8_t bit = 0)
      : value_(value), bitref_(isset, bit) {}

  bool has_value() const { return static_cast<bool>(bitref_); }
  explicit operator bool() const { return has_value(); }

  reference_type value() {
    throw_if_unset();
    return static_cast<reference_type>(value_);
  }
  reference_type value() const {
    throw_if_unset();
    return static_cast<reference_type>(value_);
  }
  reference_type operator*() { return value(); }
  reference_type operator*() const {
    throw_if_unset();
    return static_cast<reference_type>(value_);
  }
  value_type* operator->() {
    throw_if_unset();
    return &value_;
  }
  value_type* operator->() const {
    throw_if_unset();
    return &value_;
  }

  void reset() { bitref_ = false; }

 private:
  void throw_if_unset() const {
    if (!bitref_)
      detail::throw_on_bad_optional_field_access();
  }

  value_type& value_;
  BitRef bitref_;
};

struct CustomTag {};
template <>
class optional_field_ref<CustomTag&> {
  CustomTag& v_;
  bool set_;

 public:
  optional_field_ref(CustomTag& v, bool s) : v_(v), set_(s) {}
  bool has_value() const { return set_; }
  CustomTag& value() {
    throw_if_unset();
    return v_;
  }
  void throw_if_unset() const {
    if (!set_)
      detail::throw_on_bad_optional_field_access();
  }
};

template <typename T, typename Boxed = std::false_type>
class union_field_ref {
  using value_type = std::remove_reference_t<T>;
  using reference_type = T;

 public:
  union_field_ref(void* owner, value_type& storage, int& type, int field_type,
                  detail::UnionVTable vt, value_type* boxed_ptr = nullptr)
      : owner_(owner),
        storage_value_(storage),
        type_(type),
        field_type_(field_type),
        vtable_(vt),
        boxed_ptr_(boxed_ptr) {}

  bool has_value() const { return type_ == field_type_; }
  explicit operator bool() const { return has_value(); }

  reference_type value() {
    throw_if_unset();
    return static_cast<reference_type>(get_value());
  }
  reference_type value() const {
    throw_if_unset();
    return static_cast<reference_type>(get_value());
  }
  reference_type operator*() { return value(); }
  reference_type operator*() const {
    throw_if_unset();
    return static_cast<reference_type>(get_value());
  }
  value_type* operator->() {
    throw_if_unset();
    return &get_value();
  }
  value_type* operator->() const {
    throw_if_unset();
    return &get_value();
  }

  void reset() {
    if (has_value())
      vtable_.reset(owner_);
  }

 private:
  void throw_if_unset() const {
    if (!has_value())
      detail::throw_on_bad_union_field_access(
          vtable_.get_class_name(), static_cast<int16_t>(field_type_),
          vtable_.get_active_field(owner_));
  }

  value_type& get_value() const { return get_value(Boxed{}); }
  value_type& get_value(std::false_type) const { return storage_value_; }
  value_type& get_value(std::true_type) const {
    if (boxed_ptr_ == nullptr)
      detail::throw_on_nullptr_dereferencing();
    return *boxed_ptr_;
  }

  void* owner_;
  value_type& storage_value_;
  int& type_;
  int field_type_;
  detail::UnionVTable vtable_;
  value_type* boxed_ptr_;
};

template <typename T>
class optional_boxed_field_ref {
  using storage_type = std::remove_reference_t<T>;
  using element_type = std::conditional_t<
      std::is_const_v<storage_type>,
      const typename storage_type::element_type,
      typename storage_type::element_type>;

 public:
  explicit optional_boxed_field_ref(storage_type& v) : value_(v) {}

  bool has_value() const noexcept { return static_cast<bool>(value_); }
  explicit operator bool() const noexcept { return has_value(); }

  element_type& value() {
    throw_if_unset();
    return *value_;
  }
  element_type& value() const {
    throw_if_unset();
    return *value_;
  }
  element_type& operator*() { return value(); }
  element_type& operator*() const {
    throw_if_unset();
    return *value_;
  }
  element_type* operator->() {
    throw_if_unset();
    return &*value_;
  }
  element_type* operator->() const {
    throw_if_unset();
    return &*value_;
  }
  void reset() noexcept { value_.reset(); }

 private:
  void throw_if_unset() const {
    if (!has_value())
      detail::throw_on_bad_optional_field_access();
  }

  storage_type& value_;
};

} // namespace apache::thrift

struct Pair {
  int a;
  int b;
};

void opaque_call();

// --- Positive tests: optional_field_ref ---

// CHECK-LABEL: cir.func {{.*}}@_Z15opt_ref_has_val
// CHECK: cir.call @_ZN6apache6thrift18optional_field_refIRKiE5valueEv.nochk(
// OFF-LABEL: cir.func {{.*}}@_Z15opt_ref_has_val
// OFF-NOT: .nochk(
int opt_ref_has_val(apache::thrift::optional_field_ref<const int&> r) {
  if (r.has_value())
    return r.value();
  return 0;
}

// CHECK-LABEL: cir.func {{.*}}@_Z16opt_ref_bool_ops
// CHECK: cir.call @_ZN6apache6thrift18optional_field_refIR4PairEdeEv.nochk(
// CHECK: cir.call @_ZN6apache6thrift18optional_field_refIR4PairEptEv.nochk(
int opt_ref_bool_ops(apache::thrift::optional_field_ref<Pair&> r) {
  if (!r)
    return 0;
  int x = (*r).a;
  int y = r->b;
  return x + y;
}

// CHECK-LABEL: cir.func {{.*}}@_Z17opt_ref_const_ops
// CHECK: cir.call @_ZNK6apache6thrift18optional_field_refIRK4PairEdeEv.nochk(
// CHECK: cir.call @_ZNK6apache6thrift18optional_field_refIRK4PairEptEv.nochk(
int opt_ref_const_ops(const apache::thrift::optional_field_ref<const Pair&>& r) {
  if (r.has_value()) {
    int x = (*r).a;
    int y = r->b;
    return x + y;
  }
  return -1;
}

// --- Positive tests: union_field_ref ---

// CHECK-LABEL: cir.func {{.*}}@_Z17union_ref_has_val
// CHECK: cir.call @_ZN6apache6thrift15union_field_refIRiSt17integral_constantIbLb0EEE5valueEv.nochk(
int union_ref_has_val(apache::thrift::union_field_ref<int&> u) {
  if (u.has_value())
    return u.value();
  return 0;
}

// CHECK-LABEL: cir.func {{.*}}@_Z18union_ref_bool_ops
// CHECK: cir.call @_ZN6apache6thrift15union_field_refIR4PairSt17integral_constantIbLb0EEEdeEv.nochk(
// CHECK: cir.call @_ZN6apache6thrift15union_field_refIR4PairSt17integral_constantIbLb0EEEptEv.nochk(
int union_ref_bool_ops(apache::thrift::union_field_ref<Pair&> u) {
  if (!u)
    return 0;
  return (*u).a + u->b;
}

// Boxed union_field_ref: `throw_if_unset()` is dropped in `.nochk`, while
// `get_value(std::true_type)`'s `throw_on_nullptr_dereferencing` is preserved!
// CHECK-LABEL: cir.func {{.*}}@_Z15union_ref_boxed
// CHECK: cir.call @_ZN6apache6thrift15union_field_refIRiSt17integral_constantIbLb1EEE5valueEv.nochk(
// CHECK-LABEL: cir.func {{.*}}@_ZN6apache6thrift15union_field_refIRiSt17integral_constantIbLb1EEE5valueEv.nochk(
// CHECK-NOT: throw_if_unset
// CHECK: cir.call @_ZNK6apache6thrift15union_field_refIRiSt17integral_constantIbLb1EEE9get_valueEv(
int union_ref_boxed(apache::thrift::union_field_ref<int&, std::true_type> u) {
  if (u.has_value())
    return u.value();
  return 0;
}

// --- Negative / soundness tests ---

// CHECK-LABEL: cir.func {{.*}}@_Z17opt_ref_unguarded
// CHECK-NOT: .nochk(
int opt_ref_unguarded(apache::thrift::optional_field_ref<const int&> r) {
  return r.value();
}

// CHECK-LABEL: cir.func {{.*}}@_Z19opt_ref_after_reset
// CHECK-NOT: .nochk(
int opt_ref_after_reset(apache::thrift::optional_field_ref<int&> r) {
  if (r.has_value()) {
    r.reset();
    return r.value();
  }
  return 0;
}

// CHECK-LABEL: cir.func {{.*}}@_Z20opt_ref_after_opaque
// CHECK-NOT: .nochk(
int opt_ref_after_opaque(apache::thrift::optional_field_ref<const int&> r) {
  if (r.has_value()) {
    opaque_call();
    return r.value();
  }
  return 0;
}

// Direct write to owning local struct's isset byte must invalidate the guard!
// CHECK-LABEL: cir.func {{.*}}@_Z25opt_ref_owner_isset_write
// CHECK-NOT: .nochk(
int opt_ref_owner_isset_write(int x) {
  uint8_t isset = 1;
  apache::thrift::optional_field_ref<int&> r(x, isset, 0);
  if (r.has_value()) {
    isset = 0;
    return r.value();
  }
  return 0;
}

// Guarding union field u1 must NEVER drop the check on distinct field u2!
// CHECK-LABEL: cir.func {{.*}}@_Z21union_ref_other_field
// CHECK-NOT: .nochk(
int union_ref_other_field(apache::thrift::union_field_ref<int&> u1,
                          apache::thrift::union_field_ref<int&> u2) {
  if (u1.has_value())
    return u2.value();
  return 0;
}

// CHECK-LABEL: cir.func {{.*}}@_Z21union_ref_after_reset
// CHECK-NOT: .nochk(
int union_ref_after_reset(apache::thrift::union_field_ref<int&> u) {
  if (u.has_value()) {
    u.reset();
    return u.value();
  }
  return 0;
}

// Explicit specialization must NEVER be recognized!
// CHECK-LABEL: cir.func {{.*}}@_Z21opt_ref_explicit_spec
// CHECK-NOT: .nochk(
apache::thrift::CustomTag&
opt_ref_explicit_spec(apache::thrift::optional_field_ref<apache::thrift::CustomTag&> r) {
  if (r.has_value())
    return r.value();
  return r.value();
}

// --- optional_boxed_field_ref positive & negative tests ---

// CHECK-LABEL: cir.func {{.*}}@_Z17boxed_ref_has_val
// CHECK: cir.call @_ZN6apache6thrift24optional_boxed_field_refIRKNS0_6detail15boxed_value_ptrIiEEE5valueEv.nochk(
int boxed_ref_has_val(
    apache::thrift::optional_boxed_field_ref<
        const apache::thrift::detail::boxed_value_ptr<int>&> r) {
  if (r.has_value())
    return r.value();
  return 0;
}

// CHECK-LABEL: cir.func {{.*}}@_Z18boxed_ref_bool_ops
// CHECK: cir.call @_ZN6apache6thrift24optional_boxed_field_refIRNS0_6detail15boxed_value_ptrI4PairEEEdeEv.nochk(
// CHECK: cir.call @_ZN6apache6thrift24optional_boxed_field_refIRNS0_6detail15boxed_value_ptrI4PairEEEptEv.nochk(
int boxed_ref_bool_ops(
    apache::thrift::optional_boxed_field_ref<
        apache::thrift::detail::boxed_value_ptr<Pair>&> r) {
  if (!r)
    return 0;
  return (*r).a + r->b;
}

// CHECK-LABEL: cir.func {{.*}}@_Z21boxed_ref_after_reset
// CHECK-NOT: .nochk(
int boxed_ref_after_reset(
    apache::thrift::optional_boxed_field_ref<
        apache::thrift::detail::boxed_value_ptr<int>&> r) {
  if (r.has_value()) {
    r.reset();
    return r.value();
  }
  return 0;
}

// CHECK-LABEL: cir.func {{.*}}@_Z19boxed_ref_unguarded
// CHECK-NOT: .nochk(
int boxed_ref_unguarded(
    apache::thrift::optional_boxed_field_ref<
        const apache::thrift::detail::boxed_value_ptr<int>&> r) {
  return r.value();
}

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `LibcxxRedundantChecks` drops proven bounds/engagement/alternative
// checks on `cuda::std::array<T, N>::at()`, `cuda::std::optional<T>::value()`,
// and `cuda::std::get<I/T>(cuda::std::variant<Ts...>)` while keeping unguarded
// accesses and zero-sized `cuda::std::array<T, 0>` checked.

using size_t = __SIZE_TYPE__;

namespace cuda {
namespace std {
inline namespace __4 {

[[noreturn]] void __throw_out_of_range(const char *);
[[noreturn]] void __throw_bad_optional_access();
[[noreturn]] void __throw_bad_variant_access();

template <class T, size_t N> struct array {
  T __elems_[N == 0 ? 1 : N];
  constexpr size_t size() const noexcept { return N; }
  const T &at(size_t n) const {
    if (n >= N)
      __throw_out_of_range("array::at");
    return __elems_[n];
  }
};

template <class T> struct __optional_storage_base {
  bool __engaged_;
  T __val_;
  bool has_value() const noexcept { return __engaged_; }
  const T &__get() const noexcept { return __val_; }
};

template <class T> struct optional : __optional_storage_base<T> {
  const T &value() const & {
    if (!this->has_value())
      __throw_bad_optional_access();
    return this->__get();
  }
};

template <class... Ts> struct variant {
  size_t __idx_;
  union {
    float f_;
    int i_;
  };
  size_t index() const noexcept { return __idx_; }
};

template <size_t I, class V>
const float &__generic_get(const V &v) {
  if (v.index() != I)
    __throw_bad_variant_access();
  return v.f_;
}

template <size_t I, class... Ts>
const float &get(const variant<Ts...> &v) {
  return __generic_get<I>(v);
}

} // namespace __4
} // namespace std
} // namespace cuda

// 1. Positive: loop-proven `cuda::std::array<float, 16>::at(i)` calls `.nochk`.
// ON-LABEL: cir.func dso_local @_Z13cuda_array_okRKN4cuda3std3__45arrayIfLm16EEE(
// ON: cir.call @_ZNK4cuda3std3__45arrayIfLm16EE2atEm.nochk(
// ON-NOT: cir.call @_ZNK4cuda3std3__45arrayIfLm16EE2atEm(
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z13cuda_array_okRKN4cuda3std3__45arrayIfLm16EEE(
// OFF: cir.call @_ZNK4cuda3std3__45arrayIfLm16EE2atEm(
float cuda_array_ok(const cuda::std::array<float, 16> &a) {
  float s = 0.0f;
  for (size_t i = 0; i < a.size(); ++i)
    s += a.at(i);
  return s;
}

// 2. Positive: branch-guarded `cuda::std::optional<float>::value()` -> `.nochk`.
// ON-LABEL: cir.func dso_local @_Z11cuda_opt_okRKN4cuda3std3__48optionalIfEE(
// ON: cir.call @_ZNKR4cuda3std3__48optionalIfE5valueEv.nochk(
// ON: cir.return
float cuda_opt_ok(const cuda::std::optional<float> &o) {
  if (o.has_value())
    return o.value();
  return 0.0f;
}

// 3. Positive: index-guarded `cuda::std::get<0>(variant)` -> `.nochk`.
// ON-LABEL: cir.func dso_local @_Z11cuda_var_okRKN4cuda3std3__47variantIJfiEEE(
// ON: cir.call @_ZN4cuda3std3__43getILm0EJfiEEERKfRKNS1_7variantIJDpT0_EEE.nochk(
// ON: cir.return
float cuda_var_ok(const cuda::std::variant<float, int> &v) {
  if (v.index() == 0)
    return cuda::std::get<0>(v);
  return 0.0f;
}

// 4. Negative: unguarded `array::at`, `optional::value`, `variant::get`, and
//    zero-sized `array<float, 0>` stay checked!
// ON-LABEL: cir.func dso_local @_Z14cuda_unguardedRKN4cuda3std3__45arrayIfLm16EEERKNS2_IfLm0EEERKNS1_8optionalIfEERKNS1_7variantIJfiEEEm(
// ON: cir.call @_ZNK4cuda3std3__45arrayIfLm16EE2atEm(
// ON: cir.call @_ZNK4cuda3std3__45arrayIfLm0EE2atEm(
// ON: cir.call @_ZNKR4cuda3std3__48optionalIfE5valueEv(
// ON: cir.call @_ZN4cuda3std3__43getILm0EJfiEEERKfRKNS1_7variantIJDpT0_EEE(
// ON: cir.return
float cuda_unguarded(const cuda::std::array<float, 16> &a,
                     const cuda::std::array<float, 0> &z,
                     const cuda::std::optional<float> &o,
                     const cuda::std::variant<float, int> &v, size_t idx) {
  return a.at(idx) + z.at(0) + o.value() + cuda::std::get<0>(v);
}

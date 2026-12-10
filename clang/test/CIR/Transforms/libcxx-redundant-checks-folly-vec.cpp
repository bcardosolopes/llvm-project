// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-libcxx-redundant-checks -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies Wave 38 `folly::small_vector` and `folly::fbvector` `at()` check
// elimination in `-mllvm -cir-libcxx-redundant-checks`:
// 1. Branch guards `i < v.size()` and `!v.empty()` via
//    `classifyGuardContainerCall` redirect `at()` to `.nochk`.
// 2. Unsigned `for (size_t i = 0; i < v.size(); ++i)` (and arbitrary unsigned
//    start/stride) redirects `at(i)` to `.nochk` via
//    `provenBySizeBoundedForLoop`.
// 3. Refuses unguarded `at()`, signed loop IV, IV mutated inside loop body,
//    opaque/mutating call inside loop body, and `optnone`.

using size_t = __SIZE_TYPE__;

namespace std {
class out_of_range {
public:
  explicit out_of_range(const char *);
};
template <class T> struct allocator {};
} // namespace std

namespace folly {
template <class Ex, class... Args> [[noreturn]] void throw_exception(Args &&...);

template <class T, size_t N, class Policy = void> class small_vector {
  T *data_;
  size_t sz_;
public:
  size_t size() const noexcept { return sz_; }
  bool empty() const noexcept { return sz_ == 0; }
  const T &operator[](size_t i) const noexcept { return data_[i]; }
  T &operator[](size_t i) noexcept { return data_[i]; }
  const T &at(size_t i) const {
    if (i >= size())
      throw_exception<std::out_of_range>("small_vector::at");
    return (*this)[i];
  }
  T &at(size_t i) {
    if (i >= size())
      throw_exception<std::out_of_range>("small_vector::at");
    return (*this)[i];
  }
  void clear();
};

template <class T, class Alloc = std::allocator<T>> class fbvector {
  T *b_, *e_;
public:
  size_t size() const noexcept { return size_t(e_ - b_); }
  bool empty() const noexcept { return b_ == e_; }
  const T &operator[](size_t i) const noexcept { return b_[i]; }
  const T &at(size_t i) const {
    if (i >= size())
      throw_exception<std::out_of_range>("fbvector::at");
    return (*this)[i];
  }
};
} // namespace folly

void opaque_mutator();

// 1. Positive: branch-guarded `i < v.size()` and `!v.empty()` on
//    `folly::small_vector` and `folly::fbvector` call `.nochk`.
// ON-LABEL: cir.func dso_local @_Z13sv_at_guarded
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm.nochk(
// OFF-LABEL: cir.func dso_local @_Z13sv_at_guarded
// OFF-NOT: .nochk
int sv_at_guarded(const folly::small_vector<int, 4> &v, size_t i) {
  return i < v.size() ? v.at(i) : -1;
}

// ON-LABEL: cir.func dso_local @_Z14sv_at_nonempty
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm.nochk(
int sv_at_nonempty(const folly::small_vector<int, 4> &v) {
  return !v.empty() ? v.at(0) : -1;
}

// ON-LABEL: cir.func dso_local @_Z14fbv_at_guarded
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE2atEm.nochk(
int fbv_at_guarded(const folly::fbvector<int> &v, size_t i) {
  return i < v.size() ? v.at(i) : -1;
}

// 2. Positive: unsigned `for (size_t i = ...; i < v.size(); ...)` loops
//    redirect `at(i)` to `.nochk` on both `small_vector` and `fbvector`.
// ON-LABEL: cir.func dso_local @_Z10sv_at_loop
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm.nochk(
int sv_at_loop(const folly::small_vector<int, 4> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v.at(i);
  return sum;
}

// ON-LABEL: cir.func dso_local @_Z14sv_at_mut_loop
// ON: cir.call @_ZN5folly12small_vectorIiLm4EvE2atEm.nochk(
int sv_at_mut_loop(folly::small_vector<int, 4> &v, size_t start, size_t step) {
  int sum = 0;
  for (size_t i = start; i < v.size(); i += step)
    sum += v.at(i);
  return sum;
}

// ON-LABEL: cir.func dso_local @_Z11fbv_at_loop
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE2atEm.nochk(
int fbv_at_loop(const folly::fbvector<int> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v.at(i);
  return sum;
}

// 3. Negative: opaque call inside loop body may mutate `v` -> MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z19sv_loop_opaque_kept
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm(
// ON-NOT: .nochk
int sv_loop_opaque_kept(const folly::small_vector<int, 4> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i) {
    opaque_mutator();
    sum += v.at(i);
  }
  return sum;
}

// 4. Negative: IV mutated inside loop body -> MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z19sv_loop_iv_mut_kept
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm(
// ON-NOT: .nochk
int sv_loop_iv_mut_kept(const folly::small_vector<int, 4> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i) {
    i += 10;
    sum += v.at(i);
  }
  return sum;
}

// 5. Negative: signed loop IV -> MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z19sv_loop_signed_kept
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm(
// ON-NOT: .nochk
int sv_loop_signed_kept(const folly::small_vector<int, 4> &v, int start) {
  int sum = 0;
  for (int i = start; i < (int)v.size(); ++i)
    sum += v.at((size_t)i);
  return sum;
}

// 6. Negative: unguarded `at()` and `optnone` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z17sv_unguarded_kept
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm(
// ON-NOT: .nochk
int sv_unguarded_kept(const folly::small_vector<int, 4> &v, size_t i) {
  return v.at(i);
}

// ON-LABEL: cir.func no_inline optnone dso_local @_Z15sv_optnone_kept
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm(
// ON-NOT: .nochk
__attribute__((optnone)) int
sv_optnone_kept(const folly::small_vector<int, 4> &v, size_t i) {
  return i < v.size() ? v.at(i) : -1;
}

// 7. Negative (Wave 38 V2): container pointer held in local slot and reseated
//    inside the loop body after `cond` checked `i < a.size()` -> MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z23sv_loop_ptr_reseat_kept
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm(
// ON-NOT: .nochk
int sv_loop_ptr_reseat_kept(const folly::small_vector<int, 4> &a,
                            const folly::small_vector<int, 4> &b) {
  const folly::small_vector<int, 4> *p = &a;
  int sum = 0;
  for (size_t i = 0; i < p->size(); ++i) {
    p = &b;
    sum += p->at(i);
  }
  return sum;
}

// 8. Negative (Wave 45): `uintptr_t` integer slot holding container address
//    reseated inside the loop body -> MUST stay checked (pins `boundAddrSlots`)!
// ON-LABEL: cir.func dso_local @_Z27sv_loop_uintptr_reseat_kept
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm(
// ON-NOT: .nochk
int sv_loop_uintptr_reseat_kept(const folly::small_vector<int, 4> &a,
                                const folly::small_vector<int, 4> &b) {
  __UINTPTR_TYPE__ addr = reinterpret_cast<__UINTPTR_TYPE__>(&a);
  int sum = 0;
  for (size_t i = 0;
       i < reinterpret_cast<const folly::small_vector<int, 4> *>(addr)->size();
       ++i) {
    addr = reinterpret_cast<__UINTPTR_TYPE__>(&b);
    sum += reinterpret_cast<const folly::small_vector<int, 4> *>(addr)->at(i);
  }
  return sum;
}

// 9. Negative (Wave 45): 36-step inline SSA pointer derivation chain exceeding
//    `collectAddressSlots`'s 32-step cap -> MUST fail closed and stay checked!
// ON-LABEL: cir.func dso_local @_Z28sv_loop_deep_addr_chain_kept
// ON: cir.call @_ZNK5folly12small_vectorIiLm4EvE2atEm(
// ON-NOT: .nochk
#define W45_HOP2(p, d) (((p) + (d)) - (d))
#define W45_HOP8(p, d) W45_HOP2(W45_HOP2(W45_HOP2(W45_HOP2(p, d), d), d), d)
#define W45_HOP36(p, d)                                                        \
  W45_HOP2(W45_HOP2(W45_HOP8(W45_HOP8(W45_HOP8(W45_HOP8(p, d), d), d), d), d), \
           d)
int sv_loop_deep_addr_chain_kept(const folly::small_vector<int, 4> &v,
                                 size_t zero) {
  int sum = 0;
  for (size_t i = 0; i < W45_HOP36(&v, zero)->size(); ++i)
    sum += W45_HOP36(&v, zero)->at(i);
  return sum;
}

// 10. Negative (Wave 38 follow-up, fail-first!): explicit MEMBER specialization
//     of `folly::small_vector<STag, 4>::size()` MUST be rejected by
//     `LibraryVetting.h`'s `isVettedLibraryMember` so its side effect and the
//     `at()` bounds check stay intact!
namespace user_sv_mspec {
struct STag {
  int v;
};
void size_spec_side_effect();
} // namespace user_sv_mspec

namespace folly {
template <>
size_t small_vector<user_sv_mspec::STag, 4, void>::size() const noexcept {
  user_sv_mspec::size_spec_side_effect();
  return 100;
}
} // namespace folly

// ON-LABEL: cir.func dso_local @_Z32sv_explicit_size_member_spec_neg
// ON: cir.call @_ZNK5folly12small_vectorIN13user_sv_mspec4STagELm4EvE4sizeEv(
// ON: cir.call @_ZNK5folly12small_vectorIN13user_sv_mspec4STagELm4EvE2atEm(
// ON-NOT: .nochk
int sv_explicit_size_member_spec_neg(
    const folly::small_vector<user_sv_mspec::STag, 4> &v, size_t i) {
  if (i < v.size())
    return v.at(i).v;
  return -1;
}

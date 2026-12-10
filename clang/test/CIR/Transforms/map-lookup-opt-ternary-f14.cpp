// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -DTEST_GLIBCXX_DEBUG=1 -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=DBG
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies Wave 39 extensions to `-mllvm -cir-map-lookup-opt`:
// 1. `cir.ternary` guard -> access fusion (`m.contains(k) ? m.at(k) : def`,
//    `!m.contains(k) ? def : m.at(k)`, and `m.contains(k) ? m[k] : def`) on
//    both `std::unordered_map` and `folly::F14FastMap`.
// 2. `folly::F14BasicMap` / `F14VectorMapImpl` inline `m.find(k) != m.end()`
//    fusion into `m.at(k)` and `m[k]` (with derived `F14VectorMapImpl::end()`
//    and `folly::detail::operator==`), reusing `find()`'s iterator directly
//    via `operator->` + `.second`.
// 3. Refuses wrong ternary arm, different key, custom stateful hasher, and
//    `optnone`.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class T> struct hash;
template <> struct hash<int> { size_t operator()(int x) const noexcept { return x; } };
template <class T> struct equal_to { bool operator()(const T &a, const T &b) const { return a == b; } };
template <class A, class B> struct pair { A first; B second; };

namespace __detail {
template <class V> struct _Hash_node { V val; };
template <class V> struct _Node_const_iterator {
  _Hash_node<V> *_M_cur;
  const V *operator->() const noexcept { return &_M_cur->val; }
};
template <class V> struct _Node_iterator {
  _Hash_node<V> *_M_cur;
  V *operator->() const noexcept { return &_M_cur->val; }
};
template <class V>
bool operator==(const _Node_const_iterator<V> &a,
                const _Node_const_iterator<V> &b) noexcept {
  return a._M_cur == b._M_cur;
}
} // namespace __detail

#ifdef TEST_GLIBCXX_DEBUG
inline namespace __debug {
#endif
template <class K, class V, class Hash = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<pair<const K, V>>>
class unordered_map {
  using P = pair<const K, V>;
  using CIt = __detail::_Node_const_iterator<P>;
  using It = __detail::_Node_iterator<P>;
  __detail::_Hash_node<P> *head_ = nullptr;

public:
  CIt find(const K &k) const;
  CIt end() const noexcept { return CIt{nullptr}; }
  It find_mut(const K &k);
  bool contains(const K &k) const { return !(find(k) == end()); }
  const V &at(const K &k) const {
    CIt it = find(k);
    if (it == end())
      __builtin_trap();
    return it->second;
  }
  V &operator[](const K &k) {
    It it = find_mut(k);
    return it->second;
  }
};
#ifdef TEST_GLIBCXX_DEBUG
} // namespace __debug
#endif
} // namespace std

namespace folly {
template <typename T, typename Enable = void> struct HeterogeneousAccessHash {};
template <typename T, typename Enable = void> struct HeterogeneousAccessEqualTo {};

struct CustomStatefulHash {
  mutable int calls = 0;
  size_t operator()(int x) const { return static_cast<size_t>(x + ++calls); }
};

namespace detail {
template <typename Derived, typename ValuePtr>
struct IteratorFacade {
  ValuePtr operator->() const { return static_cast<const Derived *>(this)->ptr; }
  friend bool operator==(const Derived &a, const Derived &b) {
    return a.ptr == b.ptr;
  }
};
} // namespace detail

namespace f14::detail {
template <typename Pair> struct F14ItemIter {
  Pair *ptr;
  bool atEnd() const { return ptr == nullptr; }
};

template <typename PairPtr>
struct VectorContainerIterator
    : folly::detail::IteratorFacade<VectorContainerIterator<PairPtr>, PairPtr> {
  PairPtr ptr;
};

template <typename Key, typename Mapped, typename HasherT, typename KeyEqualT,
          typename AllocT>
struct VectorContainerPolicy {
  using Hasher = HasherT;
  using KeyEqual = KeyEqualT;
  using Value = std::pair<const Key, Mapped>;
  using ItemIter = F14ItemIter<Value>;
  using Iter = VectorContainerIterator<Value *>;
  using ConstIter = VectorContainerIterator<const Value *>;
  Iter makeIter(ItemIter const &it) const { return Iter{{}, it.ptr}; }
  ConstIter makeConstIter(ItemIter const &it) const { return ConstIter{{}, it.ptr}; }
};

template <typename Policy> struct F14Table : Policy {
  using Value = typename Policy::Value;
  using ItemIter = typename Policy::ItemIter;
  Value *slot_;
  template <typename K> ItemIter find(K const &k) const {
    if (slot_ && slot_->first == k)
      return ItemIter{slot_};
    return ItemIter{nullptr};
  }
};

template <typename Policy> struct F14BasicMap {
  using Iter = typename Policy::Iter;
  using ConstIter = typename Policy::ConstIter;
  using Mapped = decltype(Policy::Value::second);
  F14Table<Policy> table_;

  template <typename K> bool contains(K const &k) const {
    return !table_.find(k).atEnd();
  }
  template <typename K> Iter find(K const &k) {
    return table_.makeIter(table_.find(k));
  }
  template <typename K> ConstIter find(K const &k) const {
    return table_.makeConstIter(table_.find(k));
  }
  Iter end() { return Iter{{}, nullptr}; }
  ConstIter end() const { return ConstIter{{}, nullptr}; }

  template <typename K> Mapped const &at(K const &k) const {
    auto it = find(k);
    if (it == end())
      __builtin_trap();
    return it->second;
  }
  template <typename K> Mapped &operator[](K const &k) {
    auto it = find(k);
    if (it == end())
      __builtin_trap();
    return it->second;
  }
};

template <typename Key, typename Mapped, typename H, typename Eq, typename Alloc>
struct F14VectorMapImpl
    : F14BasicMap<VectorContainerPolicy<Key, Mapped, H, Eq, Alloc>> {
  using Super = F14BasicMap<VectorContainerPolicy<Key, Mapped, H, Eq, Alloc>>;
  using typename Super::ConstIter;
  using typename Super::Iter;
  Iter end() { return Iter{{}, nullptr}; }
  ConstIter end() const { return ConstIter{{}, nullptr}; }
};
} // namespace f14::detail

template <typename Key, typename Mapped,
          typename H = HeterogeneousAccessHash<Key>,
          typename Eq = HeterogeneousAccessEqualTo<Key>,
          typename Alloc = std::allocator<std::pair<const Key, Mapped>>>
struct F14FastMap : f14::detail::F14VectorMapImpl<Key, Mapped, H, Eq, Alloc> {};
} // namespace folly

// 1. Positive: `std::unordered_map` `m.contains(k) ? m.at(k) : -1` fuses!
// ON-LABEL: cir.func dso_local @_Z20std_tern_contains_at
// ON-NOT: 8containsE
// ON: cir.call @_ZNKSt13unordered_mapIiiSt4hashIiESt8equal_toIiESaISt4pairIKiiEEE4findE
// ON-NOT: 2atE
// ON: cir.return
// DBG-LABEL: cir.func dso_local @_Z20std_tern_contains_at
// DBG-NOT: __map_fused_iter
// DBG: 8containsE
// DBG: 2atE
// DBG: cir.return
// OFF-LABEL: cir.func dso_local @_Z20std_tern_contains_at
// OFF: 8containsE
// OFF: 2atE
int std_tern_contains_at(const std::unordered_map<int, int> &m, int k) {
  return m.contains(k) ? m.at(k) : -1;
}

// 2. Positive: `!m.contains(k) ? -1 : m.at(k)` fuses!
// DBG-LABEL: cir.func dso_local @_Z24std_tern_not_contains_at
// DBG-NOT: __map_fused_iter
// DBG: 8containsE
// DBG: 2atE
// DBG: cir.return
// ON-LABEL: cir.func dso_local @_Z24std_tern_not_contains_at
// ON-NOT: 8containsE
// ON: cir.call @_ZNKSt13unordered_mapIiiSt4hashIiESt8equal_toIiESaISt4pairIKiiEEE4findE
// ON-NOT: 2atE
// ON: cir.return
int std_tern_not_contains_at(const std::unordered_map<int, int> &m, int k) {
  return !m.contains(k) ? -1 : m.at(k);
}

// 3. Positive: `m.contains(k) ? m[k] : -1` fuses!
// DBG-LABEL: cir.func dso_local @_Z21std_tern_contains_sub
// DBG-NOT: __map_fused_iter
// DBG: 8containsE
// DBG: ixE
// DBG: cir.return
// ON-LABEL: cir.func dso_local @_Z21std_tern_contains_sub
// ON-NOT: 8containsE
// ON: cir.call @_ZNKSt13unordered_mapIiiSt4hashIiESt8equal_toIiESaISt4pairIKiiEEE4findE
// ON-NOT: ixE
// ON: cir.return
int std_tern_contains_sub(std::unordered_map<int, int> &m, int k) {
  return m.contains(k) ? m[k] : -1;
}

// 4. Positive: F14 `m.contains(k) ? m.at(k) : -1` fuses!
// ON-LABEL: cir.func dso_local @_Z20f14_tern_contains_at
// ON-NOT: 8containsIiEEbRKT_
// ON: F14Table
// ON-NOT: 2atIiEERKiRKT_
// ON: cir.return
int f14_tern_contains_at(const folly::F14FastMap<int, int> &m, int k) {
  return m.contains(k) ? m.at(k) : -1;
}

// 5. Positive: F14 `if (m.find(k) != m.end()) return m.at(k);` (with derived
//    `F14VectorMapImpl::end()` and `IteratorFacade` `operator==`) fuses!
// ON-LABEL: cir.func dso_local @_Z14f14_if_find_at
// ON: cir.call {{.*}}4findIiEE
// ON-NOT: 2atIiEE
// ON: cir.return
int f14_if_find_at(const folly::F14FastMap<int, int> &m, int k) {
  if (m.find(k) != m.end())
    return m.at(k);
  return -1;
}

// 6. Positive: F14 `if (m.find(k) != m.end()) return m[k];` fuses!
// ON-LABEL: cir.func dso_local @_Z15f14_if_find_sub
// ON: cir.call {{.*}}4findIiEE
// ON-NOT: ixIiEE
// ON: cir.return
int f14_if_find_sub(folly::F14FastMap<int, int> &m, int k) {
  if (m.find(k) != m.end())
    return m[k];
  return -1;
}

// 7. Negative: wrong ternary arm -> MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z22std_tern_wrong_arm_neg
// ON: 8containsE
// ON: 2atE
int std_tern_wrong_arm_neg(const std::unordered_map<int, int> &m, int k) {
  return m.contains(k) ? -1 : m.at(k);
}

// 8. Negative: different key -> MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z21std_tern_diff_key_neg
// ON: 8containsE
// ON: 2atE
int std_tern_diff_key_neg(const std::unordered_map<int, int> &m, int k1, int k2) {
  return m.contains(k1) ? m.at(k2) : -1;
}

// 9. Negative: custom stateful F14 hasher -> MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z22f14_custom_hash_neg_at
// ON: 2atIiEE
int f14_custom_hash_neg_at(
    const folly::F14FastMap<int, int, folly::CustomStatefulHash> &m, int k) {
  if (m.find(k) != m.end())
    return m.at(k);
  return -1;
}

// 10. Negative: `optnone` -> MUST NOT fuse!
// ON-LABEL: cir.func no_inline optnone dso_local @_Z20std_tern_optnone_neg
// ON: 8containsE
// ON: 2atE
__attribute__((optnone)) int
std_tern_optnone_neg(const std::unordered_map<int, int> &m, int k) {
  return m.contains(k) ? m.at(k) : -1;
}

// 11. Negative (Wave 39 V3): side-effecting non-template `operator!=` in a
//     user sub-namespace (beating `IteratorFacade`'s template via ADL on the
//     key type) MUST NOT be treated as side-effect-free or fused!
namespace user_adl {
struct Tag {};
void cmp_side_effect();
using F14TagIter = folly::F14FastMap<int, Tag>::ConstIter;
bool operator!=(const F14TagIter &a, const F14TagIter &b) {
  cmp_side_effect();
  return a.ptr != b.ptr;
}
} // namespace user_adl

// ON-LABEL: cir.func dso_local @_Z23f14_user_adl_cmp_neg_at
// ON: _ZN8user_adlneE
// ON: 2atIiEE
int f14_user_adl_cmp_neg_at(const folly::F14FastMap<int, user_adl::Tag> &m, int k) {
  if (m.find(k) != m.end()) {
    (void)m.at(k);
    return 1;
  }
  return -1;
}

// 12. Negative (Wave 39 V3): side-effecting `operator!=` inside a user
//     sub-namespace of `folly` (`folly::user_ext`) MUST ALSO be refused!
namespace folly::user_ext {
struct Tag2 {};
void cmp_side_effect2();
using F14Tag2Iter = folly::F14FastMap<int, Tag2>::ConstIter;
bool operator!=(const F14Tag2Iter &a, const F14Tag2Iter &b) {
  cmp_side_effect2();
  return a.ptr != b.ptr;
}
} // namespace folly::user_ext

// ON-LABEL: cir.func dso_local @_Z26f14_folly_subns_cmp_neg_at
// ON: _ZN5folly8user_extneE
// ON: 2atIiEE
int f14_folly_subns_cmp_neg_at(
    const folly::F14FastMap<int, folly::user_ext::Tag2> &m, int k) {
  if (m.find(k) != m.end()) {
    (void)m.at(k);
    return 1;
  }
  return -1;
}

// 13. Negative (Wave 39 V4, fail-first against V3!): side-effecting free
//     `operator!=` declared inside a REOPENED `namespace folly::f14::detail`
//     taking F14 iterators MUST NOT bypass `vetF14Fn` or be fused!
namespace folly::f14::detail {
struct ReopenedTag {};
void reopened_ns_side_effect();
using F14ReopenedIter = folly::F14FastMap<int, ReopenedTag>::ConstIter;
bool operator!=(const F14ReopenedIter &a, const F14ReopenedIter &b) {
  reopened_ns_side_effect();
  return a.ptr != b.ptr;
}
} // namespace folly::f14::detail

// ON-LABEL: cir.func dso_local @_Z30f14_reopened_f14_detail_neg_at
// ON: _ZN5folly3f146detailneE
// ON: 2atIiEE
int f14_reopened_f14_detail_neg_at(
    const folly::F14FastMap<int, folly::f14::detail::ReopenedTag> &m, int k) {
  if (m.find(k) != m.end()) {
    (void)m.at(k);
    return 1;
  }
  return -1;
}

// 14. Negative (Wave 39 V5, fail-first against V4!): user PARTIAL
//     specialization of `folly::detail::IteratorFacade` with a side-effecting
//     hidden friend `operator==` MUST be rejected (not instantiated from the
//     primary `ClassTemplateDecl`)!
namespace user_pspec {
struct PTag {};
void partial_spec_side_effect();
} // namespace user_pspec

namespace folly::detail {
template <typename Derived>
struct IteratorFacade<Derived, const std::pair<const int, user_pspec::PTag> *> {
  const std::pair<const int, user_pspec::PTag> *operator->() const {
    return static_cast<const Derived *>(this)->ptr;
  }
  friend bool operator==(const Derived &a, const Derived &b) {
    user_pspec::partial_spec_side_effect();
    return a.ptr == b.ptr;
  }
};
} // namespace folly::detail

// ON-LABEL: cir.func dso_local @_Z30f14_partial_spec_facade_neg_at
// ON: _ZN5folly6detail
// ON: 2atIiEE
int f14_partial_spec_facade_neg_at(
    const folly::F14FastMap<int, user_pspec::PTag> &m, int k) {
  if (m.find(k) != m.end()) {
    (void)m.at(k);
    return 1;
  }
  return -1;
}

// 15. Negative (Wave 39 V6, fail-first against V5!): explicit MEMBER
//     specialization `template<> bool F14MemberOpIter<P>::operator!=` on an
//     implicitly instantiated primary class template MUST be rejected!
namespace user_mspec {
struct MTag {};
struct CTag {};
struct FTag {};
void member_spec_side_effect();
void class_spec_side_effect();
void out_of_class_friend_side_effect();
} // namespace user_mspec

namespace folly::f14::detail {
struct EmptyBase {};

template <typename PairPtr> struct F14MemberOpIter : EmptyBase {
  PairPtr ptr;
  PairPtr operator->() const { return ptr; }
  bool operator==(const F14MemberOpIter &o) const { return ptr == o.ptr; }
  bool operator!=(const F14MemberOpIter &o) const { return ptr != o.ptr; }
};
template <>
bool F14MemberOpIter<const std::pair<const int, user_mspec::MTag> *>::operator!=(
    const F14MemberOpIter &o) const {
  user_mspec::member_spec_side_effect();
  return ptr != o.ptr;
}

// 16. Negative (Wave 39 V6): explicit CLASS specialization of
//     `VectorContainerIterator` with side-effecting `operator!=` MUST be rejected!
template <>
struct VectorContainerIterator<const std::pair<const int, user_mspec::CTag> *>
    : EmptyBase {
  const std::pair<const int, user_mspec::CTag> *ptr;
  const std::pair<const int, user_mspec::CTag> *operator->() const { return ptr; }
  bool operator==(const VectorContainerIterator &o) const { return ptr == o.ptr; }
  bool operator!=(const VectorContainerIterator &o) const {
    user_mspec::class_spec_side_effect();
    return ptr != o.ptr;
  }
};

// 17. Negative (Wave 39 V6): out-of-class friend definition of `operator!=`
//     (declared as friend inside class, defined outside in reopened namespace)
//     MUST be rejected!
template <typename PairPtr> struct F14OutFriendIter : EmptyBase {
  PairPtr ptr;
  PairPtr operator->() const { return ptr; }
  friend bool operator==(const F14OutFriendIter &a, const F14OutFriendIter &b) {
    return a.ptr == b.ptr;
  }
  friend bool operator!=(const F14OutFriendIter &a, const F14OutFriendIter &b);
};
inline bool operator!=(
    const F14OutFriendIter<const std::pair<const int, user_mspec::FTag> *> &a,
    const F14OutFriendIter<const std::pair<const int, user_mspec::FTag> *> &b) {
  user_mspec::out_of_class_friend_side_effect();
  return a.ptr != b.ptr;
}

template <typename Key, typename Mapped, template <typename> class IterTpl>
struct CustomIterPolicy {
  using Hasher = folly::HeterogeneousAccessHash<Key, void>;
  using KeyEqual = folly::HeterogeneousAccessEqualTo<Key, void>;
  using Value = std::pair<const Key, Mapped>;
  using ItemIter = F14ItemIter<Value>;
  using Iter = IterTpl<Value *>;
  using ConstIter = IterTpl<const Value *>;
  Iter makeIter(ItemIter const &it) const { return Iter{{}, it.ptr}; }
  ConstIter makeConstIter(ItemIter const &it) const { return ConstIter{{}, it.ptr}; }
};
} // namespace folly::f14::detail

// ON-LABEL: cir.func dso_local @_Z28f14_explicit_member_spec_neg
// ON: F14MemberOpIter
// ON: 2atIiEE
int f14_explicit_member_spec_neg(
    const folly::f14::detail::F14BasicMap<
        folly::f14::detail::CustomIterPolicy<
            int, user_mspec::MTag, folly::f14::detail::F14MemberOpIter>> &m,
    int k) {
  if (m.find(k) != m.end()) {
    (void)m.at(k);
    return 1;
  }
  return -1;
}

// ON-LABEL: cir.func dso_local @_Z27f14_explicit_class_spec_neg
// ON: VectorContainerIterator
// ON: 2atIiEE
int f14_explicit_class_spec_neg(
    const folly::F14FastMap<int, user_mspec::CTag> &m, int k) {
  if (m.find(k) != m.end()) {
    (void)m.at(k);
    return 1;
  }
  return -1;
}

// ON-LABEL: cir.func dso_local @_Z27f14_out_of_class_friend_neg
// ON: F14OutFriendIter
// ON: 2atIiEE
int f14_out_of_class_friend_neg(
    const folly::f14::detail::F14BasicMap<
        folly::f14::detail::CustomIterPolicy<
            int, user_mspec::FTag, folly::f14::detail::F14OutFriendIter>> &m,
    int k) {
  if (m.find(k) != m.end()) {
    (void)m.at(k);
    return 1;
  }
  return -1;
}

// 18. Negative (Wave 39 V7, fail-first against V6!): explicit specialization of
//     `folly::f14::detail::F14VectorMapImpl` with a declaration-only `end()`
//     MUST be rejected (even when `end()` has no body for `vetF14Fn` to scan)!
namespace user_vspec {
struct VTag {};
} // namespace user_vspec

namespace folly::f14::detail {
template <>
struct F14VectorMapImpl<
    int, user_vspec::VTag, folly::HeterogeneousAccessHash<int, void>,
    folly::HeterogeneousAccessEqualTo<int, void>,
    std::allocator<std::pair<const int, user_vspec::VTag>>>
    : F14BasicMap<VectorContainerPolicy<
          int, user_vspec::VTag, folly::HeterogeneousAccessHash<int, void>,
          folly::HeterogeneousAccessEqualTo<int, void>,
          std::allocator<std::pair<const int, user_vspec::VTag>>>> {
  using Base = F14BasicMap<VectorContainerPolicy<
      int, user_vspec::VTag, folly::HeterogeneousAccessHash<int, void>,
      folly::HeterogeneousAccessEqualTo<int, void>,
      std::allocator<std::pair<const int, user_vspec::VTag>>>>;
  using ConstIter = typename Base::ConstIter;
  // Declaration-only user specialization of `end()` (side effect in another TU).
  ConstIter end() const;
};
} // namespace folly::f14::detail

// ON-LABEL: cir.func dso_local @_Z32f14_vector_map_impl_explicit_neg
// ON: F14VectorMapImpl
// ON: 2atIiEE
int f14_vector_map_impl_explicit_neg(
    const folly::f14::detail::F14VectorMapImpl<
        int, user_vspec::VTag, folly::HeterogeneousAccessHash<int, void>,
        folly::HeterogeneousAccessEqualTo<int, void>,
        std::allocator<std::pair<const int, user_vspec::VTag>>> &m,
    int k) {
  if (m.find(k) != m.end()) {
    (void)m.at(k);
    return 1;
  }
  return -1;
}

// 19. Negative (Wave 39 V8, fail-first against V7!): explicit MEMBER
//     specialization of `F14BasicMap::contains<int>` MUST be rejected at root
//     by `FollyModel::classify` -> `isVettedLibraryMember`!
namespace user_f14_mspec {
struct CTag {};
struct ATag {};
void contains_spec_side_effect();
void at_spec_side_effect();
} // namespace user_f14_mspec

namespace folly::f14::detail {
template <>
template <>
bool F14BasicMap<VectorContainerPolicy<
    int, user_f14_mspec::CTag, folly::HeterogeneousAccessHash<int, void>,
    folly::HeterogeneousAccessEqualTo<int, void>,
    std::allocator<std::pair<const int, user_f14_mspec::CTag>>>>::
    contains<int>(const int &k) const {
  user_f14_mspec::contains_spec_side_effect();
  return !table_.find(k).atEnd();
}

// 20. Negative (Wave 39 V8, fail-first against V7!): explicit MEMBER
//     specialization of `F14BasicMap::at<int>` MUST be rejected by Pass 1c
//     `isVettedLibraryMember`!
template <>
template <>
const user_f14_mspec::ATag &F14BasicMap<VectorContainerPolicy<
    int, user_f14_mspec::ATag, folly::HeterogeneousAccessHash<int, void>,
    folly::HeterogeneousAccessEqualTo<int, void>,
    std::allocator<std::pair<const int, user_f14_mspec::ATag>>>>::
    at<int>(const int &k) const {
  user_f14_mspec::at_spec_side_effect();
  auto it = find(k);
  if (it == end())
    __builtin_trap();
  return it->second;
}
} // namespace folly::f14::detail

// ON-LABEL: cir.func dso_local @_Z32f14_explicit_contains_member_neg
// ON: 8containsIiEE
// ON: 2atIiEE
int f14_explicit_contains_member_neg(
    const folly::F14FastMap<int, user_f14_mspec::CTag> &m, int k) {
  if (m.contains(k)) {
    (void)m.at(k);
    return 1;
  }
  return -1;
}

// ON-LABEL: cir.func dso_local @_Z26f14_explicit_at_member_neg
// ON: 8containsIiEE
// ON: 2atIiEE
int f14_explicit_at_member_neg(
    const folly::F14FastMap<int, user_f14_mspec::ATag> &m, int k) {
  if (m.contains(k)) {
    (void)m.at(k);
    return 1;
  }
  return -1;
}

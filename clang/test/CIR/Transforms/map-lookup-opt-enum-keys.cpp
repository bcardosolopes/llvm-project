// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF

using size_t = __SIZE_TYPE__;

namespace std {
template <typename T> struct char_traits {};
template <typename T> struct allocator { using value_type = T; };
namespace __cxx11 {
template <typename C, typename Tr = char_traits<C>, typename Al = allocator<C>>
class basic_string {
  const C *p_;
  size_t n_;
public:
  const C *data() const { return p_; }
  size_t size() const { return n_; }
  friend bool operator==(const basic_string &a, const basic_string &b) {
    return a.n_ == b.n_ && a.p_ == b.p_;
  }
};
} // namespace __cxx11
using string = __cxx11::basic_string<char>;

template <typename K, typename V> struct pair { K first; V second; };
template <typename T> struct hash { size_t operator()(const T &) const noexcept; };
template <typename T> struct equal_to { bool operator()(const T &a, const T &b) const { return a == b; } };

namespace __detail {
template <typename Val, bool Cache> struct _Node_iterator_base {
  Val *ptr;
  friend bool operator==(const _Node_iterator_base &a,
                         const _Node_iterator_base &b) noexcept {
    return a.ptr == b.ptr;
  }
};
template <typename Val, bool Const, bool Cache>
struct _Node_const_iterator : _Node_iterator_base<Val, Cache> {
  const Val *operator->() const noexcept { return this->ptr; }
};
} // namespace __detail

template <typename K, typename V, typename H = hash<K>,
          typename Eq = equal_to<K>,
          typename Alloc = allocator<pair<const K, V>>>
class unordered_map {
  using P = pair<const K, V>;
  using CIter = __detail::_Node_const_iterator<P, true, true>;
  struct HT {
    P *slot_;
    CIter find(const K &k) const;
    CIter end() const noexcept { return CIter{{nullptr}}; }
  } _M_h;
public:
  bool contains(const K &k) const { return !(_M_h.find(k) == _M_h.end()); }
  const V &at(const K &k) const {
    auto it = _M_h.find(k);
    if (it == _M_h.end())
      __builtin_trap();
    return it->second;
  }
  V &operator[](const K &k) { return const_cast<V &>(_M_h.find(k)->second); }
};

template <typename T> struct less {
  bool operator()(const T &a, const T &b) const noexcept { return a < b; }
};
template <typename K, typename V, typename Cmp = less<K>,
          typename Alloc = allocator<pair<const K, V>>>
class map {
  using P = pair<const K, V>;
  using CIter = __detail::_Node_const_iterator<P, true, true>;
  Cmp cmp_;
  struct Tree {
    P *slot_;
    CIter find(const K &k) const;
    CIter end() const noexcept { return CIter{{nullptr}}; }
  } _M_t;
public:
  bool contains(const K &k) const { return !(_M_t.find(k) == _M_t.end()); }
  const V &at(const K &k) const {
    auto it = _M_t.find(k);
    if (it == _M_t.end())
      __builtin_trap();
    return it->second;
  }
};
} // namespace std


namespace folly {
template <typename T> struct hasher {};
template <typename T, typename Enable = void> struct HeterogeneousAccessHash {};
template <typename T, typename Enable = void> struct HeterogeneousAccessEqualTo : std::equal_to<T> {};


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
  typename Policy::KeyEqual *eq_;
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



enum class CleanEnum : int { A = 1, B = 2 };
static folly::HeterogeneousAccessEqualTo<CleanEnum> _inst_eq_clean;
enum UnscopedEnum { U0 = 0, U1 = 1 };
static folly::HeterogeneousAccessEqualTo<UnscopedEnum> _inst_eq_unscoped;

namespace bad_eq_ns {
enum class BadEqEnum : int { X = 1, Y = 2 };
bool operator==(BadEqEnum a, BadEqEnum b);
} // namespace bad_eq_ns

namespace bad_lt_ns {
enum class BadLtEnum : int { X = 1, Y = 2 };
bool operator<(BadLtEnum a, BadLtEnum b);
} // namespace bad_lt_ns

namespace bad_tmpl_ns {
enum class BadTmplEnum : int { X = 1, Y = 2 };
template <typename T> bool operator==(T a, T b);
} // namespace bad_tmpl_ns

struct HiddenFriendOwner {
  enum class NestedBad : int { X = 1, Y = 2 };
  friend bool operator==(NestedBad a, NestedBad b);
};

enum class BadHashEnum : int { P = 1, Q = 2 };
namespace std {
template <> struct hash<BadHashEnum> {
  size_t operator()(BadHashEnum) const;
};
} // namespace std

enum class BadFollyHashEnum : int { P = 1, Q = 2 };
namespace folly {
template <> struct hasher<BadFollyHashEnum> {
  size_t operator()(BadFollyHashEnum) const;
};
} // namespace folly

enum class BadEqToEnum : int { P = 1, Q = 2 };
namespace std {
template <> struct equal_to<BadEqToEnum> {
  bool operator()(BadEqToEnum, BadEqToEnum) const;
};
} // namespace std

// 1. Positive: scoped `enum class` on `folly::F14FastMap`
// ON-LABEL: cir.func dso_local @_Z12pos_f14_enum
// ON: __f14_fused_item
// ON-NOT: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}2atI
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z12pos_f14_enum
// OFF-NOT: __f14_fused_item
long pos_f14_enum(const folly::F14FastMap<CleanEnum, long> &m, CleanEnum k) {
  return m.contains(k) ? m.at(k) : -1;
}

// 2. Positive: scoped `enum class` on `std::unordered_map`
// ON-LABEL: cir.func dso_local @_Z13pos_umap_enum
// ON: __map_fused_iter
// ON-NOT: cir.call @{{.*}}8containsER
// ON-NOT: cir.call @{{.*}}2atER
// ON: cir.return
long pos_umap_enum(const std::unordered_map<CleanEnum, long> &m, CleanEnum k) {
  if (m.contains(k))
    return m.at(k);
  return 0;
}

// 3. Positive: unscoped `enum` on `std::map`
// ON-LABEL: cir.func dso_local @_Z13pos_omap_enum
// ON: __map_fused_iter
// ON-NOT: cir.call @{{.*}}8containsER
// ON-NOT: cir.call @{{.*}}2atER
// ON: cir.return
long pos_omap_enum(const std::map<UnscopedEnum, long> &m, UnscopedEnum k) {
  if (m.contains(k))
    return m.at(k);
  return 0;
}

// 4. Negative: custom `operator==(BadEqEnum, BadEqEnum)` in enum namespace -> REFUSED!
// ON-LABEL: cir.func dso_local @_Z14neg_bad_eq_f14
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}2atI
// ON: cir.return
long neg_bad_eq_f14(const folly::F14FastMap<bad_eq_ns::BadEqEnum, long> &m,
                    bad_eq_ns::BadEqEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 5. Negative: custom `operator==(BadEqEnum, BadEqEnum)` on `std::unordered_map` -> REFUSED!
// ON-LABEL: cir.func dso_local @_Z15neg_bad_eq_umap
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}8containsER
// ON: cir.call @{{.*}}2atER
// ON: cir.return
long neg_bad_eq_umap(const std::unordered_map<bad_eq_ns::BadEqEnum, long> &m,
                     bad_eq_ns::BadEqEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 6. Negative: custom `operator<(BadLtEnum, BadLtEnum)` on `std::map` -> REFUSED!
// ON-LABEL: cir.func dso_local @_Z15neg_bad_lt_omap
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}8containsER
// ON: cir.call @{{.*}}2atER
// ON: cir.return
long neg_bad_lt_omap(const std::map<bad_lt_ns::BadLtEnum, long> &m,
                     bad_lt_ns::BadLtEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 7. Negative: template `operator==` in enum namespace -> REFUSED!
// ON-LABEL: cir.func dso_local @_Z16neg_bad_tmpl_map
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}8containsER
// ON: cir.call @{{.*}}2atER
// ON: cir.return
long neg_bad_tmpl_map(const std::unordered_map<bad_tmpl_ns::BadTmplEnum, long> &m,
                      bad_tmpl_ns::BadTmplEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 8. Negative: hidden friend `operator==` in enclosing class -> REFUSED!
// ON-LABEL: cir.func dso_local @_Z17neg_hidden_friend
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}8containsER
// ON: cir.call @{{.*}}2atER
// ON: cir.return
long neg_hidden_friend(
    const std::unordered_map<HiddenFriendOwner::NestedBad, long> &m,
    HiddenFriendOwner::NestedBad k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 9. Negative: explicit specialization `std::hash<BadHashEnum>` -> REFUSED!
// ON-LABEL: cir.func dso_local @_Z17neg_bad_std_hash_
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}8containsER
// ON: cir.call @{{.*}}2atER
// ON: cir.return
long neg_bad_std_hash_(const std::unordered_map<BadHashEnum, long> &m,
                       BadHashEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 10. Negative: explicit specialization `folly::hasher<BadFollyHashEnum>` -> REFUSED!
// ON-LABEL: cir.func dso_local @_Z19neg_bad_folly_hash_
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}2atI
// ON: cir.return
long neg_bad_folly_hash_(const folly::F14FastMap<BadFollyHashEnum, long> &m,
                         BadFollyHashEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 11. Negative: explicit specialization `std::equal_to<BadEqToEnum>` -> REFUSED!
// ON-LABEL: cir.func dso_local @_Z17neg_bad_equal_to_
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}8containsER
// ON: cir.call @{{.*}}2atER
// ON: cir.return
long neg_bad_equal_to_(const std::unordered_map<BadEqToEnum, long> &m,
                       BadEqToEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

namespace std {
struct strong_ordering {
  int val;
  static const strong_ordering less;
  static const strong_ordering equal;
  static const strong_ordering greater;
  friend bool operator<(strong_ordering o, int) { return o.val < 0; }
};
inline constexpr strong_ordering strong_ordering::less{-1};
inline constexpr strong_ordering strong_ordering::equal{0};
inline constexpr strong_ordering strong_ordering::greater{1};
} // namespace std

namespace bad_sp_ns {
enum class SpEnum : int { A = 1, B = 2 };
std::strong_ordering operator<=>(SpEnum a, SpEnum b);
} // namespace bad_sp_ns

// 12. Negative: C++20 `operator<=>` on `std::map` -> MUST REFUSE!
// ON-LABEL: cir.func dso_local @_Z17neg_spaceship_map
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}8containsER
// ON: cir.call @{{.*}}2atER
// ON: cir.return
long neg_spaceship_map(const std::map<bad_sp_ns::SpEnum, long> &m,
                       bad_sp_ns::SpEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 13. Negative: C++20 `operator<=>` on `folly::F14FastMap` -> MUST REFUSE!
// ON-LABEL: cir.func dso_local @_Z17neg_spaceship_f14
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}2atI
// ON: cir.return
long neg_spaceship_f14(const folly::F14FastMap<bad_sp_ns::SpEnum, long> &m,
                       bad_sp_ns::SpEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 14. Negative: explicit `std::hash<BadHashEnum>` on `folly::F14FastMap` -> MUST REFUSE!
// ON-LABEL: cir.func dso_local @_Z20neg_bad_std_hash_f14
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}2atI
// ON: cir.return
long neg_bad_std_hash_f14(const folly::F14FastMap<BadHashEnum, long> &m,
                          BadHashEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

namespace bad_unscoped_ns {
enum UnBadEq { A = 1, B = 2 };
bool operator==(UnBadEq a, UnBadEq b);
} // namespace bad_unscoped_ns

enum UnBadStdHash { UH0 = 0, UH1 = 1 };
namespace std {
template <> struct hash<UnBadStdHash> {
  size_t operator()(UnBadStdHash) const;
};
} // namespace std

// 15. Negative: unscoped enum with custom `operator==` on `F14FastMap` -> MUST REFUSE!
// ON-LABEL: cir.func dso_local @_Z19neg_unscoped_eq_f14
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}2atI
// ON: cir.return
long neg_unscoped_eq_f14(const folly::F14FastMap<bad_unscoped_ns::UnBadEq, long> &m,
                         bad_unscoped_ns::UnBadEq k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 16. Negative: unscoped enum with explicit `std::hash` on `F14FastMap` -> MUST REFUSE!
// ON-LABEL: cir.func dso_local @_Z25neg_unscoped_std_hash_f14
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}2atI
// ON: cir.return
long neg_unscoped_std_hash_f14(const folly::F14FastMap<UnBadStdHash, long> &m,
                               UnBadStdHash k) {
  return m.contains(k) ? m.at(k) : 0;
}

namespace using_decl_n {
enum class UsingDeclEnum : int { A = 1, B = 2 };
} // namespace using_decl_n
namespace using_decl_impl {
bool operator==(using_decl_n::UsingDeclEnum a, using_decl_n::UsingDeclEnum b);
} // namespace using_decl_impl
namespace using_decl_n {
using using_decl_impl::operator==;
} // namespace using_decl_n

namespace using_dir_n {
enum class UsingDirEnum : int { A = 1, B = 2 };
} // namespace using_dir_n
namespace using_dir_impl {
bool operator<(using_dir_n::UsingDirEnum a, using_dir_n::UsingDirEnum b);
} // namespace using_dir_impl
namespace using_dir_n {
using namespace using_dir_impl;
} // namespace using_dir_n

// 17. Negative (8211398f): `using Impl::operator==;` (`UsingShadowDecl`) in enum namespace -> MUST REFUSE!
// ON-LABEL: cir.func dso_local @_Z21neg_using_decl_eq_f14
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}2atI
// ON: cir.return
long neg_using_decl_eq_f14(
    const folly::F14FastMap<using_decl_n::UsingDeclEnum, long> &m,
    using_decl_n::UsingDeclEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

// 18. Negative (ff4279f0): `using namespace Impl;` (`UsingDirectiveDecl`) in enum namespace -> MUST REFUSE!
// ON-LABEL: cir.func dso_local @_Z20neg_using_dir_eq_map
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}8containsER
// ON: cir.call @{{.*}}2atER
// ON: cir.return
long neg_using_dir_eq_map(const std::map<using_dir_n::UsingDirEnum, long> &m,
                          using_dir_n::UsingDirEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

namespace undef_using_n {
enum class UndefUsingEnum : int { A = 1, B = 2 };
} // namespace undef_using_n
namespace undef_using_impl {
bool operator==(undef_using_n::UndefUsingEnum a, undef_using_n::UndefUsingEnum b);
} // namespace undef_using_impl
namespace undef_using_n {
using undef_using_impl::operator==;
} // namespace undef_using_n
namespace folly {
template <> struct HeterogeneousAccessEqualTo<undef_using_n::UndefUsingEnum>;
} // namespace folly

// 19. Negative (8211398f): forward-declared `HeterogeneousAccessEqualTo` (no
//     definition / no Step 3) + `using Impl::operator==;` -> MUST fail closed!
// ON-LABEL: cir.func dso_local @_Z27neg_undef_eq_using_decl_f14
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}2atI
// ON: cir.return
long neg_undef_eq_using_decl_f14(
    const folly::F14FastMap<undef_using_n::UndefUsingEnum, long> &m,
    undef_using_n::UndefUsingEnum k) {
  return m.contains(k) ? m.at(k) : 0;
}

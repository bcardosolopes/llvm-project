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
template <typename T> struct equal_to { bool operator()(const T &a, const T &b) const noexcept; };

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
  CIter find(const K &k) const { return _M_h.find(k); }
  CIter end() const noexcept { return _M_h.end(); }
  const V &at(const K &k) const {
    auto it = _M_h.find(k);
    if (it == _M_h.end())
      __builtin_trap();
    return it->second;
  }
  V &operator[](const K &k) { return const_cast<V &>(_M_h.find(k)->second); }
};
} // namespace std


namespace folly {
template <typename T, typename Enable = void> struct HeterogeneousAccessHash {};
template <typename T, typename Enable = void> struct HeterogeneousAccessEqualTo {};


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


using F14StrMap = folly::F14FastMap<std::string, long, std::hash<std::string>, std::equal_to<std::string>>;

// 1. Positive: `F14FastMap::contains(k)` -> `find(k)` fuses into `table_.find(k)` + `makeConstIter`!
// ON-LABEL: cir.func dso_local @_Z19pos_f14_contains_fn
// ON: __f14_fused_item
// ON-NOT: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}11F14BasicMap{{.*}}4findI
// ON: cir.call @{{.*}}13makeConstIter
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z19pos_f14_contains_fn
// OFF-NOT: __f14_fused_item
long pos_f14_contains_fn(const F14StrMap &m, const std::string &k) {
  if (m.contains(k)) {
    auto it = m.find(k);
    return it->second;
  }
  return 0;
}

// 2. Positive: `std::unordered_map::contains(k)` -> `find(k)` fuses into single `_M_h.find(k)`!
// ON-LABEL: cir.func dso_local @_Z20pos_umap_contains_fn
// ON: __map_fused_iter
// ON-NOT: cir.call @{{.*}}8containsER
// ON-NOT: cir.call @{{.*}}13unordered_map{{.*}}EE4findER
// ON: cir.return
long pos_umap_contains_fn(const std::unordered_map<std::string, long> &m,
                          const std::string &k) {
  if (m.contains(k)) {
    auto it = m.find(k);
    return it->second;
  }
  return 0;
}

// 4. Negative: `find(k)` after opaque mutation -> MUST NOT CSE!
void mutate_umap(std::unordered_map<std::string, long> &);
// ON-LABEL: cir.func dso_local @_Z19neg_find_across_mut
// ON: cir.call @{{.*}}13unordered_map{{.*}}EE4findER
// ON: cir.call @{{.*}}13unordered_map{{.*}}EE4findER
// ON: cir.return
long neg_find_across_mut(std::unordered_map<std::string, long> &m,
                         const std::string &k) {
  auto it1 = m.find(k);
  mutate_umap(m);
  auto it2 = m.find(k);
  return (it1 != m.end() ? it1->second : 0) + (it2 != m.end() ? it2->second : 0);
}

// 3. Negative: the map may change between `contains(k)` and `find(k)`.
void touch_f14(F14StrMap &);
// ON-LABEL: cir.func dso_local @_Z18neg_f14_map_change
// ON-NOT: __f14_fused_item
// ON: cir.return
long neg_f14_map_change(F14StrMap &m, const std::string &k) {
  if (m.contains(k)) {
    touch_f14(m);
    auto it = m.find(k);
    return it->second;
  }
  return 0;
}

// 5. Negative: the guard and the lookup use different keys.
// ON-LABEL: cir.func dso_local @_Z17neg_f14_other_key
// ON-NOT: __f14_fused_item
// ON: cir.return
long neg_f14_other_key(const F14StrMap &m, const std::string &k1,
                       const std::string &k2) {
  if (m.contains(k1)) {
    auto it = m.find(k2);
    return it->second;
  }
  return 0;
}

// 6. Negative: the key changes between `contains(k)` and `find(k)`.
// ON-LABEL: cir.func dso_local @_Z20neg_umap_key_changed
// ON-NOT: __map_fused_iter
// ON: cir.return
long neg_umap_key_changed(const std::unordered_map<std::string, long> &m,
                          std::string k, const std::string &o) {
  if (m.contains(k)) {
    k = o;
    auto it = m.find(k);
    return it->second;
  }
  return 0;
}

// 7. A repeated `find(k)` is left alone: LLVM already merges the inlined
// lookups.
// ON-LABEL: cir.func dso_local @_Z19neg_f14_double_find
// ON: cir.call @{{.*}}F14BasicMap{{.*}}4find
// ON: cir.call @{{.*}}F14BasicMap{{.*}}4find
// ON: cir.return
long neg_f14_double_find(const F14StrMap &m, const std::string &k) {
  auto a = m.find(k);
  auto b = m.find(k);
  return a->second + b->second;
}

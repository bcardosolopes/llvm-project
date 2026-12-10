// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=ON

// A `find` is fused with an earlier `contains` only when the iterator it
// returns comes from its own lookup. The model library is the one in
// map-lookup-opt-find-fusion.cpp, with one change in each `find`.

using size_t = __SIZE_TYPE__;

namespace std {
template <typename T> struct char_traits {};
template <typename T> struct allocator { using value_type = T; };
inline namespace __cxx11 {
template <typename C, typename Tr = char_traits<C>, typename Al = allocator<C>>
class basic_string {
  const C *p_;
  size_t n_;
public:
  basic_string() : p_(""), n_(0) {}
  basic_string(const C *p) : p_(p) { n_ = 0; while (p[n_]) ++n_; }
  const C *data() const { return p_; }
  size_t size() const { return n_; }
  friend bool operator==(const basic_string &a, const basic_string &b) {
    return a.n_ == b.n_ && __builtin_memcmp(a.p_, b.p_, a.n_) == 0;
  }
};
} // namespace __cxx11
using string = __cxx11::basic_string<char>;
template <typename K, typename V> struct pair { K first; V second; };
template <typename T> struct hash { size_t operator()(const T &) const noexcept; };
template <typename T> struct equal_to {
  bool operator()(const T &a, const T &b) const noexcept { return a == b; }
};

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
public:
  using P = pair<const K, V>;
  using CIter = __detail::_Node_const_iterator<P, true, true>;
  struct HT {
    P *slots_; int n_;
    CIter find(const K &k) const {
      for (int i = 0; i < n_; ++i)
        if (slots_[i].first == k) return CIter{{&slots_[i]}};
      return CIter{{nullptr}};
    }
    CIter end() const noexcept { return CIter{{nullptr}}; }
  } _M_h, _M_h2;
  bool contains(const K &k) const { return !(_M_h.find(k) == _M_h.end()); }
  // `find` calls the inner `find` but returns `end()`. With 2-byte values it
  // returns the lookup of another table.
  CIter find(const K &k) const {
    if constexpr (sizeof(V) == 2) {
      return _M_h2.find(k);
    } else {
      _M_h.find(k);
      return CIter{{nullptr}};
    }
  }
  CIter end() const noexcept { return _M_h.end(); }
};
} // namespace std

namespace folly {
template <typename T, typename E = void> struct HeterogeneousAccessHash {};
template <typename T, typename E = void> struct HeterogeneousAccessEqualTo {};
namespace detail {
template <typename Derived, typename ValuePtr> struct IteratorFacade {
  ValuePtr operator->() const { return static_cast<const Derived *>(this)->ptr; }
  friend bool operator==(const Derived &a, const Derived &b) { return a.ptr == b.ptr; }
  friend bool operator!=(const Derived &a, const Derived &b) { return !(a == b); }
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
  ItemIter decoy_;
  Iter makeIter(ItemIter const &it) const { Iter r; r.ptr = it.ptr; return r; }
  ConstIter makeConstIter(ItemIter const &it) const {
    ConstIter r; r.ptr = it.ptr; return r;
  }
  Iter endIter() const { Iter r; r.ptr = nullptr; return r; }
  ConstIter endConstIter() const { ConstIter r; r.ptr = nullptr; return r; }
};
template <typename Policy> struct F14Table : Policy {
  using Value = typename Policy::Value;
  using ItemIter = typename Policy::ItemIter;
  Value *slots_; int n_;
  template <typename K> ItemIter find(K const &k) const {
    for (int i = 0; i < n_; ++i)
      if (slots_[i].first == k) return ItemIter{&slots_[i]};
    return ItemIter{nullptr};
  }
};
template <typename Policy> struct F14BasicMap {
  using Iter = typename Policy::Iter;
  using ConstIter = typename Policy::ConstIter;
  F14Table<Policy> table_;
  template <typename K> bool contains(K const &k) const {
    return !table_.find(k).atEnd();
  }
  // `find` looks the key up but builds its iterator from another item.
  template <typename K> ConstIter find(K const &k) const {
    table_.find(k);
    return table_.makeConstIter(table_.decoy_);
  }
  ConstIter end() const { return table_.endConstIter(); }
};
template <typename Key, typename Mapped, typename H, typename Eq, typename A>
struct F14VectorMapImpl
    : F14BasicMap<VectorContainerPolicy<Key, Mapped, H, Eq, A>> {};
} // namespace f14::detail
template <typename Key, typename Mapped,
          typename H = HeterogeneousAccessHash<Key>,
          typename Eq = HeterogeneousAccessEqualTo<Key>,
          typename A = std::allocator<std::pair<const Key, Mapped>>>
struct F14FastMap : f14::detail::F14VectorMapImpl<Key, Mapped, H, Eq, A> {};
} // namespace folly

using F14 = folly::F14FastMap<std::string, long, std::hash<std::string>,
                              std::equal_to<std::string>>;
using UM = std::unordered_map<std::string, long>;

// 1. Negative: the F14 `find` passes another item to `makeConstIter`.
// ON-LABEL: cir.func dso_local @_Z23neg_f14_find_other_item
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}11F14BasicMap{{.*}}4findI
// ON: cir.return
const void *neg_f14_find_other_item(const F14 &m, const std::string &k) {
  if (m.contains(k)) {
    auto it = m.find(k);
    if (it == m.end())
      return nullptr;
    return &it->second;
  }
  return m.table_.slots_;
}

// 2. Negative: the `std::unordered_map` `find` drops the inner result.
// ON-LABEL: cir.func dso_local @_Z22neg_umap_find_discards
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}13unordered_map{{.*}}EE4findER
// ON: cir.return
const void *neg_umap_find_discards(const UM &m, const std::string &k) {
  if (m.contains(k)) {
    auto it = m.find(k);
    if (it == m.end())
      return nullptr;
    return &it->second;
  }
  return m._M_h.slots_;
}

using UMShort = std::unordered_map<std::string, short>;

// 3. Negative: `find` returns the lookup of another table than the one
// `contains` searched.
// ON-LABEL: cir.func dso_local @_Z25neg_umap_find_other_table
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}13unordered_map{{.*}}EE4findER
// ON: cir.return
const void *neg_umap_find_other_table(const UMShort &m, const std::string &k) {
  if (m.contains(k)) {
    auto it = m.find(k);
    if (it == m.end())
      return nullptr;
    return &it->second;
  }
  return m._M_h.slots_;
}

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
  friend bool operator==(const basic_string &a, const char *b) { return a.p_ == b; }
  bool operator==(const volatile char *p) const { return p && p[0] != 0; }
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

template <typename Policy> struct F14BasicSet {
  F14Table<Policy> table_;
  template <typename K> bool contains(K const &k) const {
    return !table_.find(k).atEnd();
  }
};
} // namespace f14::detail

template <typename Key, typename Mapped,
          typename H = HeterogeneousAccessHash<Key>,
          typename Eq = HeterogeneousAccessEqualTo<Key>,
          typename Alloc = std::allocator<std::pair<const Key, Mapped>>>
struct F14FastMap : f14::detail::F14VectorMapImpl<Key, Mapped, H, Eq, Alloc> {};
template <typename Key, typename H = HeterogeneousAccessHash<Key>,
          typename Eq = HeterogeneousAccessEqualTo<Key>,
          typename Alloc = std::allocator<Key>>
struct F14FastSet : f14::detail::F14BasicSet<f14::detail::VectorContainerPolicy<Key, Key, H, Eq, Alloc>> {};
} // namespace folly



using StrMap = folly::F14FastMap<std::string, long, std::hash<std::string>, std::equal_to<std::string>>;
using StrSet = folly::F14FastSet<std::string, std::hash<std::string>, std::equal_to<std::string>>;

// 1. Positive: `const char *` heterogeneous lookup `contains(s) -> at(s)`
// ON-LABEL: cir.func dso_local @_Z16pos_cstr_f14_map
// ON: __f14_fused_item
// ON-NOT: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}2atI
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z16pos_cstr_f14_map
// OFF-NOT: __f14_fused_item
long pos_cstr_f14_map(const StrMap &m, const char *s) {
  if (m.contains(s))
    return m.at(s);
  return 0;
}

// 2. Positive: string literal `"hot_key"` heterogeneous lookup `contains -> at`
// ON-LABEL: cir.func dso_local @_Z15pos_lit_f14_map
// ON: __f14_fused_item
// ON-NOT: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}2atI
// ON: cir.return
long pos_lit_f14_map(const StrMap &m) {
  if (m.contains("hot_key"))
    return m.at("hot_key");
  return 0;
}

// 3. Positive: double `contains(k)` CSE across a quiet `cir.if`!
// ON-LABEL: cir.func dso_local @_Z19pos_double_contains
// ON: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}8containsI
// ON: cir.return
long pos_double_contains(const StrMap &m, const std::string &k, bool flag) {
  long r = 0;
  if (m.contains(k) && flag)
    r += 1;
  if (m.contains(k))
    r += 2;
  return r;
}

// 4. Positive: quiet `cir.if` between `!m.contains(k)` early-exit and `m.at(k)` fuses!
// ON-LABEL: cir.func dso_local @_Z14pos_if_between
// ON: __f14_fused_item
// ON-NOT: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}2atI
// ON: cir.return
long pos_if_between(const StrMap &m, const std::string &k, bool flag) {
  if (!m.contains(k))
    return 0;
  long bonus = 0;
  if (flag)
    bonus = 7;
  return m.at(k) + bonus;
}

// 5. Positive: `F14FastSet<std::string>` double `contains(k)` CSE!
// ON-LABEL: cir.func dso_local @_Z19pos_set_double_cont
// ON: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}8containsI
// ON: cir.return
long pos_set_double_cont(const StrSet &s, const std::string &k, bool flag) {
  long r = 0;
  if (s.contains(k) && flag)
    r += 3;
  if (s.contains(k))
    r += 5;
  return r;
}

// 6. Negative: non-quiet `cir.if` mutating map between two `contains(k)` -> MUST NOT CSE!
void mutate_map(StrMap &);
// ON-LABEL: cir.func dso_local @_Z19neg_nonquiet_if_cse
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}8containsI
// ON: cir.return
long neg_nonquiet_if_cse(StrMap &m, const std::string &k, bool flag) {
  long r = 0;
  if (m.contains(k) && flag)
    mutate_map(m);
  if (m.contains(k))
    r += 2;
  return r;
}

// 7. Negative: different string literals `"key_a"` vs `"key_b"` -> MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z12neg_diff_lit
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}2atI
// ON: cir.return
long neg_diff_lit(const StrMap &m) {
  if (m.contains("key_a"))
    return m.at("key_b");
  return 0;
}

// 8. Negative (5b4631c1): volatile `const volatile char *` lookup -> MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z24neg_volatile_cstr_lookup
// ON-NOT: __f14_fused_item
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}2atI
// ON: cir.return
long neg_volatile_cstr_lookup(const StrMap &m, const volatile char *p) {
  if (m.contains(p))
    return m.at(p);
  return 0;
}

// 9. Negative: non-alloca store `*out = 1` inside `cir.if` between
//    two `contains(k)` guards (could alias `k`'s backing buffer!) -> MUST NOT CSE!
// ON-LABEL: cir.func dso_local @_Z26neg_non_alloca_store_in_if
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}8containsI
// ON: cir.return
long neg_non_alloca_store_in_if(const StrMap &m, const std::string &k,
                                bool flag, char *out) {
  long r = 0;
  if (m.contains(k) && flag)
    *out = 1;
  if (m.contains(k))
    r += 7;
  return r;
}

// 10. Negative: `k` was bound to `keys[i]` before `++i`, so the second
// `contains` looks up a different key. Neither call may be reused.
// ON-LABEL: cir.func dso_local @_Z20neg_ref_slot_set_cse
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}8containsI
// ON: cir.return
int neg_ref_slot_set_cse(const StrSet &s, const std::string *keys, int i) {
  const std::string &k = keys[i];
  ++i;
  bool a = s.contains(k);
  bool b = s.contains(keys[i]);
  return a + 2 * b;
}

// 11. Negative: the same pattern on a map.
// ON-LABEL: cir.func dso_local @_Z20neg_ref_slot_map_cse
// ON: cir.call @{{.*}}8containsI
// ON: cir.call @{{.*}}8containsI
// ON: cir.return
int neg_ref_slot_map_cse(const StrMap &m, const std::string *keys, int i) {
  const std::string &k = keys[i];
  ++i;
  bool a = m.contains(k);
  bool b = m.contains(keys[i]);
  return a + 2 * b;
}

// 12. Positive: the second `contains(k)` is reused, then the first one fuses
// with `at(k)`. The reused call is erased before guard-to-access fusion
// runs; fusion must only see the first call.
// ON-LABEL: cir.func dso_local @_Z23pos_guard_reuse_then_at
// ON: __f14_fused_item
// ON-NOT: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}2atI
// ON: cir.return
long pos_guard_reuse_then_at(const StrMap &m, const std::string &k, long x) {
  long y = 0;
  if (m.contains(k))
    y = x;
  if (m.contains(k))
    return m.at(k) + y;
  return y;
}

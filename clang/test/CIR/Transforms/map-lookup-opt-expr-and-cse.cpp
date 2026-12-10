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
  basic_string() : p_(nullptr), n_(0) {}
  basic_string(const basic_string &o) : p_(o.p_), n_(o.n_) {}
  basic_string(basic_string &&o) : p_(o.p_), n_(o.n_) { o.p_ = nullptr; }
  ~basic_string() {}
public:
  const C *data() const { return p_; }
  size_t size() const { return n_; }
  friend bool operator==(const basic_string &a, const basic_string &b) {
    return a.n_ == b.n_ && a.p_ == b.p_;
  }
};
} // namespace __cxx11
using string = __cxx11::basic_string<char>;
template <typename C, typename Tr = char_traits<C>>
class basic_string_view {
  const C *p_;
  size_t n_;
public:
  basic_string_view(const C *p, size_t n) : p_(p), n_(n) {}
};
using string_view = basic_string_view<char>;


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
  V &operator[](K &&k) { return const_cast<V &>(_M_h.find(k)->second); }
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


struct Item {
  long weight;
  std::string key;
};
struct Stats {
  long count;
  long sum;
};
struct Cache {
  long ver;
  folly::F14FastMap<std::string, long, std::hash<std::string>, std::equal_to<std::string>> smap;
  folly::F14FastMap<long, long> imap;
  long pos_member_str(const std::string *keys, size_t i) const;
  long pos_member_find(const long *keys, size_t i) const;
};

// 1. Positive: non-zero-offset member map + indexed string key
// ON-LABEL: cir.func dso_local @_ZNK5Cache14pos_member_str
// ON: __f14_fused_item
// ON-NOT: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}2atI
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_ZNK5Cache14pos_member_str
// OFF-NOT: __f14_fused_item
long Cache::pos_member_str(const std::string *keys, size_t i) const {
  if (smap.contains(keys[i]))
    return smap.at(keys[i]);
  return 0;
}

// 2. Positive: non-zero-offset member map + indexed key `find != end`
// ON-LABEL: cir.func dso_local @_ZNK5Cache15pos_member_find
// ON: __map_find_iter
// ON-NOT: cir.call @{{.*}}2atI
// ON: cir.return
long Cache::pos_member_find(const long *keys, size_t i) const {
  if (imap.find(keys[i]) != imap.end())
    return imap.at(keys[i]);
  return 0;
}

// 3. Positive: struct-field indexed key `items[i].key`
// ON-LABEL: cir.func dso_local @_Z14pos_item_field
// ON: __f14_fused_item
// ON-NOT: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}2atI
// ON: cir.return
long pos_item_field(const folly::F14FastMap<std::string, long, std::hash<std::string>, std::equal_to<std::string>> &m,
                    const Item *items, size_t i) {
  if (m.contains(items[i].key))
    return m.at(items[i].key) + items[i].weight;
  return 0;
}

// 4. Positive: GCC libstdc++ `std::__cxx11::basic_string` + `_Node_iterator_base`
// ON-LABEL: cir.func dso_local @_Z18pos_umap_cxx11_str
// ON: __map_fused_iter
// ON-NOT: cir.call @{{.*}}8containsER
// ON-NOT: cir.call @{{.*}}2atER
// ON: cir.return
long pos_umap_cxx11_str(const std::unordered_map<std::string, long> &m,
                        const std::string *keys, size_t i) {
  if (m.contains(keys[i]))
    return m.at(keys[i]);
  return 0;
}

// 5. Positive: triple same-key `operator[]` CSE collapses all 3 calls into 1!
// ON-LABEL: cir.func dso_local @_Z25pos_umap_triple_subscript
// ON: cir.call @{{.*}}ixER
// ON-NOT: cir.call @{{.*}}ixER
// ON: cir.return
long pos_umap_triple_subscript(std::unordered_map<std::string, long> &m,
                               const std::string *keys, size_t i) {
  m[keys[i]] += 1;
  m[keys[i]] *= 2;
  return m[keys[i]];
}

// 6. Positive: `contains(k)` + double `at(k).count + at(k).sum` CSE + guard fusion!
// ON-LABEL: cir.func dso_local @_Z24pos_f14_double_at_struct
// ON: __f14_fused_item
// ON-NOT: cir.call @{{.*}}8containsI
// ON-NOT: cir.call @{{.*}}2atI
// ON: cir.return
long pos_f14_double_at_struct(const folly::F14FastMap<std::string, Stats, std::hash<std::string>, std::equal_to<std::string>> &m,
                              const std::string *keys, size_t i) {
  if (m.contains(keys[i]))
    return m.at(keys[i]).count + m.at(keys[i]).sum;
  return 0;
}

// 7. Negative: intervening `++i` mutates index slot in `keys[i]` -> MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z16neg_mutated_idx_
// ON: 8containsI
// ON: 2atI
long neg_mutated_idx_(const folly::F14FastMap<std::string, long, std::hash<std::string>, std::equal_to<std::string>> &m,
                      const std::string *keys, size_t i) {
  if (m.contains(keys[i])) {
    ++i;
    return m.at(keys[i]);
  }
  return 0;
}

// 8. Negative: intervening pointer reseat `keys = other` -> MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z15neg_reseat_ptr_
// ON: 8containsI
// ON: 2atI
long neg_reseat_ptr_(const folly::F14FastMap<std::string, long, std::hash<std::string>, std::equal_to<std::string>> &m,
                     const std::string *keys, const std::string *other,
                     size_t i) {
  if (m.contains(keys[i])) {
    keys = other;
    return m.at(keys[i]);
  }
  return 0;
}

// 9. Negative: self-aliasing key reference `const long &k` on `unordered_map<long, long>`
//    where writing `m[k] += 1` CAN modify `k` (`&k == &m[k]`) -> MUST NOT CSE!
// ON-LABEL: cir.func dso_local @_Z22neg_self_aliasing_key_
// ON: cir.call @{{.*}}ixER
// ON: cir.call @{{.*}}ixER
// ON: cir.return
long neg_self_aliasing_key_(std::unordered_map<long, long> &m, const long &k) {
  m[k] += 1;
  return m[k];
}

// 10. Negative: intervening lookup on a DIFFERENT key can rehash -> MUST NOT CSE!
// ON-LABEL: cir.func dso_local @_Z22neg_intervening_rehash
// ON: ixER
// ON: ixER
// ON: ixER
long neg_intervening_rehash(std::unordered_map<std::string, long> &m,
                            const std::string &k1, const std::string &k2) {
  m[k1] += 1;
  m[k2] = 9;
  return m[k1];
}

// 11. Negative: local reference `const long &k = m[0]` aliases map value -> MUST NOT CSE!
// ON-LABEL: cir.func dso_local @_Z23neg_local_ref_self_key_
// ON: cir.call @{{.*}}ixER
// ON: cir.call @{{.*}}ixER
// ON: cir.call @{{.*}}ixER
// ON: cir.return
long neg_local_ref_self_key_(std::unordered_map<long, long> &m) {
  long z = 0; const long &k = m[z];
  m[k] += 1;
  m[k] *= 2;
  return m[z];
}

// 12. Positive: local by-value copy `long k = m[0]` is stack-disjoint -> MAY CSE!
// ON-LABEL: cir.func dso_local @_Z21pos_local_val_copy_k_
// ON: cir.call @{{.*}}ixER
// ON: cir.call @{{.*}}ixER
// ON-NOT: cir.call @{{.*}}ixER
// ON: cir.return
long pos_local_val_copy_k_(std::unordered_map<long, long> &m) {
  long z = 0; long k = m[z];
  m[k] += 1;
  m[k] *= 2;
  return m[k];
}

// 13. Negative: escaped key pointer store `*p = 1` between two `m[k]` -> MUST NOT CSE!
// ON-LABEL: cir.func dso_local @_Z25neg_escaped_key_ptr_store
// ON: cir.call @{{.*}}ixER
// ON: cir.call @{{.*}}ixER
// ON: cir.return
long neg_escaped_key_ptr_store(std::unordered_map<long, long> &m) {
  long k = 0;
  long *p = &k;
  m[k] = 10;
  *p = 1;
  m[k] += 5;
  return m[k];
}

// 14. Negative (8211398f #1a): reference bound to `keys[i]` BEFORE `++i` -> MUST NOT CSE!
// ON-LABEL: cir.func dso_local @_Z22neg_ref_before_inc_cse
// ON: cir.call @{{.*}}ixER
// ON: cir.call @{{.*}}ixER
// ON: cir.return
long neg_ref_before_inc_cse(std::unordered_map<std::string, long> &m,
                            const std::string *keys, size_t i) {
  const std::string &k = keys[i];
  ++i;
  long *a = &m[k];
  long *b = &m[keys[i]];
  return *a + *b;
}

// 15. Negative (8211398f #1b): reference bound to `keys[i]` BEFORE `++i` -> MUST NOT fuse guard!
// ON-LABEL: cir.func dso_local @_Z24neg_ref_before_inc_guard
// ON-NOT: __map_fused_iter
// ON: cir.call @{{.*}}8containsER
// ON: cir.call @{{.*}}2atER
// ON: cir.return
long neg_ref_before_inc_guard(const std::unordered_map<std::string, long> &m,
                              const std::string *keys, size_t i) {
  const std::string &k = keys[i];
  ++i;
  if (m.contains(k))
    return m.at(keys[i]);
  return 0;
}

// 16. Negative (8211398f #1c): map reference bound to `maps[i]` BEFORE `++i` -> MUST NOT CSE!
// ON-LABEL: cir.func dso_local @_Z22neg_map_ref_before_inc
// ON: cir.call @{{.*}}ixER
// ON: cir.call @{{.*}}ixER
// ON: cir.return
long neg_map_ref_before_inc(std::unordered_map<std::string, long> *maps,
                            const std::string &k, size_t i) {
  auto &mm = maps[i];
  ++i;
  long *a = &mm[k];
  long *b = &maps[i][k];
  return *a + *b;
}

// 17. Negative (8211398f #2): non-owning `std::string_view` key written through `V *` -> MUST NOT CSE!
// ON-LABEL: cir.func dso_local @_Z20neg_sv_key_write_cse
// ON: cir.call @{{.*}}ixER
// ON: cir.call @{{.*}}ixER
// ON: cir.return
long neg_sv_key_write_cse(std::unordered_map<std::string_view, long> &m,
                          const std::string_view &sv) {
  m[sv] += 1;
  return m[sv];
}

struct BufVal {
  char c[8];
};

// 18. Negative (GR #1): by-value `std::string_view` local key pointing into mapped value -> MUST NOT CSE!
// ON-LABEL: cir.func dso_local @_Z26neg_byval_sv_key_write_cse
// ON: cir.call @{{.*}}ixER
// ON: cir.call @{{.*}}ixER
// ON: cir.return
char neg_byval_sv_key_write_cse(std::unordered_map<std::string_view, BufVal> &m,
                                const char *p) {
  std::string_view k(p, 2);
  m[k].c[0] = 'q';
  return m[k].c[0];
}

// 19. Negative (GR #2): rvalue-key `operator[](std::string &&)` moves from `k` -> MUST NOT CSE!
// ON-LABEL: cir.func dso_local @_Z23neg_rvalue_move_key_cse
// ON: cir.call @{{.*}}ixEO
// ON: cir.call @{{.*}}ixEO
// ON: cir.return
long neg_rvalue_move_key_cse(std::unordered_map<std::string, long> &m,
                             std::string &k) {
  m[static_cast<std::string &&>(k)] = 1;
  return m[static_cast<std::string &&>(k)];
}

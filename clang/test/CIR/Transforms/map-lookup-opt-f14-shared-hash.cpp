// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF

// Lookups of one string key in several `folly::F14` maps with the same key,
// hasher and lookup types share one `F14Table::computeHash` call.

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
  void assign(const C *p) { p_ = p; }
  friend bool operator==(const basic_string &a, const basic_string &b) {
    return a.n_ == b.n_ && a.p_ == b.p_;
  }
};
} // namespace __cxx11
using string = __cxx11::basic_string<char>;

template <typename K, typename V> struct pair { K first; V second; };
template <size_t I, typename A, typename B>
constexpr const A &get(const pair<A, B> &p) noexcept { return p.first; }
template <typename T> struct hash {
  size_t operator()(const T &t) const noexcept { return t.size(); }
};
template <typename T> struct equal_to {
  bool operator()(const T &a, const T &b) const noexcept { return a == b; }
};
} // namespace std

namespace folly {
namespace detail {
template <typename Derived, typename ValuePtr> struct IteratorFacade {
  ValuePtr operator->() const { return static_cast<const Derived *>(this)->ptr; }
  friend bool operator==(const Derived &a, const Derived &b) {
    return a.ptr == b.ptr;
  }
};
} // namespace detail

namespace f14::detail {
template <typename Pair> struct F14ItemIter { Pair *ptr; };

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
  using ConstIter = VectorContainerIterator<const Value *>;
  ConstIter makeConstIter(ItemIter const &it) const { return ConstIter{{}, it.ptr}; }
};

template <typename Policy> struct F14Table : Policy {
  using Value = typename Policy::Value;
  using ItemIter = typename Policy::ItemIter;
  Value *slot_;
  template <typename K> std::pair<size_t, size_t> computeHash(K const &k) const {
    size_t h = typename Policy::Hasher{}(k);
    return {h, h >> 7};
  }
  template <typename K> ItemIter find(K const &k) const {
    auto hp = computeHash(k);
    if (slot_ && hp.second != 1 && slot_->first == k)
      return ItemIter{slot_};
    return ItemIter{nullptr};
  }
};

template <typename Policy> struct F14BasicMap {
  using ConstIter = typename Policy::ConstIter;
  using Mapped = decltype(Policy::Value::second);
  F14Table<Policy> table_;

  template <typename K> ConstIter find(K const &k) const {
    return table_.makeConstIter(table_.find(k));
  }
  ConstIter end() const { return ConstIter{{}, nullptr}; }
  template <typename K> Mapped const &at(K const &k) const { return at(*this, k); }

private:
  template <typename Self, typename K>
  static Mapped const &at(Self &self, K const &k) {
    auto it = self.find(k);
    if constexpr (sizeof(Mapped) == 2) {
      if (it == self.end())
        it = self.find(K{});
    }
    if (it == self.end())
      __builtin_trap();
    return it->second;
  }
};

template <typename Key, typename Mapped, typename H, typename Eq, typename Alloc>
struct F14VectorMapImpl
    : F14BasicMap<VectorContainerPolicy<Key, Mapped, H, Eq, Alloc>> {};
} // namespace f14::detail

template <typename Key, typename Mapped, typename H = std::hash<Key>,
          typename Eq = std::equal_to<Key>,
          typename Alloc = std::allocator<std::pair<const Key, Mapped>>>
struct F14FastMap : f14::detail::F14VectorMapImpl<Key, Mapped, H, Eq, Alloc> {};
} // namespace folly

struct UserHash {
  size_t operator()(const std::string &s) const noexcept { return s.size() * 3; }
};

using LongMap = folly::F14FastMap<std::string, long>;
using DoubleMap = folly::F14FastMap<std::string, double>;
using PairMap = folly::F14FastMap<std::string, std::pair<double, double>>;
using UserMap = folly::F14FastMap<std::string, long, UserHash>;
using ShortMap = folly::F14FastMap<std::string, short>;

void opaque();
void clobber(std::string *);

// 1. Positive: three maps with different mapped types, one key. One hash.
// ON-LABEL: cir.func dso_local @_Z14pos_three_maps
// ON: cir.call @{{.*}}11computeHash
// ON-NOT: cir.call @{{.*}}11computeHash
// ON: cir.call @__cir_f14_ph_
// ON: cir.call @__cir_f14_ph_
// ON: cir.call @__cir_f14_ph_
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z14pos_three_maps
// OFF-NOT: __cir_f14_ph_
double pos_three_maps(const LongMap &a, const DoubleMap &b, const LongMap &c,
                      const std::string &k) {
  return a.at(k) + b.at(k) + c.at(k);
}

// 2. Positive: a write-free call (`std::get` on a `std::pair`) and an early
// return between the lookups do not stop the sharing.
// ON-LABEL: cir.func dso_local @_Z18pos_get_and_return
// ON: cir.call @{{.*}}11computeHash
// ON-NOT: cir.call @{{.*}}11computeHash
// ON: cir.call @__cir_f14_ph_
// ON: cir.call @__cir_f14_ph_
// ON: cir.return
double pos_get_and_return(const PairMap &r, const DoubleMap &d,
                          const std::string &k, double v) {
  const auto &lo = std::get<0>(r.at(k));
  if (v < lo)
    return 0;
  return d.at(k);
}

// 3. Negative: an opaque call between the lookups may write the key.
// ON-LABEL: cir.func dso_local @_Z15neg_opaque_call
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_opaque_call(const LongMap &a, const DoubleMap &b,
                       const std::string &k) {
  long x = a.at(k);
  opaque();
  return x + b.at(k);
}

// 4. Negative: the key escapes to a call that may write it.
// ON-LABEL: cir.func dso_local @_Z15neg_key_written
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_key_written(const LongMap &a, const DoubleMap &b, std::string k) {
  long x = a.at(k);
  clobber(&k);
  return x + b.at(k);
}

// 5. Negative: the key slot is assigned between the lookups.
// ON-LABEL: cir.func dso_local @_Z14neg_key_stored
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_key_stored(const LongMap &a, const DoubleMap &b, std::string k,
                      const std::string &other) {
  long x = a.at(k);
  k = other;
  return x + b.at(k);
}

// 6. Negative: two different keys.
// ON-LABEL: cir.func dso_local @_Z14neg_other_keys
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_other_keys(const LongMap &a, const DoubleMap &b,
                      const std::string &k1, const std::string &k2) {
  return a.at(k1) + b.at(k2);
}

// 7. Negative: the hashers differ, so the hashes differ.
// ON-LABEL: cir.func dso_local @_Z15neg_user_hasher
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_user_hasher(const LongMap &a, const UserMap &u,
                       const std::string &k) {
  return a.at(k) + u.at(k);
}

// 8. Negative: the second lookup is in a nested block.
// ON-LABEL: cir.func dso_local @_Z16neg_nested_block
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_nested_block(const LongMap &a, const DoubleMap &b,
                        const std::string &k, bool f) {
  double x = a.at(k);
  if (f)
    x += b.at(k);
  return x;
}

// 9. Negative: a defined function that writes memory is between the lookups.
// ON-LABEL: cir.func dso_local @_Z17neg_defined_write
// ON-NOT: __cir_f14_ph_
// ON: cir.return
void set_key(std::string &s, const char *p) { s.assign(p); }
double neg_defined_write(const LongMap &a, const DoubleMap &b, std::string &k,
                         const char *p) {
  long x = a.at(k);
  set_key(k, p);
  return x + b.at(k);
}

// 10. Negative: `k` was bound to `keys[i]` before `++i`, so the second
// lookup uses a different key.
// ON-LABEL: cir.func dso_local @_Z16neg_ref_slot_key
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_ref_slot_key(const LongMap &a, const DoubleMap &b,
                        const std::string *keys, int i) {
  const std::string &k = keys[i];
  ++i;
  return a.at(k) + b.at(keys[i]);
}

// 11. Positive: two keys, each looked up in two maps, interleaved. The
// second group still shares its hash after the first group is rewritten.
// ON-LABEL: cir.func dso_local @_Z18pos_two_key_groups
// ON-COUNT-2: cir.call @{{.*}}11computeHash
// ON-NOT: cir.call @{{.*}}11computeHash
// ON: cir.return
double pos_two_key_groups(const LongMap &a, const DoubleMap &b,
                          const std::string &k1, const std::string &k2) {
  return a.at(k1) + a.at(k2) + b.at(k1) + b.at(k2);
}

// 12. Negative: the `at` of a map with `short` values calls `find` a second
// time, with another key, so its clone could not be rewired. The pass skips
// the whole group.
// ON-LABEL: cir.func dso_local @_Z19neg_double_find_map
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_double_find_map(const ShortMap &a, const LongMap &b,
                           const std::string &k) {
  return a.at(k) + b.at(k);
}

// 13. Negative: the `if` writes the key and can leave its branch by `goto`,
// so it does not always return.
// ON-LABEL: cir.func dso_local @_Z12neg_goto_out
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_goto_out(const LongMap &a, const DoubleMap &b, std::string k,
                    bool f) {
  double r = a.at(k);
  if (f) {
    k = std::string();
    if (r > 1)
      goto done;
    return 0;
  }
done:
  return r + b.at(k);
}

// 14. Negative: a local with a destructor is live across the lookups, so
// an `at` that throws must unwind through its cleanup.
struct Holder {
  ~Holder();
};
// ON-LABEL: cir.func dso_local @_Z18neg_unwind_cleanup
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_unwind_cleanup(const LongMap &a, const DoubleMap &b,
                          const std::string &k) {
  Holder h;
  return a.at(k) + b.at(k);
}

// 15. Negative: the lookups sit in a `try` block, so each `at` must keep its
// unwind edge to the handler.
// ON-LABEL: cir.func dso_local @_Z13neg_try_catch
// ON-NOT: __cir_f14_ph_
// ON: cir.return
double neg_try_catch(const LongMap &a, const DoubleMap &b,
                     const std::string &k) {
  try {
    return a.at(k) + b.at(k);
  } catch (...) {
    return -1;
  }
}
// The forwarding clone of `at(K const &)` is marked `always_inline`.
// ON: cir.func always_inline internal dso_local @__cir_f14_ph_{{[0-9]+}}_{{.*}}2atI

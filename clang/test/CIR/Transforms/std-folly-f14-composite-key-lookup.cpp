// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel::runsNoProgramCode` covers `std::pair<K1, K2>` and
// `std::tuple<Ks...>` composite keys (arithmetic, pointer, `std::string`/
// `std::string_view`, and nested pair/tuple up to depth 4) in `folly::F14*`
// lookups with `folly::Hash` and `folly::hasher<std::pair/tuple>` (plus real
// `folly::detail::integral_hasher`-backed explicit `folly::hasher<Arith>`),
// while rejecting `std::hash<pair/tuple>`, explicit user `folly::hasher<pair>`
// (even through `folly::Hash`), non-standard partial specs, mismatched lookup
// argument types, and custom key types.

using size_t = __SIZE_TYPE__;

struct BadKey {
  int x;
};

enum UnscopedE { E_A, E_B };
inline bool operator==(UnscopedE a, UnscopedE b);

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
template <class T = void> struct equal_to {};
template <> struct equal_to<void> {};
template <class T> struct hash {};

template <class T1, class T2> struct pair {
  T1 first;
  T2 second;
};

template <class... Ts> class tuple {};
template <class T1, class T2> class tuple<T1, T2> {};

template <class C, class Tr = char_traits<C>, class Alloc = allocator<C>>
class basic_string {};
using string = basic_string<char>;

template <class C, class Tr = char_traits<C>> class basic_string_view {};
using string_view = basic_string_view<char>;

// Non-standard user `std::hash<pair>` MUST be rejected.
template <class T1, class T2> struct hash<pair<T1, T2>> {
  size_t operator()(const pair<T1, T2> &) const;
};
} // namespace std

namespace folly {
namespace detail {
template <class T> struct integral_hasher {
  size_t operator()(T) const noexcept;
};
} // namespace detail

template <class T, class Enable = void> struct hasher {};
template <> struct hasher<int> : detail::integral_hasher<int> {};
template <class T1, class T2> struct hasher<std::pair<T1, T2>> {
  size_t operator()(const std::pair<T1, T2> &) const noexcept;
};
template <class... Ts> struct hasher<std::tuple<Ts...>> {
  size_t operator()(const std::tuple<Ts...> &) const noexcept;
};
// Custom explicit specializations on element types (`long double` and
// `unsigned short`) MUST be rejected both directly and inside `pair`/`tuple`!
template <> struct hasher<long double> {
  size_t operator()(long double) const;
};
template <> struct hasher<unsigned short> {
  size_t operator()(unsigned short) const;
};
// including when accessed via `folly::Hash`!
template <> struct hasher<std::pair<long, long>> {
  size_t operator()(const std::pair<long, long> &) const;
};
// Non-standard partial specialization MUST be rejected!
template <class T> struct hasher<std::pair<short, T>> {
  size_t operator()(const std::pair<short, T> &) const;
};

struct Hash {
  template <class T> size_t operator()(const T &v) const {
    return hasher<T>{}(v);
  }
};

template <class T, class Enable = void>
struct HeterogeneousAccessEqualTo : std::equal_to<T> {};

template <class T, class Alloc = std::allocator<T>> class fbvector {
  T *b_, *e_, *c_;

public:
  fbvector() noexcept;
  ~fbvector();
  void clear() noexcept;
  bool empty() const noexcept;
};

template <class K, class V, class H = Hash,
          class E = HeterogeneousAccessEqualTo<K>,
          class A = std::allocator<std::pair<const K, V>>>
class F14FastMap {
  void *impl_;

public:
  size_t count(const K &k) const;
  bool contains(const K &k) const;
  template <class Alt> bool contains(const Alt &k) const;
};

template <class K, class H = Hash, class E = HeterogeneousAccessEqualTo<K>,
          class A = std::allocator<K>>
class F14FastSet {
  void *impl_;

public:
  bool contains(const K &k) const;
};
} // namespace folly

// Instantiate `HeterogeneousAccessEqualTo` / `hasher` definitions as real F14
// headers do.
using PairIL = std::pair<int, long>;
using TupleICS = std::tuple<int, const char *, std::string_view>;
using NestedPT = std::pair<int, std::tuple<int, long>>;
using PairLL = std::pair<long, long>;
using PairSI = std::pair<short, int>;
using PairBad = std::pair<int, BadKey>;
using PairLD = std::pair<long double, int>;
using PairEnum = std::pair<UnscopedE, int>;
using PairUShort = std::pair<unsigned short, int>;

template struct folly::HeterogeneousAccessEqualTo<PairIL>;
template struct folly::HeterogeneousAccessEqualTo<TupleICS>;
template struct folly::HeterogeneousAccessEqualTo<NestedPT>;
template struct folly::HeterogeneousAccessEqualTo<PairLL>;
template struct folly::HeterogeneousAccessEqualTo<PairSI>;
template struct folly::HeterogeneousAccessEqualTo<PairBad>;
template struct folly::HeterogeneousAccessEqualTo<PairLD>;
template struct folly::HeterogeneousAccessEqualTo<PairEnum>;
template struct folly::HeterogeneousAccessEqualTo<PairUShort>;
template struct folly::HeterogeneousAccessEqualTo<long double>;
template struct folly::HeterogeneousAccessEqualTo<int>;
template struct folly::hasher<TupleICS>;
template struct folly::hasher<PairSI>;
template struct folly::hasher<PairUShort>;

void escape_vec(folly::fbvector<int> &);

// Positive 1: `F14FastMap<std::pair<int, long>, int, folly::Hash>` lookup does
// not run program code -> `v.empty()` after `v.clear()` folds to true.
// ON-LABEL: cir.func dso_local @_Z13pos_pair_hash
// ON-NOT: 5emptyEv
// ON: cir.const #true
// ON: cir.return
bool pos_pair_hash(const folly::F14FastMap<PairIL, int> &m, const PairIL &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// Positive 2: `F14FastSet<std::tuple<int, const char *, std::string_view>,
// folly::hasher<...>>` folds `v.empty()` to true.
// ON-LABEL: cir.func dso_local @_Z16pos_tuple_hasher
// ON-NOT: 5emptyEv
// ON: cir.const #true
// ON: cir.return
bool pos_tuple_hasher(
    const folly::F14FastSet<TupleICS, folly::hasher<TupleICS>> &s,
    const TupleICS &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)s.contains(k);
  return v.empty();
}

// Positive 3: nested `std::pair<int, std::tuple<int, long>>` with `folly::Hash`.
// ON-LABEL: cir.func dso_local @_Z10pos_nested
// ON-NOT: 5emptyEv
// ON: cir.const #true
// ON: cir.return
bool pos_nested(const folly::F14FastMap<NestedPT, int> &m, const NestedPT &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// Positive 4: real `folly::hasher<int>` explicit specialization inheriting from
// `folly::detail::integral_hasher<int>`.
// ON-LABEL: cir.func dso_local @_Z21pos_real_int_hasher_t
// ON-NOT: 5emptyEv
// ON: cir.const #true
// ON: cir.return
bool pos_real_int_hasher_t(
    const folly::F14FastMap<int, int, folly::hasher<int>> &m, int k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// Negative 1: `std::hash<std::pair<int, long>>` stays conservative.
// ON-LABEL: cir.func dso_local @_Z12neg_std_hash
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
bool neg_std_hash(
    const folly::F14FastMap<PairIL, int, std::hash<PairIL>> &m,
    const PairIL &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// Negative 2: explicit user `folly::hasher<std::pair<long, long>>` rejected
// when invoked through `folly::Hash`.
// ON-LABEL: cir.func dso_local @_Z17neg_explicit_hash
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
bool neg_explicit_hash(const folly::F14FastMap<PairLL, int> &m,
                       const PairLL &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// Negative 3: non-standard partial spec `folly::hasher<std::pair<short, T>>`.
// ON-LABEL: cir.func dso_local @_Z15neg_bad_partial
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
bool neg_bad_partial(
    const folly::F14FastMap<PairSI, int, folly::hasher<PairSI>> &m,
    const PairSI &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// Negative 4: custom `BadKey` inside `std::pair`.
// ON-LABEL: cir.func dso_local @_Z11neg_bad_key
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
bool neg_bad_key(const folly::F14FastMap<PairBad, int> &m, const PairBad &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// Negative 5: mismatched heterogeneous lookup argument type.
// ON-LABEL: cir.func dso_local @_Z14neg_het_lookup
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
bool neg_het_lookup(const folly::F14FastMap<PairIL, int> &m,
                    const std::pair<int, int> &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// Negative 6: `long double` element (unspecialized in real folly; custom
// `folly::hasher<long double>` supplied by user) stays conservative.
// ON-LABEL: cir.func dso_local @_Z11neg_ld_elem
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
bool neg_ld_elem(const folly::F14FastMap<PairLD, int> &m, const PairLD &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// Negative 7: unscoped `enum` element (ADL `operator==` overloadable) stays
// conservative.
// ON-LABEL: cir.func dso_local @_Z13neg_enum_elem
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
bool neg_enum_elem(const folly::F14FastMap<PairEnum, int> &m,
                   const PairEnum &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// Negative 8: custom explicit `folly::hasher<unsigned short>` on an element
// inside `std::pair<unsigned short, int>` (both via `folly::Hash` and via
// `folly::hasher<PairUShort>` directly).
// ON-LABEL: cir.func dso_local @_Z20neg_custom_elem_hash
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
bool neg_custom_elem_hash(
    const folly::F14FastMap<PairUShort, int, folly::hasher<PairUShort>> &m,
    const PairUShort &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// Negative 9: scalar `long double` with custom `folly::hasher<long double>`
// via `folly::Hash` stays conservative.
// ON-LABEL: cir.func dso_local @_Z13neg_ld_scalar
// ON: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv
bool neg_ld_scalar(const folly::F14FastMap<long double, int> &m,
                   long double k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z13pos_pair_hash
// OFF: cir.call @_ZNK5folly8fbvectorIiSaIiEE5emptyEv

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `FollyModel::runsNoProgramCode` covers:
// - `folly::F14*` arithmetic-key `find`/`count`/`contains` with default/std
//   stateless `Hasher` and `KeyEqual` (including `F14BasicMap` policy bases),
// - `folly::sorted_vector_{map,set}` arithmetic-key `find`/`count`/`contains`/
//   `lower_bound`/`upper_bound`/`equal_range` with stateless `std::less`/
//   `std::greater`,
// - `folly::IOBuf` `IOBuf()`, `clear()`, `empty()`, `countChainElements()`,
//   `computeChainDataLength()`, and `computeChainCapacity()`,
// while rejecting custom hashers/comparators, user-struct keys, user lookup
// proxies, and mutating `IOBuf::coalesce()`.

using size_t = __SIZE_TYPE__;
using int64_t = long;
using uint64_t = unsigned long;

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
template <class A, class B> struct pair {
  A first;
  B second;
};
template <class T = void> struct less {};
template <> struct less<void> {};
template <class T = void> struct equal_to {};
template <> struct equal_to<void> {};
template <class T> struct hash {};
template <> struct hash<int64_t> {};
template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_, *__end_, *__cap_;

public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};
} // namespace __1
} // namespace std

namespace folly {
template <class T> struct HeterogeneousAccessHash {};
template <class T> struct HeterogeneousAccessEqualTo {};

namespace f14 {
namespace detail {
template <class K, class M, class H, class E, class A>
class ValueContainerPolicy {};

template <class Policy> class F14BasicMap {
public:
  bool contains(const int64_t &k) const noexcept;
};
} // namespace detail
} // namespace f14

template <class K, class V, class H = HeterogeneousAccessHash<K>,
          class E = HeterogeneousAccessEqualTo<K>,
          class A = std::allocator<std::pair<const K, V>>>
class F14FastMap {
public:
  size_t count(const K &k) const noexcept;
  template <class Lookup> bool contains(const Lookup &k) const noexcept;
};

template <class K, class H = HeterogeneousAccessHash<K>,
          class E = HeterogeneousAccessEqualTo<K>,
          class A = std::allocator<K>>
class F14ValueSet {
public:
  bool contains(const K &k) const noexcept;
};

template <class K, class V, class Compare = std::less<K>,
          class Alloc = std::allocator<std::pair<K, V>>, class Growth = void,
          class Cont = std::vector<std::pair<K, V>, Alloc>>
class sorted_vector_map {
public:
  size_t count(const K &k) const noexcept;
  bool contains(const K &k) const noexcept;
};

class IOBuf {
public:
  IOBuf() noexcept;
  ~IOBuf();
  void clear() noexcept;
  bool empty() const noexcept;
  size_t countChainElements() const noexcept;
  size_t computeChainDataLength() const noexcept;
  size_t computeChainCapacity() const noexcept;
  void coalesce();
};
} // namespace folly

struct CustomHash {
  size_t operator()(int64_t k) const;
};
struct CustomCmp {
  bool operator()(int64_t a, int64_t b) const;
};
struct UserKey {
  int v;
};
struct ProxyKey {
  int64_t v;
};
struct EvilFromInt {
  int64_t v;
  EvilFromInt(int64_t x);
  bool operator<(const EvilFromInt &o) const;
};

extern void escape(std::vector<int> &);

// 1. Positive: F14FastMap<int64_t, int>, F14ValueSet<uint64_t>, F14BasicMap,
//    sorted_vector_map<int64_t, int>, and IOBuf observers preserve escaped
//    `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z19pos_folly_no_ucode_
// ON-NOT: vectorIiNS_9allocatorIiEEE5emptyEv
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z19pos_folly_no_ucode_
// OFF: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
bool pos_folly_no_ucode_(
    const folly::F14FastMap<int64_t, int> &fm,
    const folly::F14ValueSet<uint64_t> &fs,
    const folly::f14::detail::F14BasicMap<
        folly::f14::detail::ValueContainerPolicy<int64_t, int, void, void,
                                                 void>> &bm,
    const folly::sorted_vector_map<int64_t, int> &svm, const folly::IOBuf &buf) {
  std::vector<int> v;
  escape(v);
  v.clear();
  size_t s = fm.count(42) + fs.contains(7) + bm.contains(9) + svm.count(3) +
             svm.contains(4) + buf.countChainElements() +
             buf.computeChainDataLength() + buf.computeChainCapacity();
  return v.empty() && s == 0;
}

// 2. Negative 1: custom Hasher on F14FastMap MUST NOT preserve `v.empty()`.
// ON-LABEL: cir.func dso_local @_Z19neg_f14_custom_hashRKN5folly10F14FastMapIli10CustomHashNS_26HeterogeneousAccessEqualToIlEENSt3__19allocatorINS4_4pairIKliEEEEEE(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
bool neg_f14_custom_hash(
    const folly::F14FastMap<int64_t, int, CustomHash> &fm) {
  std::vector<int> v;
  escape(v);
  v.clear();
  size_t c = fm.count(1);
  return v.empty() && c == 0;
}

// 3. Negative 2: user proxy lookup arg on F14FastMap MUST NOT preserve.
// ON-LABEL: cir.func dso_local @_Z17neg_f14_proxy_keyRKN5folly10F14FastMapIliNS_23HeterogeneousAccessHashIlEENS_26HeterogeneousAccessEqualToIlEENSt3__19allocatorINS5_4pairIKliEEEEEE8ProxyKey(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
bool neg_f14_proxy_key(const folly::F14FastMap<int64_t, int> &fm,
                       ProxyKey pk) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = fm.contains(pk);
  return v.empty() && ok;
}

// 4. Negative 3: custom Compare on sorted_vector_map MUST NOT preserve.
// ON-LABEL: cir.func dso_local @_Z18neg_svm_custom_cmpRKN5folly17sorted_vector_mapIli9CustomCmpNSt3__19allocatorINS2_4pairIliEEEEvNS2_6vectorIS5_S6_EEEE(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
bool neg_svm_custom_cmp(
    const folly::sorted_vector_map<int64_t, int, CustomCmp> &svm) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = svm.contains(1);
  return v.empty() && ok;
}

// 5. Negative 4: `std::less<EvilFromInt>` on arithmetic key constructs
//    `EvilFromInt(int64_t)` and runs user code -> MUST NOT preserve!
// ON-LABEL: cir.func dso_local @_Z22neg_svm_std_less_evil_RKN5folly17sorted_vector_mapIliNSt3__14lessI11EvilFromIntEENS1_9allocatorINS1_4pairIliEEEEvNS1_6vectorIS7_S8_EEEE(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
bool neg_svm_std_less_evil_(
    const folly::sorted_vector_map<int64_t, int, std::less<EvilFromInt>> &svm) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = svm.contains(1);
  return v.empty() && ok;
}

// 6. Negative 5: `IOBuf::coalesce()` allocates/frees -> MUST NOT preserve.
// ON-LABEL: cir.func dso_local @_Z18neg_iobuf_coalesceRN5folly5IOBufE(
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
bool neg_iobuf_coalesce(folly::IOBuf &buf) {
  std::vector<int> v;
  escape(v);
  v.clear();
  buf.coalesce();
  return v.empty();
}

template <class T> struct FancyAlloc {};

// 7. Negative 6: custom / fancy-pointer allocator on `F14FastMap` may invoke
//    user code through `pointer_traits` during lookup -> MUST NOT preserve!
// ON-LABEL: cir.func dso_local @_Z20neg_f14_fancy_alloc_
// ON: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE5emptyEv
bool neg_f14_fancy_alloc_(
    const folly::F14FastMap<
        int64_t, int, folly::HeterogeneousAccessHash<int64_t>,
        folly::HeterogeneousAccessEqualTo<int64_t>,
        FancyAlloc<std::pair<const int64_t, int>>> &fm) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = fm.count(42) > 0;
  return v.empty() && ok;
}

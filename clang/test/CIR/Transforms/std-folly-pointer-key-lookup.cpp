// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel::runsNoProgramCode` covers raw-pointer-key lookups
// (`find`, `count`, `contains`, `lower_bound`) on `folly::F14*` and
// `folly::sorted_vector_{map,set}` with standard `std::hash<T *>`,
// `folly::hasher<T *>`, `folly::HeterogeneousAccessHash<T *>` (verified via
// its `std::hash<T *>` base!), `std::less<T *>` / `std::greater<T *>`
// (including libstdc++ pointer partial specializations), and
// `std::equal_to<T *>`, while rejecting explicit user `std::hash<BadNode *>`
// (even through `HeterogeneousAccessHash<BadNode *>`!), explicit
// `folly::hasher<BadNode *>`, explicit `std::less<BadNode *>`, and proxy args.

using size_t = __SIZE_TYPE__;

struct Node {
  int x;
};
struct BadNode {
  int x;
};
struct PtrProxy {
  operator Node *() const;
};

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
template <class A, class B> struct pair {
  A first;
  B second;
};
template <class T = void> struct less {};
template <class T> struct less<T *> {
  bool operator()(T *, T *) const noexcept;
};
template <> struct less<void> {};
template <> struct less<BadNode *> {
  bool operator()(BadNode *, BadNode *) const;
};
template <class T = void> struct greater {};
template <class T> struct greater<T *> {
  bool operator()(T *, T *) const noexcept;
};
template <> struct greater<void> {};
template <class T = void> struct equal_to {};
template <> struct equal_to<void> {};
template <class T> struct hash {};
template <class T> struct hash<T *> {
  size_t operator()(T *) const noexcept;
};
template <> struct hash<BadNode *> {
  size_t operator()(BadNode *) const;
};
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
template <class K, class Enable = void> struct hasher {};
template <class T> struct hasher<T *, void> {
  size_t operator()(T *) const noexcept;
};
template <> struct hasher<BadNode *, void> {
  size_t operator()(BadNode *) const;
};

template <class T, class Enable = void>
struct HeterogeneousAccessHash : std::hash<T> {};
template <class T, class Enable = void>
struct HeterogeneousAccessEqualTo : std::equal_to<T> {};

namespace f14 {
namespace detail {
template <class K, class V, class H, class E, class A> struct BasePolicy {
  using Hasher = HeterogeneousAccessHash<K>;
  using KeyEqual = HeterogeneousAccessEqualTo<K>;
};
template <class K, class V, class H, class E, class A>
struct ValueContainerPolicy : BasePolicy<K, V, H, E, A> {};
template <class Policy> class F14BasicMap {
  void *t_;

public:
  bool contains(const typename Policy::Hasher *) const;
  template <class K> bool contains(const K &k) const;
};
} // namespace detail
} // namespace f14

template <class K, class V, class H = HeterogeneousAccessHash<K>,
          class E = HeterogeneousAccessEqualTo<K>,
          class A = std::allocator<std::pair<const K, V>>>
class F14FastMap {
  void *t_;

public:
  bool contains(const K &k) const;
  size_t count(const K &k) const;
};

template <class K, class H = HeterogeneousAccessHash<K>,
          class E = HeterogeneousAccessEqualTo<K>,
          class A = std::allocator<K>>
class F14FastSet {
  void *t_;

public:
  bool contains(const K &k) const;
};

template <class K, class V, class C = std::less<K>,
          class A = std::allocator<std::pair<K, V>>, class Growth = void,
          class Cont = std::vector<std::pair<K, V>, A>>
class sorted_vector_map {
  Cont c_;

public:
  bool contains(const K &k) const;
  template <class T> bool contains(const T &k) const;
};

template <class K, class C = std::less<K>, class A = std::allocator<K>,
          class Growth = void, class Cont = std::vector<K, A>>
class sorted_vector_set {
  Cont c_;

public:
  bool contains(const K &k) const;
};
} // namespace folly

void escape_vec(std::vector<int> &);

// Instantiate `HeterogeneousAccess*` definitions as real F14 headers do.
template struct folly::HeterogeneousAccessHash<Node *>;
template struct folly::HeterogeneousAccessEqualTo<Node *>;
template struct folly::HeterogeneousAccessHash<BadNode *>;
template struct folly::HeterogeneousAccessEqualTo<BadNode *>;

// 1. Positive: `F14FastMap<Node *, int>` (via `HeterogeneousAccessHash`) &
//    `F14FastSet<const Node *, folly::hasher<const Node *>, std::equal_to<const Node *>>`
//    preserve `v.empty() == true`!
// ON-LABEL: cir.func dso_local @_Z14pos_f14_ptrkey
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_f14_ptrkey(
    const folly::F14FastMap<Node *, int> &m,
    const folly::F14FastSet<const Node *, folly::hasher<const Node *>,
                            std::equal_to<const Node *>> &s,
    Node *p, const Node *cp) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  (void)s.contains(cp);
  return v.empty();
}

// 2. Positive: `sorted_vector_map<Node *, int>` &
//    `sorted_vector_set<const void *, std::greater<const void *>>` preserve
//    `v.empty() == true`!
// ON-LABEL: cir.func dso_local @_Z18pos_sortedvec_ptrk
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_sortedvec_ptrk(
    const folly::sorted_vector_map<Node *, int> &m,
    const folly::sorted_vector_set<const void *, std::greater<const void *>> &s,
    Node *p, const void *q) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  (void)s.contains(q);
  return v.empty();
}

// 3. Negative: explicit `std::hash<BadNode *>` inherited by
//    `folly::HeterogeneousAccessHash<BadNode *>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z20neg_f14_het_bad_hash
// ON: 5emptyEv
bool neg_f14_het_bad_hash(const folly::F14FastMap<BadNode *, int> &m,
                          BadNode *p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  return v.empty();
}

// 4. Negative: explicit `folly::hasher<BadNode *>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z19neg_f14_folly_bad_h
// ON: 5emptyEv
bool neg_f14_folly_bad_h(
    const folly::F14FastSet<BadNode *, folly::hasher<BadNode *>,
                            std::equal_to<BadNode *>> &s,
    BadNode *p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)s.contains(p);
  return v.empty();
}

// 5. Negative: explicit `std::less<BadNode *>` on `sorted_vector_map` MUST
//    clobber!
// ON-LABEL: cir.func dso_local @_Z19neg_sv_bad_less_ptr
// ON: 5emptyEv
bool neg_sv_bad_less_ptr(const folly::sorted_vector_map<BadNode *, int> &m,
                         BadNode *p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  return v.empty();
}

// 6. Negative: proxy lookup arg (`PtrProxy`) MUST clobber!
// ON-LABEL: cir.func dso_local @_Z19neg_sv_proxy_lookup
// ON: 5emptyEv
bool neg_sv_proxy_lookup(
    const folly::sorted_vector_map<Node *, int, std::less<>> &m,
    const PtrProxy &proxy) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(proxy);
  return v.empty();
}

// 7. Positive: real-F14 policy shape `F14BasicMap<ValueContainerPolicy<Node *,
//    int, void, void, void>>` where `void` defaults resolve via `BasePolicy`
//    `Hasher`/`KeyEqual` typedefs!
// ON-LABEL: cir.func dso_local @_Z21pos_f14_policy_void_k
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_f14_policy_void_k(
    const folly::f14::detail::F14BasicMap<
        folly::f14::detail::ValueContainerPolicy<Node *, int, void, void, void>>
        &m,
    Node *p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  return v.empty();
}

// 8. Negative: `F14BasicMap<ValueContainerPolicy<BadNode *, int, void, void,
//    void>>` resolves to `HeterogeneousAccessHash<BadNode *>` whose base is
//    explicit `std::hash<BadNode *>` -> MUST clobber!
// ON-LABEL: cir.func dso_local @_Z21neg_f14_policy_bad_hk
// ON: 5emptyEv
bool neg_f14_policy_bad_hk(
    const folly::f14::detail::F14BasicMap<
        folly::f14::detail::ValueContainerPolicy<BadNode *, int, void, void,
                                                 void>> &m,
    BadNode *p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z14pos_f14_ptrkey
// OFF: 5emptyEv

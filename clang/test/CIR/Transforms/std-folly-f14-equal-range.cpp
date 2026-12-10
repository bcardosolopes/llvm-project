// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel` classifies 1-arg `folly::F14*::equal_range(key)` as
// `StdMember::EqualRange` and marks it `runsNoProgramCode` for verified
// arithmetic and raw-pointer keys, while rejecting explicit `std::hash<BadNode *>`
// and 2-arg `equal_range(token, key)` overloads.

using size_t = __SIZE_TYPE__;

struct Node {
  int x;
};
struct BadNode {
  int x;
};
struct PrehashToken {};

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
template <class A, class B> struct pair {
  A first;
  B second;
};
template <class T = void> struct equal_to {};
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
template <class T, class Enable = void>
struct HeterogeneousAccessHash : std::hash<T> {};
template <class T, class Enable = void>
struct HeterogeneousAccessEqualTo : std::equal_to<T> {};

template <class K, class V, class H = HeterogeneousAccessHash<K>,
          class E = HeterogeneousAccessEqualTo<K>,
          class A = std::allocator<std::pair<const K, V>>>
class F14ValueMap {
  void *t_;

public:
  std::pair<void *, void *> equal_range(const K &k) const;
  std::pair<void *, void *> equal_range(PrehashToken, const K &k) const;
};

template <class K, class H = HeterogeneousAccessHash<K>,
          class E = HeterogeneousAccessEqualTo<K>,
          class A = std::allocator<K>>
class F14FastSet {
  void *t_;

public:
  std::pair<void *, void *> equal_range(const K &k) const;
};
} // namespace folly

template struct folly::HeterogeneousAccessHash<Node *>;
template struct folly::HeterogeneousAccessEqualTo<Node *>;
template struct folly::HeterogeneousAccessHash<BadNode *>;
template struct folly::HeterogeneousAccessEqualTo<BadNode *>;

void escape_vec(std::vector<int> &);

// 1. Positive: `F14ValueMap<int, int>::equal_range(k)` &
//    `F14FastSet<Node *>::equal_range(p)` preserve `v.empty() == true`!
// ON-LABEL: cir.func dso_local @_Z19pos_f14_equal_range
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_f14_equal_range(const folly::F14ValueMap<int, int> &m,
                         const folly::F14FastSet<Node *> &s, int k, Node *p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.equal_range(k);
  (void)s.equal_range(p);
  return v.empty();
}

// 2. Negative: explicit `std::hash<BadNode *>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z18neg_f14_er_badhash
// ON: 5emptyEv
bool neg_f14_er_badhash(const folly::F14ValueMap<BadNode *, int> &m,
                        BadNode *p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.equal_range(p);
  return v.empty();
}

// 3. Negative: 2-arg `equal_range(PrehashToken, k)` stays `MutateOther` ->
//    MUST clobber!
// ON-LABEL: cir.func dso_local @_Z17neg_f14_er_twoarg
// ON: 5emptyEv
bool neg_f14_er_twoarg(const folly::F14ValueMap<int, int> &m, PrehashToken tok,
                       int k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.equal_range(tok, k);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z19pos_f14_equal_range
// OFF: 5emptyEv

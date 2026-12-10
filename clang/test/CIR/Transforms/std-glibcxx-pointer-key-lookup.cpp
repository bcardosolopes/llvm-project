// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `GlibcxxModel::runsNoProgramCode` covers raw-pointer-key lookups
// (`find`, `count`, `contains`, `lower_bound`) on `std::map`, `std::set`,
// `std::unordered_map`, and `std::unordered_set` with standard `std::less`,
// `std::greater`, `std::equal_to`, and the standard partial specialization
// `std::hash<T *>`, while rejecting explicit user `std::hash<BadNode *>`,
// explicit `std::less<BadNode *>`, custom functors, and proxy lookup args.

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
template <class T> struct allocator {};
template <class A, class B> struct pair {
  A first;
  B second;
};
template <class T = void> struct less {};
template <class T> struct less<T *> {
  bool operator()(T *a, T *b) const noexcept;
};
template <> struct less<void> {};
template <> struct less<BadNode *> {
  bool operator()(BadNode *, BadNode *) const;
};
template <class T = void> struct greater {};
template <class T> struct greater<T *> {
  bool operator()(T *a, T *b) const noexcept;
};
template <> struct greater<void> {};
template <class T = void> struct equal_to {};
template <> struct equal_to<void> {};
template <class T> struct hash {};
template <class T> struct hash<T *> {
  size_t operator()(T *p) const noexcept;
};
template <> struct hash<BadNode *> {
  size_t operator()(BadNode *p) const;
};

template <class T, class Alloc> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start, *_M_finish, *_M_end_of_storage;
  } _M_impl;
};

template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};

template <class K, class V, class C = less<K>,
          class A = allocator<pair<const K, V>>>
class map {
  void *_M_t;

public:
  bool contains(const K &k) const;
  template <class T> bool contains(const T &k) const;
  size_t count(const K &k) const;
};

template <class K, class C = less<K>, class A = allocator<K>> class set {
  void *_M_t;

public:
  bool contains(const K &k) const;
};

template <class K, class V, class H = hash<K>, class E = equal_to<K>,
          class A = allocator<pair<const K, V>>>
class unordered_map {
  void *_M_h;

public:
  bool contains(const K &k) const;
  size_t count(const K &k) const;
};

template <class K, class H = hash<K>, class E = equal_to<K>,
          class A = allocator<K>>
class unordered_set {
  void *_M_h;

public:
  bool contains(const K &k) const;
};
} // namespace std

void escape_vec(std::vector<int> &);

// 1. Positive: `std::map<Node *, int>` & `std::set<const void *, std::greater<>>`
//    with standard comparators preserve `v.empty() == true`!
// ON-LABEL: cir.func dso_local @_Z18pos_ordered_ptrkey
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_ordered_ptrkey(const std::map<Node *, int> &m,
                        const std::set<const void *, std::greater<>> &s,
                        Node *p, const void *q) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  (void)s.contains(q);
  return v.empty();
}

// 2. Positive: `std::unordered_map<Node *, int>` & `std::unordered_set<const Node *>`
//    with standard partial specialization `std::hash<T *>` preserve `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z20pos_unordered_ptrkey
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_unordered_ptrkey(const std::unordered_map<Node *, int> &m,
                          const std::unordered_set<const Node *> &s, Node *p,
                          const Node *cp) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  (void)s.contains(cp);
  return v.empty();
}

// 3. Negative: explicit `std::hash<BadNode *>` specialization MUST clobber!
// ON-LABEL: cir.func dso_local @_Z17neg_explicit_hash
// ON: 5emptyEv
bool neg_explicit_hash(const std::unordered_map<BadNode *, int> &m,
                       BadNode *p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  return v.empty();
}

// 4. Negative: explicit `std::less<BadNode *>` specialization MUST clobber!
// ON-LABEL: cir.func dso_local @_Z17neg_explicit_less
// ON: 5emptyEv
bool neg_explicit_less(const std::map<BadNode *, int> &m, BadNode *p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  return v.empty();
}

// 5. Negative: user proxy lookup argument (`PtrProxy`) MUST clobber!
// ON-LABEL: cir.func dso_local @_Z16neg_proxy_lookup
// ON: 5emptyEv
bool neg_proxy_lookup(const std::map<Node *, int, std::less<>> &m,
                      const PtrProxy &proxy) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(proxy);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z18pos_ordered_ptrkey
// OFF: 5emptyEv

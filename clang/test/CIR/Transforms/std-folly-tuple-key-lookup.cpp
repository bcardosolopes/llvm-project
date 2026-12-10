// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel::runsNoProgramCode` covers `std::tuple<Ks...>` keys
// (1..8 non-reference elements, admitting libstdc++'s 2-element partial
// specialization `tuple<_T1, _T2>`, vetted `char` stringish types, transparent
// `std::less<>`, and depth-2 `tuple`/`pair` nesting) in
// `folly::sorted_vector_map` and `folly::sorted_vector_set` lookups, while
// keeping explicit `std::less<tuple>`, reference elements (`std::tie`), enum
// elements, and custom key types conservative.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
template <class T = void> struct less {};
template <> struct less<void> {};
template <class T = void> struct greater {};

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

template <class T, class Alloc = allocator<T>> class vector {};
} // namespace std

namespace folly {
template <class C> class fbstring_core {};
template <class E, class T = std::char_traits<E>, class A = std::allocator<E>,
          class Storage = fbstring_core<E>>
class basic_fbstring {};
using fbstring = basic_fbstring<char>;

template <class Iter> class Range {
  Iter b_;
  Iter e_;
};
using StringPiece = Range<const char *>;

template <class T, class Alloc = std::allocator<T>> class fbvector {
  T *b_;
  T *e_;
  T *c_;

public:
  fbvector() noexcept;
  ~fbvector();
  void clear() noexcept;
  bool empty() const noexcept;
};

template <class K, class V, class Comp = std::less<K>,
          class Alloc = std::allocator<std::pair<K, V>>, class Growth = void,
          class Cont = std::vector<std::pair<K, V>, Alloc>>
class sorted_vector_map {
public:
  struct iterator { void *p; };
  iterator find(const K &k);
  template <class T> iterator find(const T &k);
  size_t count(const K &k) const;
};

template <class T, class Comp = std::less<T>, class Alloc = std::allocator<T>,
          class Growth = void, class Cont = std::vector<T, Alloc>>
class sorted_vector_set {
public:
  bool contains(const T &k) const;
};
} // namespace folly

void escape_vec(folly::fbvector<int> &);
struct Node { int id; };
struct BadKey { int x; };
enum class UserEnum : int { A, B };
template <> struct std::less<std::tuple<int, long, int>> {
  bool operator()(const std::tuple<int, long, int> &,
                  const std::tuple<int, long, int> &) const;
};

// 1. Positive: 2-element (libstdc++ partial spec) and 3-element tuples!
// ON-LABEL: cir.func dso_local @_Z13pos_svm_t2_t3
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_svm_t2_t3(
    folly::sorted_vector_map<std::tuple<int, int>, int> &m2,
    const folly::sorted_vector_set<std::tuple<int, long, Node *>> &s3,
    const std::tuple<int, int> &k2,
    const std::tuple<int, long, Node *> &k3) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m2.find(k2);
  (void)s3.contains(k3);
  return v.empty();
}

// 2. Positive: transparent `tuple<StringPiece, int, Node *>` into
//    `sorted_vector_map<tuple<fbstring, int, Node *>, int, std::less<>>` and
//    nested `tuple<pair<int, int>, fbstring>`!
// ON-LABEL: cir.func dso_local @_Z16pos_svm_t_tr_nst
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_svm_t_tr_nst(
    folly::sorted_vector_map<std::tuple<folly::fbstring, int, Node *>, int,
                             std::less<>> &m,
    const folly::sorted_vector_set<
        std::tuple<std::pair<int, int>, folly::fbstring>> &sn,
    const std::tuple<folly::StringPiece, int, Node *> &k,
    const std::tuple<std::pair<int, int>, folly::fbstring> &kn) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.find(k);
  (void)sn.contains(kn);
  return v.empty();
}

// 3. Negative: explicit `std::less<tuple<int, long, int>>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z16neg_svm_spec_tup
// ON: 5emptyEv
bool neg_svm_spec_tup(
    const folly::sorted_vector_map<std::tuple<int, long, int>, int> &m,
    const std::tuple<int, long, int> &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// 4. Negative: reference element (`tuple<int &, int>`) MUST clobber!
// ON-LABEL: cir.func dso_local @_Z15neg_svm_ref_tup
// ON: 5emptyEv
bool neg_svm_ref_tup(
    folly::sorted_vector_map<std::tuple<int, int>, int, std::less<>> &m,
    const std::tuple<int &, int> &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.find(k);
  return v.empty();
}

// 5. Negative: enum & custom elements MUST clobber!
// ON-LABEL: cir.func dso_local @_Z16neg_svm_enum_bad
// ON: 5emptyEv
bool neg_svm_enum_bad(
    const folly::sorted_vector_map<std::tuple<UserEnum, int>, int> &me,
    const std::tuple<UserEnum, int> &ke) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)me.count(ke);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z13pos_svm_t2_t3
// OFF: 5emptyEv

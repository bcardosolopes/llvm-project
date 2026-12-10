// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel::runsNoProgramCode` covers `std::pair<K1, K2>` keys
// (non-enum arithmetic, raw pointers, vetted `char` stringish types including
// `folly::fbstring` / `folly::StringPiece` / `std::string` / `std::string_view`,
// and depth-2 nested pairs) in `folly::sorted_vector_map` and
// `folly::sorted_vector_set` lookups with primary `std::less`/`std::greater` or
// transparent `std::less<void>`/`std::greater<void>`, while keeping explicit
// `std::less<pair>`, enum elements, and custom key types conservative.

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
template <> struct std::less<std::pair<int, long>> {
  bool operator()(std::pair<int, long> a, std::pair<int, long> b) const;
};

// 1. Positive: `sorted_vector_map<std::pair<int, int>, int>::find` does NOT
//    clobber `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z13pos_svm_pair_
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_svm_pair_(folly::sorted_vector_map<std::pair<int, int>, int> &m,
                   const std::pair<int, int> &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.find(k);
  return v.empty();
}

// 2. Positive: transparent `sorted_vector_map<std::pair<fbstring, Node *>, int,
//    std::less<>>` looked up with `std::pair<StringPiece, Node *>`!
// ON-LABEL: cir.func dso_local @_Z16pos_svm_fbstr_tr
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_svm_fbstr_tr(
    folly::sorted_vector_map<std::pair<folly::fbstring, Node *>, int,
                             std::less<>> &m,
    const std::pair<folly::StringPiece, Node *> &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.find(k);
  return v.empty();
}

// 3. Positive: nested `sorted_vector_set<std::pair<std::pair<int, int>, int>>`!
// ON-LABEL: cir.func dso_local @_Z14pos_svs_nested
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_svs_nested(
    const folly::sorted_vector_set<std::pair<std::pair<int, int>, int>> &s,
    const std::pair<std::pair<int, int>, int> &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)s.contains(k);
  return v.empty();
}

// 4. Negative: explicit `std::less<std::pair<int, long>>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z17neg_svm_spec_less
// ON: 5emptyEv
bool neg_svm_spec_less(
    const folly::sorted_vector_map<std::pair<int, long>, int> &m,
    const std::pair<int, long> &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// 5. Negative: `std::pair<UserEnum, int>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z12neg_svm_enum
// ON: 5emptyEv
bool neg_svm_enum(
    const folly::sorted_vector_map<std::pair<UserEnum, int>, int> &m,
    const std::pair<UserEnum, int> &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// 6. Negative: `std::pair<BadKey, int>` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z11neg_svm_bad
// ON: 5emptyEv
bool neg_svm_bad(
    const folly::sorted_vector_map<std::pair<BadKey, int>, int> &m,
    const std::pair<BadKey, int> &k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}


enum UnscopedSvmEnum { USE_A = 0, USE_B = 1 };
bool operator<(UnscopedSvmEnum a, UnscopedSvmEnum b);

// 7. Negative (8211398f): unscoped enum key with user `operator<` on
//    `folly::sorted_vector_map` MUST clobber (`isArithmeticType()` is true for
//    unscoped enums)!
// ON-LABEL: cir.func dso_local @_Z21neg_svm_unscoped_enum
// ON: 5emptyEv
bool neg_svm_unscoped_enum(
    const folly::sorted_vector_map<UnscopedSvmEnum, int> &m,
    UnscopedSvmEnum k) {
  folly::fbvector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.count(k);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z13pos_svm_pair_
// OFF: 5emptyEv

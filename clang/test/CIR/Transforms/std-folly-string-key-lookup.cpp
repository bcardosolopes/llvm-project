// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel::runsNoProgramCode` covers char stringish keys
// (`std::string`, `std::string_view`, `folly::fbstring`, `folly::StringPiece`)
// in `folly::F14*` (including transparent `HeterogeneousAccessHash` /
// `HeterogeneousAccessEqualTo` inheriting `folly::detail::TransparentRangeHash<char>` /
// `TransparentRangeEqualTo<char>` and `void`-erased `BasePolicy` typedefs) and
// `folly::sorted_vector_{map,set}`, while rejecting custom `char_traits`,
// custom hashers/comparators, and proxy lookup arguments.

using size_t = __SIZE_TYPE__;

struct MyTraits {};
struct StrProxy {
  operator const char *() const;
};
struct MyHash {
  template <class T> size_t operator()(const T &) const;
};

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
template <class C> struct char_traits {};
template <class A, class B> struct pair {
  A first;
  B second;
};
template <class T = void> struct less {};
template <> struct less<void> {};
template <class T = void> struct equal_to {};
template <> struct equal_to<void> {};
template <class T> struct hash {};

template <class C, class Tr = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  void *__r_;
  size_t __sz_;
  size_t __cap_;
};
using string = basic_string<char>;

template <class C, class Tr = char_traits<C>> class basic_string_view {
  const C *__data_;
  size_t __size_;
};
using string_view = basic_string_view<char>;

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
template <class C> class fbstring_core {};
template <class E, class T = std::char_traits<E>, class A = std::allocator<E>,
          class Storage = fbstring_core<E>>
class basic_fbstring {
  Storage s_;
};
using fbstring = basic_fbstring<char>;

template <class Iter> class Range {
  Iter b_, e_;
};
using StringPiece = Range<const char *>;

namespace detail {
template <class T> struct TransparentRangeHash {};
template <class T> struct TransparentRangeEqualTo {};
} // namespace detail

template <class T, class Enable = void>
struct HeterogeneousAccessHash : detail::TransparentRangeHash<char> {};
template <class T, class Enable = void>
struct HeterogeneousAccessEqualTo : detail::TransparentRangeEqualTo<char> {};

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
  void force_policy(typename Policy::Hasher *, typename Policy::KeyEqual *);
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
  template <class T> bool contains(const T &k) const;
};

template <class K, class V, class C = std::less<K>,
          class A = std::allocator<std::pair<K, V>>, class Growth = void,
          class Cont = std::vector<std::pair<K, V>, A>>
class sorted_vector_map {
  Cont c_;

public:
  template <class T> bool contains(const T &k) const;
};
} // namespace folly

namespace folly {
template <class Tr>
struct HeterogeneousAccessHash<std::basic_string_view<char, Tr>, void>
    : detail::TransparentRangeHash<char> {
  size_t operator()(std::basic_string_view<char, Tr>) const;
};
template <class Tr>
struct HeterogeneousAccessEqualTo<std::basic_string_view<char, Tr>, void>
    : detail::TransparentRangeEqualTo<char> {
  bool operator()(std::basic_string_view<char, Tr>,
                  std::basic_string_view<char, Tr>) const;
};
} // namespace folly

template struct folly::HeterogeneousAccessHash<std::string_view>;
template struct folly::HeterogeneousAccessEqualTo<std::string_view>;
template struct folly::HeterogeneousAccessHash<std::string>;
template struct folly::HeterogeneousAccessEqualTo<std::string>;
template struct folly::HeterogeneousAccessHash<folly::fbstring>;
template struct folly::HeterogeneousAccessEqualTo<folly::fbstring>;

void escape_vec(std::vector<int> &);

// 1. Positive: `F14BasicMap<ValueContainerPolicy<std::string, int, void, void,
//    void>>` looked up with `std::string_view` & `F14FastMap<folly::fbstring,
//    int>` looked up with `folly::StringPiece` preserve `v.empty() == true`!
// ON-LABEL: cir.func dso_local @_Z14pos_f14_strkey
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_f14_strkey(
    const folly::f14::detail::F14BasicMap<
        folly::f14::detail::ValueContainerPolicy<std::string, int, void, void,
                                                 void>> &m1,
    const folly::F14FastMap<folly::fbstring, int> &m2, std::string_view sv,
    folly::StringPiece sp) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m1.contains(sv);
  (void)m2.contains(sp);
  return v.empty();
}

// 2. Positive: `sorted_vector_map<std::string, int, std::less<>>` looked up
//    with `std::string_view` preserves `v.empty() == true`!
// ON-LABEL: cir.func dso_local @_Z13pos_sv_strkey
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_sv_strkey(
    const folly::sorted_vector_map<std::string, int, std::less<>> &m,
    std::string_view sv) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(sv);
  return v.empty();
}

// 3. Negative: proxy lookup arg (`StrProxy`) MUST clobber!
// ON-LABEL: cir.func dso_local @_Z13neg_f14_proxy
// ON: 5emptyEv
bool neg_f14_proxy(const folly::F14FastMap<std::string, int> &m,
                   const StrProxy &p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  return v.empty();
}

// 4. Negative: custom `MyHash` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z14neg_f14_myhash
// ON: 5emptyEv
bool neg_f14_myhash(const folly::F14FastMap<std::string, int, MyHash> &m,
                    const std::string &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// 5. Negative: custom `char_traits` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z14neg_f14_traits
// ON: 5emptyEv
bool neg_f14_traits(
    const folly::F14FastMap<std::basic_string<char, MyTraits>, int> &m,
    const std::basic_string<char, MyTraits> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// 6. Negative: user partial specialization of `HeterogeneousAccessHash` /
//    `HeterogeneousAccessEqualTo` inheriting `TransparentRange*<char>` but
//    declaring its own `operator()` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z20neg_f14_partial_ovrd
// ON: 5emptyEv
bool neg_f14_partial_ovrd(const folly::F14FastMap<std::string_view, int> &m,
                          std::string_view sv) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(sv);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z14pos_f14_strkey
// OFF: 5emptyEv

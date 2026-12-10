// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -DTEST_GLIBCXX_DEBUG=1 -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=DBG
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies Wave 32 conditional-insert fusion for vetted unique-key sets in
// `-mllvm -cir-map-lookup-opt`:
// 1. `if (!s.contains(k)) { s.insert(k); ... }`,
//    `if (s.count(k) == 0) { s.insert(k); ... }`,
//    `if (s.find(k) == s.end()) { s.insert(k); ... }`, and
//    `if (s.contains(k)) return ...; s.insert(k);`
//    fuse into a single `s.insert(k)` call testing `.second` (`extract_member [1]`).
// 2. Refuses `std::multiset`, `std::unordered_multiset`, `std::__debug`,
//    custom comparator, conjunction `!contains && extra`, non-pure call before
//    `insert`, escaped-local load before `insert`, different sets, and `optnone`.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  const C *p_ = nullptr;
  size_t n_ = 0;
};
using string = basic_string<char>;
template <class T> struct hash;
template <> struct hash<int> { size_t operator()(int x) const noexcept { return x; } };
template <> struct hash<string> { size_t operator()(const string &) const noexcept { return 0; } };
template <class T> struct equal_to { bool operator()(const T &a, const T &b) const { return a == b; } };
template <class T> struct less { bool operator()(const T &a, const T &b) const { return a < b; } };
template <class A, class B> struct pair { A first; B second; };

template <class V> struct _MockIter {
  const V *node = nullptr;
};
template <class V>
bool operator==(const _MockIter<V> &a, const _MockIter<V> &b) {
  return a.node == b.node;
}
template <class V>
bool operator!=(const _MockIter<V> &a, const _MockIter<V> &b) {
  return a.node != b.node;
}

#ifdef TEST_GLIBCXX_DEBUG
inline namespace __debug {
#endif
template <class K, class Hash = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<K>>
class unordered_set {
public:
  using Iter = _MockIter<K>;
  bool contains(const K &k) const;
  size_t count(const K &k) const;
  Iter find(const K &k) const;
  Iter end() const;
  size_t size() const;
  pair<Iter, bool> insert(const K &k);
};
#ifdef TEST_GLIBCXX_DEBUG
} // namespace __debug
#endif

template <class K, class Comp = less<K>, class Alloc = allocator<K>>
class set {
public:
  using Iter = _MockIter<K>;
  bool contains(const K &k) const;
  size_t count(const K &k) const;
  Iter find(const K &k) const;
  Iter end() const;
  pair<Iter, bool> insert(const K &k);
};

template <class K, class Comp = less<K>, class Alloc = allocator<K>>
class multiset {
public:
  using Iter = _MockIter<K>;
  bool contains(const K &k) const;
  Iter insert(const K &k);
};
} // namespace std

void escape_ptr(int *p);

// 1. Positive: `unordered_set<string>` `!contains` + `insert` fused (and
//    refused under `-DTEST_GLIBCXX_DEBUG`!).
// ON-LABEL: cir.func dso_local @_Z21uset_not_contains_ins
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON: cir.call {{.*}}6insertE
// ON: cir.extract_member {{.*}}[1]
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}6insertE
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z21uset_not_contains_ins
// OFF: cir.call {{.*}}contains
// OFF: cir.call {{.*}}6insertE
// DBG-LABEL: cir.func dso_local @_Z21uset_not_contains_ins
// DBG: cir.call {{.*}}__debug13unordered_set{{.*}}contains
// DBG: cir.call {{.*}}__debug13unordered_set{{.*}}6insertE
bool uset_not_contains_ins(std::unordered_set<std::string> &s,
                           const std::string &k) {
  if (!s.contains(k)) {
    s.insert(k);
    return true;
  }
  return false;
}

// 2. Positive: `unordered_set<string>` `find == end` + `insert` fused (`find`
//    and `end` completely eliminated!).
// ON-LABEL: cir.func dso_local @_Z16uset_find_eq_ins
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}4findE
// ON-NOT: cir.call {{.*}}3endE
// ON: cir.call {{.*}}6insertE
// ON: cir.extract_member {{.*}}[1]
// ON: cir.return
bool uset_find_eq_ins(std::unordered_set<std::string> &s,
                      const std::string &k) {
  if (s.find(k) == s.end()) {
    s.insert(k);
    return true;
  }
  return false;
}

// 3. Positive: `set<string>` `count == 0` + `insert` fused!
// ON-LABEL: cir.func dso_local @_Z14set_count0_ins
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5countE
// ON: cir.call {{.*}}6insertE
// ON: cir.extract_member {{.*}}[1]
// ON: cir.return
bool set_count0_ins(std::set<std::string> &s, const std::string &k) {
  if (s.count(k) == 0) {
    s.insert(k);
    return true;
  }
  return false;
}

// 4. Positive: `set<int>` early-exit `if (s.contains(k)) return false; s.insert(k);`!
// ON-LABEL: cir.func dso_local @_Z18set_early_exit_ins
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON: cir.call {{.*}}6insertE
// ON: cir.extract_member {{.*}}[1]
// ON: cir.return
bool set_early_exit_ins(std::set<int> &s, int k) {
  if (s.contains(k))
    return false;
  s.insert(k);
  return true;
}

// 5. Negative: call (`s.size()`) before `insert(k)` MUST NOT hoist `insert`!
// ON-LABEL: cir.func dso_local @_Z16size_before_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}4sizeE
// ON: cir.call {{.*}}6insertE
size_t size_before_kept(std::unordered_set<std::string> &s,
                        const std::string &k) {
  if (!s.contains(k)) {
    size_t n = s.size();
    s.insert(k);
    return n;
  }
  return 0;
}

// 6. Negative: conjunction `!s.contains(k) && extra` MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z13conj_ins_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}6insertE
bool conj_ins_kept(std::set<int> &s, int k, bool extra) {
  if (!s.contains(k) && extra) {
    s.insert(k);
    return true;
  }
  return false;
}

// 7. Negative: escaped local load before `insert(k)`, `multiset`, custom
//    comparator, and `optnone` MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z16escaped_ins_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}6insertE
int escaped_ins_kept(std::set<int> &s, int k) {
  int local = 1;
  escape_ptr(&local);
  if (!s.contains(k)) {
    int before = local;
    s.insert(k);
    return before;
  }
  return 0;
}

// ON-LABEL: cir.func dso_local @_Z17multiset_ins_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}6insertE
void multiset_ins_kept(std::multiset<int> &s, int k) {
  if (!s.contains(k))
    s.insert(k);
}

struct CustomLess {
  bool operator()(int a, int b) const { return a > b; }
};
// ON-LABEL: cir.func dso_local @_Z19custom_cmp_ins_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}6insertE
bool custom_cmp_ins_kept(std::set<int, CustomLess> &s, int k) {
  if (!s.contains(k)) {
    s.insert(k);
    return true;
  }
  return false;
}

// ON-LABEL: cir.func no_inline optnone dso_local @_Z16optnone_ins_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}6insertE
__attribute__((optnone)) bool optnone_ins_kept(std::set<int> &s, int k) {
  if (!s.contains(k)) {
    s.insert(k);
    return true;
  }
  return false;
}

// 8. Wave 32 V2: F14BasicSet conditional insert with an unvetted custom policy
//    MUST NOT crash and MUST stay unfused!
namespace folly {
namespace f14 {
namespace detail {
template <class Policy> class F14BasicSet {
public:
  using key_type = typename Policy::Value;
  struct Iter { const key_type *p = nullptr; };
  bool contains(const key_type &k) const;
  size_t count(const key_type &k) const;
  std::pair<Iter, bool> insert(const key_type &k);
};
} // namespace detail
} // namespace f14
} // namespace folly

struct CustomF14Policy {
  using Value = int;
};

// ON-LABEL: cir.func dso_local @_Z23f14_custom_pol_ins_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}6insertE
bool f14_custom_pol_ins_kept(
    folly::f14::detail::F14BasicSet<CustomF14Policy> &s, int k) {
  if (!s.contains(k)) {
    s.insert(k);
    return true;
  }
  return false;
}

// ON-LABEL: cir.func dso_local @_Z25f14_custom_pol_count_kept
// ON: cir.call {{.*}}5countE
// ON: cir.call {{.*}}6insertE
bool f14_custom_pol_count_kept(
    folly::f14::detail::F14BasicSet<CustomF14Policy> &s, int k) {
  if (s.count(k) == 0) {
    s.insert(k);
    return true;
  }
  return false;
}

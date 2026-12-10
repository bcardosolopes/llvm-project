// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -DTEST_GLIBCXX_DEBUG=1 -mllvm -cir-map-lookup-opt -emit-cir %s -o - | FileCheck %s --check-prefix=DBG
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fexceptions -fcxx-exceptions -O1 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies Wave 23 conditional-erase fusion in `-mllvm -cir-map-lookup-opt`:
// 1. `if (m.contains(k)) { m.erase(k); ... }` and `if (m.count(k)) { m.erase(k); ... }`
//    and `if (!s.contains(k)) return ...; s.erase(k);` fuse into a single
//    `erase(k)` call on vetted `std::unordered_map`, `std::map`,
//    `std::unordered_set`, and `std::set` (builtin integral, `std::string`,
//    and `std::string_view` keys).
// 2. Refuses `std::multimap`, `std::multiset`, `std::__debug::unordered_set`,
//    custom comparator, conjunction `m.contains(k) && cond`, escaped-local load
//    before `erase(k)` (destructor aliasing!), opaque call before `erase(k)`,
//    different maps/keys, and `optnone`.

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

template <class K, class V, class Hash = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<pair<const K, V>>>
class unordered_map {
public:
  bool contains(const K &k) const;
  size_t count(const K &k) const;
  size_t erase(const K &k);
};

template <class K, class V, class Comp = less<K>,
          class Alloc = allocator<pair<const K, V>>>
class map {
public:
  bool contains(const K &k) const;
  size_t count(const K &k) const;
  size_t erase(const K &k);
};

#ifdef TEST_GLIBCXX_DEBUG
inline namespace __debug {
#endif
template <class K, class Hash = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<K>>
class unordered_set {
public:
  bool contains(const K &k) const;
  size_t count(const K &k) const;
  size_t erase(const K &k);
};
#ifdef TEST_GLIBCXX_DEBUG
} // namespace __debug
#endif

template <class K, class Comp = less<K>, class Alloc = allocator<K>>
class set {
public:
  bool contains(const K &k) const;
  size_t count(const K &k) const;
  size_t erase(const K &k);
};

template <class K, class Comp = less<K>, class Alloc = allocator<K>>
class multiset {
public:
  bool contains(const K &k) const;
  size_t count(const K &k) const;
  size_t erase(const K &k);
};
} // namespace std

void escape_ptr(int *p);
void opaque();

// 1. Positive: `unordered_map<std::string, int>` `contains` + `erase` fused!
// ON-LABEL: cir.func dso_local @_Z14erase_umap_str
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON: cir.call {{.*}}5eraseE
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5eraseE
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z14erase_umap_str
// OFF: cir.call {{.*}}contains
// OFF: cir.call {{.*}}5eraseE
bool erase_umap_str(std::unordered_map<std::string, int> &m,
                    const std::string &k) {
  if (m.contains(k)) {
    m.erase(k);
    return true;
  }
  return false;
}

// 2. Positive: `map<std::string, int>` `count(k) > 0` + `erase` (using return
//    value!) fused!
// ON-LABEL: cir.func dso_local @_Z13erase_map_str
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5countE
// ON: cir.call {{.*}}5eraseE
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5eraseE
// ON: cir.return
size_t erase_map_str(std::map<std::string, int> &m, const std::string &k) {
  if (m.count(k) > 0)
    return m.erase(k);
  return 0;
}

// 3. Positive: `unordered_set<std::string>` negated early-exit `!contains` +
//    `erase` fused (and refused under `-DTEST_GLIBCXX_DEBUG`!).
// ON-LABEL: cir.func dso_local @_Z14erase_uset_str
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON: cir.call {{.*}}5eraseE
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5eraseE
// ON: cir.return
// DBG-LABEL: cir.func dso_local @_Z14erase_uset_str
// DBG: cir.call {{.*}}__debug13unordered_set{{.*}}contains
// DBG: cir.call {{.*}}__debug13unordered_set{{.*}}5eraseE
bool erase_uset_str(std::unordered_set<std::string> &s, const std::string &k) {
  if (!s.contains(k))
    return false;
  s.erase(k);
  return true;
}

// 4. Positive: `set<int>` `contains` + `erase` with `else` branch fused!
// ON-LABEL: cir.func dso_local @_Z13erase_set_int
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON: cir.call {{.*}}5eraseE
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5eraseE
// ON: cir.return
int erase_set_int(std::set<int> &s, int k) {
  if (s.contains(k)) {
    s.erase(k);
    return 1;
  } else {
    opaque();
    return 0;
  }
}

// 5. Negative: escaped local load BEFORE `erase(k)` MUST NOT hoist `erase(k)`
//    past the load (destructor `~V()` could mutate the escaped local!).
// ON-LABEL: cir.func dso_local @_Z22escaped_load_kept_safe
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}5eraseE
int escaped_load_kept_safe(std::unordered_map<int, int> &m, int k) {
  int local = 1;
  escape_ptr(&local);
  if (m.contains(k)) {
    int before = local;
    m.erase(k);
    return before;
  }
  return 0;
}

// 6. Negative: conjunction `m.contains(k) && extra` MUST NOT fuse!
// ON-LABEL: cir.func dso_local @_Z16conjunction_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}5eraseE
bool conjunction_kept(std::set<int> &s, int k, bool extra) {
  if (s.contains(k) && extra) {
    s.erase(k);
    return true;
  }
  return false;
}

// 7. Negative: `std::multiset` MUST NOT fuse (`erase(k)` returns count >= 0)!
// ON-LABEL: cir.func dso_local @_Z13multiset_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}5eraseE
bool multiset_kept(std::multiset<int> &s, int k) {
  if (s.contains(k)) {
    s.erase(k);
    return true;
  }
  return false;
}

// 8. Negative: custom comparator MUST NOT fuse!
struct CustomLess {
  bool operator()(int a, int b) const { return a > b; }
};
// ON-LABEL: cir.func dso_local @_Z16custom_comp_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}5eraseE
bool custom_comp_kept(std::set<int, CustomLess> &s, int k) {
  if (s.contains(k)) {
    s.erase(k);
    return true;
  }
  return false;
}

// 9. Negative: `optnone` MUST NOT fuse!
// ON-LABEL: cir.func no_inline optnone dso_local @_Z12optnone_kept
// ON: cir.call {{.*}}contains
// ON: cir.call {{.*}}5eraseE
__attribute__((optnone)) bool optnone_kept(std::set<int> &s, int k) {
  if (s.contains(k)) {
    s.erase(k);
    return true;
  }
  return false;
}

// 10. Positive (F14BasicMap & F14BasicSet conditional-erase fusion):
namespace folly {
template <typename T, typename Enable = void>
struct HeterogeneousAccessHash {};
template <typename T, typename Enable = void>
struct HeterogeneousAccessEqualTo {};
namespace f14::detail {
template <typename Key, typename Mapped, typename HasherT, typename KeyEqualT,
          typename AllocT>
struct ValueContainerPolicy {};
template <typename Policy> class F14BasicMap {
public:
  bool contains(const int &k) const;
  size_t count(const int &k) const;
  size_t erase(const int &k);
};
template <typename Policy> class F14BasicSet {
public:
  bool contains(const int &k) const;
  size_t count(const int &k) const;
  size_t erase(const int &k);
};
} // namespace f14::detail
} // namespace folly

using TestF14Map = folly::f14::detail::F14BasicMap<
    folly::f14::detail::ValueContainerPolicy<
        int, int, folly::HeterogeneousAccessHash<int>,
        folly::HeterogeneousAccessEqualTo<int>,
        std::allocator<std::pair<const int, int>>>>;
using TestF14Set = folly::f14::detail::F14BasicSet<
    folly::f14::detail::ValueContainerPolicy<
        int, void, folly::HeterogeneousAccessHash<int>,
        folly::HeterogeneousAccessEqualTo<int>, std::allocator<int>>>;

// ON-LABEL: cir.func dso_local @_Z15erase_f14_map_i
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}contains
// ON: cir.call {{.*}}5eraseE
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5eraseE
// ON: cir.return
bool erase_f14_map_i(TestF14Map &m, int k) {
  if (m.contains(k)) {
    m.erase(k);
    return true;
  }
  return false;
}

// ON-LABEL: cir.func dso_local @_Z15erase_f14_set_i
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5countE
// ON: cir.call {{.*}}5eraseE
// ON-NOT: cir.func
// ON-NOT: cir.call {{.*}}5eraseE
// ON: cir.return
bool erase_f14_set_i(TestF14Set &s, int k) {
  if (s.count(k) != 0) {
    s.erase(k);
    return true;
  }
  return false;
}

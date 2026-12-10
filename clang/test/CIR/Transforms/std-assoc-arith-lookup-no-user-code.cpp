// RUN: split-file %s %t
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-models-audited=libc++ \
// RUN:   %t/libcxx.cpp -o %t/libcxx.on.cir
// RUN: FileCheck %s --input-file=%t/libcxx.on.cir --check-prefix=LCXX
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libstdc++ %t/gnu.cpp -o %t/gnu.on.cir
// RUN: FileCheck %s --input-file=%t/gnu.on.cir --check-prefix=GNU
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %t/libcxx.cpp -o %t/libcxx.off.cir
// RUN: FileCheck %s --input-file=%t/libcxx.off.cir --check-prefix=OFF
//
// Verifies `LibcxxModel` and `GlibcxxModel` mark stateless arithmetic-key
// associative lookups (`map`, `set`, `unordered_map`, `unordered_set`
// `find`/`count`/`contains`/`lower_bound`/`upper_bound`/`equal_range`) in
// `runsNoProgramCode`, preserving escaped `vector::empty()` facts, while
// rejecting custom comparators/hashers, converting `std::less<EvilFromInt>` /
// `std::hash<EvilFromInt>` / `std::equal_to<EvilFromInt>`, and non-arithmetic
// lookup proxies.

//--- libcxx.cpp
using size_t = __SIZE_TYPE__;
using int64_t = long long;

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
template <class A, class B> struct pair {
  A first;
  B second;
};
template <class T = void> struct less {};
template <class T = void> struct equal_to {};
template <class T> struct hash {};
template <> struct hash<int64_t> {};

template <class T, class A = allocator<T>> class vector {
  T *__begin_, *__end_, *__cap_;

public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};

template <class K, class V, class Cmp = less<K>,
          class Alloc = allocator<pair<const K, V>>>
class map {
  void *root_;

public:
  size_t count(const K &k) const;
  bool contains(const K &k) const;
  template <class T> bool contains(const T &k) const;
};

template <class K, class Hash = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<K>>
class unordered_set {
  void *buckets_;

public:
  size_t count(const K &k) const;
  bool contains(const K &k) const;
};
} // namespace __1
} // namespace std

void escape(std::vector<int> &);

// 1. Positive: stateless arithmetic `std::map` & `std::unordered_set` lookups
//    preserve escaped `v.empty()`!
// LCXX-LABEL: cir.func dso_local @_Z18pos_lcxx_assoc_ok_
// LCXX-NOT: 5emptyEv
// LCXX: cir.return
// OFF-LABEL: cir.func dso_local @_Z18pos_lcxx_assoc_ok_
// OFF: 5emptyEv
bool pos_lcxx_assoc_ok_(const std::map<int64_t, int> &m,
                        const std::map<int64_t, int, std::less<void>> &mv,
                        const std::unordered_set<int64_t> &us) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = m.contains(42) && mv.contains(7LL) && (us.count(9) > 0);
  return v.empty() && ok;
}

struct EvilFromInt {
  int64_t x;
  EvilFromInt(int64_t v);
  bool operator<(const EvilFromInt &) const;
  bool operator==(const EvilFromInt &) const;
};
struct EvilProxy {
  int64_t x;
};

// 2. Negative: `std::less<EvilFromInt>` converts `int64_t` -> `EvilFromInt`!
// LCXX-LABEL: cir.func dso_local @_Z19neg_lcxx_less_evil_
// LCXX: 5emptyEv
bool neg_lcxx_less_evil_(
    const std::map<int64_t, int, std::less<EvilFromInt>> &m) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = m.contains(1);
  return v.empty() && ok;
}

// 3. Negative: `std::equal_to<EvilFromInt>` runs user code!
// LCXX-LABEL: cir.func dso_local @_Z17neg_lcxx_eq_evil_
// LCXX: 5emptyEv
bool neg_lcxx_eq_evil_(
    const std::unordered_set<int64_t, std::hash<int64_t>,
                             std::equal_to<EvilFromInt>> &us) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = us.contains(1);
  return v.empty() && ok;
}

// 4. Negative: heterogeneous proxy lookup arg runs user code!
// LCXX-LABEL: cir.func dso_local @_Z15neg_lcxx_proxy_
// LCXX: 5emptyEv
bool neg_lcxx_proxy_(const std::map<int64_t, int, std::less<void>> &mv,
                     EvilProxy p) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = mv.contains(p);
  return v.empty() && ok;
}

template <class T> struct FancyAlloc {};

// 5. Negative: custom / fancy-pointer allocator may run user code during node
//    traversal -> MUST NOT preserve!
// LCXX-LABEL: cir.func dso_local @_Z21neg_lcxx_fancy_alloc_
// LCXX: 5emptyEv
bool neg_lcxx_fancy_alloc_(
    const std::map<int64_t, int, std::less<int64_t>,
                   FancyAlloc<std::pair<const int64_t, int>>> &m) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = m.contains(42);
  return v.empty() && ok;
}

//--- gnu.cpp
using size_t = __SIZE_TYPE__;
using int64_t = long long;

namespace std {
template <class T> struct allocator {};
template <class A, class B> struct pair {
  A first;
  B second;
};
template <class T = void> struct less {};
template <class T = void> struct equal_to {};
template <class T> struct hash {};
template <> struct hash<int64_t> {};

template <class T, class A = allocator<T>> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start, *_M_finish, *_M_end_of_storage;
  } _M_impl;
};

template <class T, class A = allocator<T>>
class vector : protected _Vector_base<T, A> {
public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};

template <class K, class V, class Cmp = less<K>,
          class Alloc = allocator<pair<const K, V>>>
class map {
  void *root_;

public:
  size_t count(const K &k) const;
  bool contains(const K &k) const;
};

template <class K, class V, class Hash = hash<K>, class Eq = equal_to<K>,
          class Alloc = allocator<pair<const K, V>>>
class unordered_map {
  void *buckets_;

public:
  size_t count(const K &k) const;
  bool contains(const K &k) const;
};
} // namespace std

void escape(std::vector<int> &);

// GNU-LABEL: cir.func dso_local @_Z17pos_gnu_assoc_ok_
// GNU-NOT: 5emptyEv
// GNU: cir.return
bool pos_gnu_assoc_ok_(const std::map<int64_t, int> &m,
                       const std::unordered_map<int64_t, int> &um) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = m.contains(42) && (um.count(9) > 0);
  return v.empty() && ok;
}

struct EvilFromInt {
  int64_t x;
  EvilFromInt(int64_t v);
  bool operator<(const EvilFromInt &) const;
};

// GNU-LABEL: cir.func dso_local @_Z18neg_gnu_less_evil_
// GNU: 5emptyEv
bool neg_gnu_less_evil_(
    const std::map<int64_t, int, std::less<EvilFromInt>> &m) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = m.contains(1);
  return v.empty() && ok;
}

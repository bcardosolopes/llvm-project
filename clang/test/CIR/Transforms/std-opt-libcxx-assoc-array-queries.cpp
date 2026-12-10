// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android24 -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android24 -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `LibcxxModel`:
// 1. Associative/unordered containers (`std::__1::unordered_map`, `map`, etc.)
//    classify 0-arg `begin`/`end`/`size`/`empty` as non-mutating observers,
//    allowing `push_back` specialization on escaped `std::vector<int> &out`
//    across them (and across `std::array::operator[]` and non-trivial
//    `std::vector<std::string>::size()`/`empty()`).
// 2. `unordered_map::find(k)` (user Hasher/KeyEqual), bucket `begin(n)`, and
//    throwing `std::array::at(i)` stay conservative (`push_back` stays
//    unspecialized).
// 3. `std::array<std::shared_ptr<int>, 2>` `elementCost` classifies as
//    `NoUserCode` (recursively via `nestedCopy`), enabling `push_back`
//    specialization on escaped `std::vector<std::array<shared_ptr, 2>> &out`,
//    while `std::array<UserObj, 2>` stays `UserCode`.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};
template <class T> struct hash {};
template <class T> struct equal_to {};
template <class K, class V> struct pair { K first; V second; };

template <class T> class shared_ptr {
  T *p_;
  void *cb_;

public:
  shared_ptr() noexcept;
  shared_ptr(const shared_ptr &) noexcept;
  ~shared_ptr();
};

template <class T, size_t N> struct array {
  T __elems_[N];
  size_t size() const noexcept;
  bool empty() const noexcept;
  const T &operator[](size_t i) const noexcept;
  const T &at(size_t i) const;
};

template <class K, class V, class H = hash<K>, class E = equal_to<K>,
          class A = allocator<pair<const K, V>>>
class unordered_map {
  void *buckets_;
  size_t count_;

public:
  struct iterator { void *node; };
  unordered_map() noexcept;
  ~unordered_map();
  size_t size() const noexcept;
  bool empty() const noexcept;
  iterator begin() noexcept;
  iterator end() noexcept;
  iterator begin(size_t bucket) noexcept;
  iterator find(const K &k);
  void reserve(size_t n);
};

template <class T, class A = allocator<T>> class vector {
  T *__begin_, *__end_, *__cap_;
  void __push_back_slow_path(const T &x);

public:
  vector() noexcept;
  ~vector();
  size_t size() const noexcept;
  void clear() noexcept;
  void reserve(size_t n);
  void push_back(const T &x) {
    if (__end_ != __cap_) {
      *__end_ = x;
      ++__end_;
    } else {
      __push_back_slow_path(x);
    }
  }
};
} // namespace __1
} // namespace std

struct UserObj {
  int x;
  UserObj(const UserObj &);
  ~UserObj();
};

// 1. `unordered_map::begin()/end()/size()` and `array::operator[]` satisfy
//    `writesNoOutsideObject`, so `out.push_back` specializes (`.spec.`).
// CIR-LABEL: cir.func dso_local @_Z21pos_libcxx_assoc_loop
// CIR: 5beginEv
// CIR: 3endEv
// CIR: push_back
// CIR-SAME: .spec.
// CIR: cir.return
void pos_libcxx_assoc_loop(std::vector<int> &out,
                           std::unordered_map<int, int> &m,
                           const std::array<int, 4> &arr, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    auto b = m.begin();
    auto e = m.end();
    int v = static_cast<int>(m.size() + static_cast<size_t>(b.node != e.node)) +
            arr[0];
    out.push_back(v);
  }
}

// 2. Stateless arithmetic `unordered_map<int, int>::find(1)` runs no user code
//    -> `out.push_back(...)` specializes to `.spec.`!
// CIR-LABEL: cir.func dso_local @_Z21neg_libcxx_assoc_find
// CIR: 4findE
// CIR: .spec.
// CIR: cir.return
void neg_libcxx_assoc_find(std::vector<int> &out,
                           std::unordered_map<int, int> &m, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    auto it = m.find(1);
    out.push_back(it.node != nullptr ? 1 : 0);
  }
}

// 2b. NEGATIVE: custom Hasher on `unordered_map::find(1)` may run user code ->
//     no `.spec.`.
// CIR-LABEL: cir.func dso_local @_Z33neg_libcxx_assoc_custom_hash_find
// CIR: 4findE
// CIR-NOT: .spec.
// CIR: cir.return
struct CustomHash {
  size_t operator()(int x) const;
};
void neg_libcxx_assoc_custom_hash_find(
    std::vector<int> &out, std::unordered_map<int, int, CustomHash> &m,
    size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    auto it = m.find(1);
    out.push_back(it.node != nullptr ? 1 : 0);
  }
}

// 3. NEGATIVE: bucket `unordered_map::begin(size_t)` (1 arg) and throwing
//    `array::at(i)` stay conservative -> no `.spec.`.
// CIR-LABEL: cir.func dso_local @_Z23neg_libcxx_bucket_begin
// CIR: 5beginEm
// CIR-NOT: .spec.
// CIR: cir.return
void neg_libcxx_bucket_begin(std::vector<int> &out,
                             std::unordered_map<int, int> &m, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    auto it = m.begin(i);
    out.push_back(it.node != nullptr ? 1 : 0);
  }
}

// CIR-LABEL: cir.func dso_local @_Z19neg_libcxx_array_at
// CIR: 2atEm
// CIR-NOT: .spec.
// CIR: cir.return
void neg_libcxx_array_at(std::vector<int> &out, const std::array<int, 4> &arr,
                         size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(arr.at(i));
}

// 4. `std::array<std::shared_ptr<int>, 2>` has `ElementCost::NoUserCode`, so
//    escaped `out.push_back` specializes, while `std::array<UserObj, 2>` stays
//    unspecialized!
// CIR-LABEL: cir.func dso_local @_Z24pos_libcxx_array_sp_loop
// CIR: push_back
// CIR-SAME: .spec.
// CIR: cir.return
void pos_libcxx_array_sp_loop(
    std::vector<std::array<std::shared_ptr<int>, 2>> &out,
    const std::array<std::shared_ptr<int>, 2> *src, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(src[i]);
}

// CIR-LABEL: cir.func dso_local @_Z26neg_libcxx_array_user_loop
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_libcxx_array_user_loop(std::vector<std::array<UserObj, 2>> &out,
                                const std::array<UserObj, 2> *src, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(src[i]);
}

struct UserTag {};
template <class T> struct UserBox { T v; };

namespace std {
inline namespace __1 {
template <class T, size_t Extent = static_cast<size_t>(-1)> class span {
  T *data_;
  size_t size_;

public:
  size_t size() const noexcept;
};
template <class T> class span<T, static_cast<size_t>(-1)> {
  T *data_;
  size_t size_;

public:
  size_t size() const noexcept;
};
// Explicit and user partial specializations MUST be rejected by
// `classifyRecordDecl`!
template <> struct array<UserTag, 4> {
  int operator[](size_t i) const;
};
template <class T> struct array<UserBox<T>, 4> {
  int operator[](size_t i) const;
};
template <> class span<UserTag, static_cast<size_t>(-1)> {
public:
  size_t size() const;
};
} // namespace __1
} // namespace std

// 5. NEGATIVES: explicit `std::array<UserTag, 4>`, user partial
//    `std::array<UserBox<int>, 4>`, and explicit `std::span<UserTag>` MUST NOT
//    specialize `out.push_back`!
// CIR-LABEL: cir.func dso_local @_Z23neg_explicit_array_spec
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_explicit_array_spec(std::vector<int> &out,
                             const std::array<UserTag, 4> &a, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(a[0]);
}

// CIR-LABEL: cir.func dso_local @_Z22neg_partial_array_spec
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_partial_array_spec(std::vector<int> &out,
                            const std::array<UserBox<int>, 4> &a, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(a[0]);
}

// CIR-LABEL: cir.func dso_local @_Z22neg_explicit_span_spec
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_explicit_span_spec(std::vector<int> &out,
                            const std::span<UserTag> &s, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<int>(s.size()));
}

// OFF-LABEL: cir.func dso_local @_Z21pos_libcxx_assoc_loop
// OFF: cir.for
// OFF-NOT: .spec.
// OFF: cir.return

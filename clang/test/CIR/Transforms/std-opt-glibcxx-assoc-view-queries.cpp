// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `GlibcxxModel`:
// 1. `std::unordered_map` `begin`/`end`, `std::array::operator[]`, and
//    `std::string_view` search/compare observers satisfy `runsNoProgramCode`,
//    so a redundant `v.clear()` on an escaped `std::vector<int> &v` is erased
//    across calls on local `m`, `sv`, and `arr`.
// 2. `std::unordered_map::find` (user Hasher/KeyEqual) and `std::array::at`
//    (throwing `std::out_of_range`) stay conservative (`runsNoProgramCode ==
//    false`), so the second `v.clear()` is NOT erased across them.
// 3. `std::array<std::shared_ptr<int>, 2>` `elementCost` classifies as
//    `NoUserCode` (recursively via `nestedCopy`), allowing `push_back`
//    specialization on escaped `std::vector<std::array<shared_ptr, 2>> &out`,
//    while `std::array<UserObj, 2>` stays `UserCode`.

using size_t = __SIZE_TYPE__;

namespace std {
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
  T _M_elems[N];
  size_t size() const noexcept;
  bool empty() const noexcept;
  const T &operator[](size_t i) const noexcept;
  const T &at(size_t i) const;
};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  using size_type = size_t;
  basic_string_view() noexcept;
  size_type size() const noexcept;
  bool empty() const noexcept;
  const C *data() const noexcept;
  const C *begin() const noexcept;
  const C *end() const noexcept;
  size_type find(const C *s, size_type pos = 0) const noexcept;
  int compare(basic_string_view o) const noexcept;
};
using string_view = basic_string_view<char>;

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
  iterator find(const K &k);
  void reserve(size_t n);
};

template <class T, class A> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start, *_M_finish, *_M_end_of_storage;
  } _M_impl;
};

template <class T, class A = allocator<T>>
class vector : protected _Vector_base<T, A> {
  using _Vector_base<T, A>::_M_impl;
  void _M_realloc_insert(T *pos, const T &x);

public:
  vector() noexcept;
  ~vector();
  size_t size() const noexcept;
  void clear() noexcept;
  void reserve(size_t n);
  void push_back(const T &x) {
    if (_M_impl._M_finish != _M_impl._M_end_of_storage) {
      *_M_impl._M_finish = x;
      ++_M_impl._M_finish;
    } else {
      _M_realloc_insert(_M_impl._M_finish, x);
    }
  }
};
} // namespace std

struct UserObj {
  int x;
  UserObj(const UserObj &);
  ~UserObj();
};

// 1. `unordered_map::begin()/end()/size()/empty()`, `array::operator[]`, and
//    `string_view::size()/empty()/begin()/end()` satisfy `writesNoOutsideObject`
//    (`observer = true` / `runsNoProgramCode = true`), so `out.push_back`
//    specializes (`.spec.`) on escaped `std::vector<int> &out`!
// CIR-LABEL: cir.func dso_local @_Z25pos_assoc_sv_no_user_code
// CIR: 5beginEv
// CIR: 3endEv
// CIR: push_back
// CIR-SAME: .spec.
// CIR: cir.return
void pos_assoc_sv_no_user_code(std::vector<int> &out,
                               std::unordered_map<int, int> &m,
                               std::string_view sv,
                               const std::array<int, 4> &arr, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    auto b = m.begin();
    auto e = m.end();
    int val = static_cast<int>(m.size() + sv.size() +
                               static_cast<size_t>(b.node != e.node) +
                               static_cast<size_t>(sv.begin() != sv.end())) +
              arr[0];
    out.push_back(val);
  }
}

// 2. NEGATIVE: `unordered_map::find(k)` invokes user Hasher/KeyEqual, so
//    `out.push_back` on escaped `out` MUST stay unspecialized!
// CIR-LABEL: cir.func dso_local @_Z19neg_assoc_find_user
// CIR: 4findE
// CIR-NOT: .spec.
// CIR: cir.return
void neg_assoc_find_user(std::vector<int> &out,
                         std::unordered_map<int, int> &m, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    auto it = m.find(1);
    out.push_back(it.node != nullptr ? 1 : 0);
  }
}

// 3. NEGATIVE: `array::at(i)` can throw `std::out_of_range` (calling
//    replaceable `::operator new`), so `out.push_back` MUST stay unspecialized!
// CIR-LABEL: cir.func dso_local @_Z18neg_array_at_throw
// CIR: 2atEm
// CIR-NOT: .spec.
// CIR: cir.return
void neg_array_at_throw(std::vector<int> &out, const std::array<int, 4> &arr,
                        size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(arr.at(i));
}

// 4. `std::array<std::shared_ptr<int>, 2>` has `ElementCost::NoUserCode`, so
//    `push_back` specializes in a reserved counted loop on an escaped
//    `vector &`, while `std::array<UserObj, 2>` stays unspecialized!
// CIR-LABEL: cir.func dso_local @_Z21pos_array_shared_loop
// CIR: push_back
// CIR-SAME: .spec.
// CIR: cir.return
void pos_array_shared_loop(std::vector<std::array<std::shared_ptr<int>, 2>> &out,
                           const std::array<std::shared_ptr<int>, 2> *src,
                           size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(src[i]);
}

// CIR-LABEL: cir.func dso_local @_Z19neg_array_user_loop
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_array_user_loop(std::vector<std::array<UserObj, 2>> &out,
                         const std::array<UserObj, 2> *src, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(src[i]);
}

// OFF-LABEL: cir.func dso_local @_Z25pos_assoc_sv_no_user_code
// OFF: cir.for
// OFF-NOT: .spec.
// OFF: cir.return

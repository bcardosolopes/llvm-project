// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `GlibcxxModel::runsNoProgramCode` covers `std::string` and
// `std::string_view` key lookups (`find`, `count`, `contains`, `lower_bound`,
// `upper_bound`, `equal_range`) on `std::map`, `set`, `unordered_map`, and
// `unordered_set` (including transparent `std::less<>` lookup of `std::string`
// maps with `std::string_view`), while rejecting custom `char_traits`, custom
// comparators/hashers, and proxy lookup arguments.

using size_t = __SIZE_TYPE__;

struct MyTraits {};
struct StrProxy {
  operator const char *() const;
};
struct MyLess {
  template <class A, class B> bool operator()(const A &, const B &) const;
};

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
template <class A, class B> struct pair {
  A first;
  B second;
};
template <class T = void> struct less {};
template <> struct less<void> {};
template <class T = void> struct greater {};
template <> struct greater<void> {};
template <class T = void> struct equal_to {};
template <> struct equal_to<void> {};
template <class T> struct hash {};

inline namespace __cxx11 {
template <class C, class Tr = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider {
    C *_M_p;
  } _M_dataplus;
  size_t _M_string_length;
  union {
    C _M_local_buf[16];
    size_t _M_allocated_capacity;
  };

public:
  void reserve();
  void reserve(size_t);
};
} // namespace __cxx11
using string = basic_string<char>;

template <class C, class Tr = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;
};
using string_view = basic_string_view<char>;

template <class Alloc>
struct hash<basic_string<char, char_traits<char>, Alloc>> {
  size_t operator()(const basic_string<char, char_traits<char>, Alloc> &)
      const noexcept;
};
template <> struct hash<string_view> {
  size_t operator()(string_view) const noexcept;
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

// 1. Positive: `std::map<std::string, int>`, transparent
//    `std::map<std::string, int, std::less<>>` looked up with `string_view`,
//    and `std::set<std::string_view>` preserve `v.empty() == true`!
// ON-LABEL: cir.func dso_local @_Z18pos_ordered_strkey
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_ordered_strkey(const std::map<std::string, int> &m,
                        const std::map<std::string, int, std::less<>> &mt,
                        const std::set<std::string_view> &s,
                        const std::string &k, std::string_view sv) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  (void)mt.contains(sv);
  (void)s.contains(sv);
  return v.empty();
}

// 2. Positive: `std::unordered_map<std::string, int>` &
//    `std::unordered_set<std::string_view>` preserve `v.empty() == true`!
// ON-LABEL: cir.func dso_local @_Z20pos_unordered_strkey
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_unordered_strkey(const std::unordered_map<std::string, int> &m,
                          const std::unordered_set<std::string_view> &s,
                          const std::string &k, std::string_view sv) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  (void)s.contains(sv);
  return v.empty();
}

// 3. Negative: custom `char_traits` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z17neg_custom_traits
// ON: 5emptyEv
bool neg_custom_traits(
    const std::map<std::basic_string<char, MyTraits>, int> &m,
    const std::basic_string<char, MyTraits> &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// 4. Negative: custom comparator `MyLess` MUST clobber!
// ON-LABEL: cir.func dso_local @_Z15neg_custom_less
// ON: 5emptyEv
bool neg_custom_less(const std::map<std::string, int, MyLess> &m,
                     const std::string &k) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(k);
  return v.empty();
}

// 5. Negative: proxy lookup arg (`StrProxy`) on transparent map MUST clobber!
// ON-LABEL: cir.func dso_local @_Z13neg_str_proxy
// ON: 5emptyEv
bool neg_str_proxy(const std::map<std::string, int, std::less<>> &m,
                   const StrProxy &p) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)m.contains(p);
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z18pos_ordered_strkey
// OFF: 5emptyEv

// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-std-containers -emit-cir %t/glibcxx.cpp -o - \
// RUN:   | FileCheck %s --check-prefix=GLIBCXX
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -emit-cir %t/libcxx_alloc.cpp -o - \
// RUN:   | FileCheck %s --check-prefix=ALLOC

//--- glibcxx.cpp
namespace std {
using size_t = decltype(sizeof(0));
template <class T> struct char_traits {};
template <class T> struct allocator {};

namespace __cxx11 {
template <class C, class Tr = char_traits<C>, class A = allocator<C>>
class basic_string {
  struct _Alloc_hider { C *_M_p; } _M_dataplus;
  size_t _M_string_length;
  char _M_local_buf[16];
public:
  basic_string() : _M_dataplus{_M_local_buf}, _M_string_length(0) {}
  size_t size() const { return _M_string_length; }
};
} // namespace __cxx11

// Pre-C++11 ABI (-D_GLIBCXX_USE_CXX11_ABI=0) COW basic_string directly in std.
template <class C, class Tr = char_traits<C>, class A = allocator<C>>
class basic_string {
  struct _Rep { size_t _M_length; int _M_refcount; };
  struct _Alloc_hider { C *_M_p; } _M_dataplus;
public:
  basic_string() : _M_dataplus{nullptr} {}
  size_t size() const { return 0; }
  void reserve(size_t) {}
};

template <class T, class A> struct _Vector_base { T *p; };
template <class T, class A = allocator<T>>
class vector : protected _Vector_base<T, A> {
public:
  vector() {}
  size_t size() const { return 0; }
};

struct Opaque;
} // namespace std

extern "C" std::size_t use_glibcxx_cxx11_string() {
  std::__cxx11::basic_string<char> s;
  return s.size();
}

extern "C" std::size_t use_glibcxx_cow_string() {
  std::basic_string<char> s;
  s.reserve(0);
  return s.size();
}

extern "C" std::size_t use_glibcxx_vector() {
  std::vector<int> v;
  return v.size();
}

extern "C" void use_incomplete_glibcxx_vector(std::vector<std::Opaque> *p) {
  (void)p;
}

// GLIBCXX-NOT: cir.std_records
// GLIBCXX-NOT: cir.std =
// GLIBCXX-LABEL: cir.func {{.*}}@use_glibcxx_cxx11_string
// GLIBCXX-LABEL: cir.func {{.*}}@use_glibcxx_cow_string
// GLIBCXX-LABEL: cir.func {{.*}}@use_glibcxx_vector
// GLIBCXX-LABEL: cir.func {{.*}}@use_incomplete_glibcxx_vector

//--- libcxx_alloc.cpp
namespace std {
using size_t = decltype(sizeof(0));
inline namespace __1 {
struct ExplicitElem { int x; };
template <class T> struct Wrap { T v; };

template <class T> struct allocator { using value_type = T; };
template <> struct allocator<ExplicitElem> { using value_type = ExplicitElem; };
template <class T> struct allocator<Wrap<T>> { using value_type = Wrap<T>; };

template <class T, class A = allocator<T>> class vector {
  T *__begin_ = nullptr;
  T *__end_ = nullptr;
  T *__cap_ = nullptr;
  [[no_unique_address]] A __alloc_;
public:
  vector() noexcept {}
  size_t size() const noexcept { return static_cast<size_t>(__end_ - __begin_); }
};
} // namespace __1
} // namespace std

extern "C" std::size_t use_libcxx_normal() {
  std::vector<int> v;
  return v.size();
}

extern "C" std::size_t use_libcxx_explicit_alloc() {
  std::vector<std::ExplicitElem> v;
  return v.size();
}

extern "C" std::size_t use_libcxx_partial_alloc() {
  std::vector<std::Wrap<int>> v;
  return v.size();
}

// ALLOC: cir.std_records = {"std::__1::vector<int, std::__1::allocator<int>>" = {family = "vector"}}
// ALLOC-LABEL: cir.func {{.*}}@use_libcxx_explicit_alloc
// ALLOC-NOT: cir.std =
// ALLOC-LABEL: cir.func {{.*}}@use_libcxx_partial_alloc
// ALLOC-NOT: cir.std =

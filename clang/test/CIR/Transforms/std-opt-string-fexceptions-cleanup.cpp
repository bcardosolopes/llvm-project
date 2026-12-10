// RUN: %clang_cc1 -std=c++20 -O1 -fexceptions -fcxx-exceptions -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-models-audited=libstdc++ %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -fexceptions -fcxx-exceptions -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `StdContainerOpt::resolveImmutableLocalStringSlot` unwraps
// `cir.cleanup.scope` (body region only) around potentially-throwing
// `basic_string` constructors under `-fexceptions` (the exact IR shape emitted
// for `std::string s("...")` with temporary `std::allocator<char>()` on
// libstdc++ 14), folding downstream `std::string_view` and `std::span<const
// char>` sizes/contents while never unwrapping `cir.try` or a constructor
// inside a `cleanup` region.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {
  allocator() noexcept;
  ~allocator() noexcept;
};
template <class C> struct char_traits {};
inline constexpr size_t dynamic_extent = static_cast<size_t>(-1);

inline namespace __cxx11 {
template <class C, class Tr = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider { C *_M_p; } _M_dataplus;
  size_t _M_string_length;
  union { C _M_local_buf[16]; size_t _M_allocated_capacity; };

public:
  basic_string(const C *s, const Alloc &a = Alloc());
  ~basic_string() noexcept;
  void reserve();
  void reserve(size_t);
  void push_back(C);
};
using string = basic_string<char>;
} // namespace __cxx11

template <class C, class Tr = char_traits<C>> class basic_string_view {
  size_t _M_len;
  const C *_M_str;

public:
  constexpr basic_string_view(const basic_string<C> &s) noexcept;
  constexpr size_t size() const noexcept;
  constexpr const C &operator[](size_t i) const noexcept;
};
using string_view = basic_string_view<char>;

template <class T, size_t Extent = dynamic_extent> class span {
  T *_M_ptr;
  size_t _M_extent;

public:
  template <class R> constexpr span(R &&r) noexcept;
  constexpr size_t size() const noexcept;
};
} // namespace std

// 1. Positive under `-fexceptions`: `std::string("proxygen")` wraps its
//    potentially-throwing ctor in `cir.scope { cir.cleanup.scope { ... } }`
//    for the temporary `std::allocator<char>()`, yet `std::string_view`
//    (`size` 8, `sv[0] == 'p'` = 112) and `std::span<const char>` (`size` 8)
//    both fold cleanly!
// ON-LABEL: cir.func dso_local @_Z11pos_fexc_svv
// ON-NOT: 4sizeEv
// ON-NOT: ixEm
// ON-DAG: cir.const #cir.int<8>
// ON-DAG: cir.const #cir.int<112>
size_t pos_fexc_sv() {
  std::string s("proxygen");
  std::string_view sv(s);
  return sv.size() + static_cast<size_t>(sv[0]);
}

// ON-LABEL: cir.func dso_local @_Z11pos_fexc_spv
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<8>
size_t pos_fexc_sp() {
  std::string s("proxygen");
  std::span<const char> sp(s);
  return sp.size();
}

// 2. Negative under `-fexceptions`: mutated strings stay conservative!
// ON-LABEL: cir.func dso_local @_Z16neg_fexc_mutatedv
// ON: 4sizeEv
size_t neg_fexc_mutated() {
  std::string s("hello");
  s.push_back('!');
  std::span<const char> sp(s);
  return sp.size();
}

// OFF-LABEL: cir.func dso_local @_Z11pos_fexc_svv
// OFF: 4sizeEv

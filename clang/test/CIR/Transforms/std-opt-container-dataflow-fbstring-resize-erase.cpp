// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `ContainerDataFlow.cpp` improvements:
// 1. `CtorDefault` sets `f.contents = ""` even when `sso == 0`
//    (`folly::basic_fbstring`), so `fbstring s; s.push_back('a'); s == "a"`
//    folds without needing an explicit `clear()`.
// 2. `Resize(0)` sets `f.contents = ""` even when prior contents were unknown,
//    so `s.resize(0); s.push_back('z'); s == "z"` folds.
// 3. `Erase(pos[, cnt])` on unknown-contents strings with `pos <= size.lo`
//    computes exact `[max(pos, lo - cnt), max(pos, hi - cnt)]` `SizeInterval`
//    bounds (and `""` when `hi == 0`), while `pos > size.lo` stays conservative.
// 4. Self-swap `s.swap(s)` preserves all known facts instead of wiping them.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct __long {
    size_t __cap_, __size_;
    C *__data_;
  };
  struct __short {
    unsigned char __size_;
    C __data_[23];
  };
  union {
    __long __l;
    __short __s;
  };

public:
  static constexpr size_t npos = ~size_t(0);
  basic_string() noexcept;
  basic_string(const C *s);
  ~basic_string();
  size_t size() const noexcept;
  bool empty() const noexcept;
  void push_back(C c);
  void resize(size_t n);
  basic_string &erase(size_t pos = 0, size_t n = npos);
  void swap(basic_string &o) noexcept;
};
using string = basic_string<char>;

template <class C, class Traits, class Alloc>
bool operator==(const basic_string<C, Traits, Alloc> &a, const C *b) noexcept;
} // namespace __1
} // namespace std

namespace folly {
template <class C> class fbstring_core {};
template <class C, class Traits = std::char_traits<C>,
          class Alloc = std::allocator<C>, class Storage = fbstring_core<C>>
class basic_fbstring {
  Storage store_;

public:
  basic_fbstring() noexcept;
  basic_fbstring(const C *s);
  ~basic_fbstring();
  void push_back(C c);
};
using fbstring = basic_fbstring<char>;

template <class C, class Traits, class Alloc, class Storage>
bool operator==(const basic_fbstring<C, Traits, Alloc, Storage> &a,
                const C *b) noexcept;
} // namespace folly

extern std::string make_unknown_str();

// 1. Positive: `folly::fbstring` default ctor (`sso == 0`) tracks `contents == ""`
//    so `push_back('a')` + `== "a"` folds to `#true`!
// ON-LABEL: cir.func dso_local @_Z22fbstring_default_push_v()
// ON-NOT: @_ZN5follyeq
// ON: cir.const #true
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z22fbstring_default_push_v()
// OFF: cir.call @_ZN5follyeq
bool fbstring_default_push_() {
  folly::fbstring s;
  s.push_back('a');
  return s == "a";
}

// 2. Positive: `resize(0)` resets unknown contents to `""` so `push_back('z')`
//    + `== "z"` folds to `#true`!
// ON-LABEL: cir.func dso_local @_Z18resize_zero_resetsb(
// ON-NOT: @_ZNSt3__1eq
// ON: cir.const #true
// ON: cir.return
bool resize_zero_resets(bool c) {
  std::string s = c ? std::string("alpha") : std::string("beta");
  s.resize(0);
  s.push_back('z');
  return s == "z";
}

// 3. Positive: unknown-contents `SizeInterval` erase (`[5, 8]`, `erase(2, 3)` ->
//    `[2, 5]`, `erase(2)` -> exact `2`) folds `size() == 2` and `== "abcdef"`!
// ON-LABEL: cir.func dso_local @_Z19erase_interval_foldb(
// ON-NOT: 4sizeEv
// ON-NOT: @_ZNSt3__1eq
// ON: cir.return
size_t erase_interval_fold(bool c) {
  std::string s = c ? std::string("12345") : std::string("12345678");
  s.erase(2, 3); // size in [2, 5]
  bool never6 = (s == "abcdef");
  s.erase(2, std::string::npos); // exact size 2
  return s.size() + (never6 ? 10 : 0);
}

// 4. Positive: self-swap `s.swap(s)` keeps known contents `"abc"`!
// ON-LABEL: cir.func dso_local @_Z15self_swap_keepsv()
// ON-NOT: @_ZNSt3__1eq
// ON: cir.const #true
// ON: cir.return
bool self_swap_keeps() {
  std::string s("abc");
  s.swap(s);
  return s == "abc";
}

// 5. Negative: `erase(pos, 1)` when `pos > size.lo` (may throw!) stays
//    conservative and does NOT fold `s.size()`!
// ON-LABEL: cir.func dso_local @_Z20erase_may_throw_keptb(
// ON: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv
// ON: cir.return
size_t erase_may_throw_kept(bool c) {
  std::string s = c ? std::string("ab") : std::string("123456");
  s.erase(4, 1);
  return s.size();
}

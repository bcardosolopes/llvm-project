// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.opt.cir
// RUN: FileCheck --input-file=%t.opt.cir %s
//
// Regression test for `ContainerDataFlow` `isString` with `sso == 0`
// (`TierRule::None`, e.g. `folly::fbstring`):
// - `push_back('!')` / `operator+=('!')` must update `f.contents` (previously
//   gated on `if (sso)`, leaving stale `"hi"` so `s == "hi"` miscompiled to
//   `true`!);
// - `push_back(dynamic_c)` must reset `f.contents` (never leave stale `"hi"`);
// - `fbstring(4, 'a')` (`CtorFill`) populates `f.contents` so `s == "aaaa"`
//   folds to `true`.

using size_t = __SIZE_TYPE__;

namespace std {
template <class C> struct char_traits {};
template <class T> struct allocator {};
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
  basic_fbstring(size_t n, C c);
  ~basic_fbstring();
  void push_back(C c);
  basic_fbstring &operator+=(C c);
  size_t size() const noexcept;
};
using fbstring = basic_fbstring<char>;

template <class C, class Traits, class Alloc, class Storage>
bool operator==(const basic_fbstring<C, Traits, Alloc, Storage> &a,
                const C *b) noexcept;
} // namespace folly

// 1. Regression: `s("hi"); s.push_back('!');` -> `s == "hi"` MUST be `false`
//    and `s == "hi!"` MUST be `true`!
// CHECK-LABEL: cir.func dso_local @_Z21fbstring_push_const_cv()
// CHECK-NOT: @_ZN5follyeq
// CHECK: cir.const #false
// CHECK: cir.const #true
// CHECK: cir.return
bool fbstring_push_const_c() {
  folly::fbstring s("hi");
  s.push_back('!');
  bool old_eq = (s == "hi");
  bool new_eq = (s == "hi!");
  return !old_eq && new_eq;
}

// 2. Regression: `s("hi"); s += dynamic_c;` MUST reset `f.contents` so
//    `s == "hi!"` stays unfolded (never folds with stale `"hi"`!).
// CHECK-LABEL: cir.func dso_local @_Z24fbstring_append_dyn_charc(
// CHECK: cir.call @_ZN5follyeq
// CHECK: cir.return
bool fbstring_append_dyn_char(char c) {
  folly::fbstring s("hi");
  s += c;
  return s == "hi!";
}

// 3. `fbstring(4, 'a')` populates `f.contents` even with `sso == 0`, so
//    `s == "aaaa"` folds to `true`!
// CHECK-LABEL: cir.func dso_local @_Z18fbstring_ctor_fillv()
// CHECK-NOT: @_ZN5follyeq
// CHECK: cir.const #true
// CHECK: cir.return
bool fbstring_ctor_fill() {
  folly::fbstring s(4, 'a');
  return s == "aaaa";
}

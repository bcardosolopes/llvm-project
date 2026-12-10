// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libstdc++ %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

// cir-std-container-opt takes no fact from, and makes no rewrite in, a
// function whose control flow the regions do not describe. In nested() a
// case label sits inside the compound statement of an earlier case, as in
// Duff's device: the switch enters that case past the ops before it, so block
// order is not execution order. Its call keeps the original callee, while
// flat() still sends the constant view to a specialized copy.

namespace std {
using size_t = __SIZE_TYPE__;
template <class T> struct char_traits {};
template <class CharT, class Traits = char_traits<CharT>>
class basic_string_view {
  size_t _M_len;
  const CharT *_M_str;

public:
  constexpr basic_string_view(const CharT *s, size_t n) noexcept
      : _M_len(n), _M_str(s) {}
  size_t size() const noexcept;
};
using string_view = basic_string_view<char>;
} // namespace std

static constexpr char kBuf[] = "/api/v1/users";
static constexpr std::string_view kSv(kBuf, 13);

__attribute__((noinline)) static int len_nested(const std::string_view &v) {
  return (int)v.size();
}
__attribute__((noinline)) static int len_flat(const std::string_view &v) {
  return (int)v.size();
}

// CHECK-LABEL: cir.func {{.*}}@_Z6nestedi(
// CHECK-NOT: .spec.
// CHECK: cir.call @_ZL10len_nested{{[^.]*}}(
// CHECK-NOT: .spec.
// CHECK: cir.return
int nested(int k) {
  int r = 0;
  switch (k) {
  case 0: {
    r = 1;
  case 1:
    r += len_nested(kSv);
  }
  }
  return r;
}

// CHECK-LABEL: cir.func {{.*}}@_Z4flati(
// CHECK: cir.call @_ZL8len_flat{{.*}}.spec.
// CHECK: cir.return
int flat(int k) {
  int r = 0;
  switch (k) {
  case 0:
    r = 1;
    [[fallthrough]];
  case 1:
    r += len_flat(kSv);
  }
  return r;
}

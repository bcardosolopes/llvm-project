// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -I%S/../IncubatorTests/Inputs \
// RUN:   -fclangir -fclangir-idiom-recognizer -fclangir-lib-opt -emit-cir %s -o %t.64.cir
// RUN: FileCheck --input-file=%t.64.cir --check-prefix=X64 %s
// RUN: %clang_cc1 -std=c++20 -triple i686-unknown-linux-gnu -I%S/../IncubatorTests/Inputs \
// RUN:   -fclangir -fclangir-idiom-recognizer -fclangir-lib-opt -emit-cir %s -o %t.32.cir
// RUN: FileCheck --input-file=%t.32.cir --check-prefix=X32 %s
//
// Verifies soundness fixes in `LibOptPass`:
// - `std::find(a.begin(), b.end(), x)` on TWO DIFFERENT `std::array`s must NOT
//   fold the length to `a`'s static size (must compute `ptr_diff(b.end(),
//   a.begin())`);
// - `(int)strlen(s) < 300` (signed/narrowing cast before compare) must NOT
//   rewrite `strlen` into `memchr`;
// - `strlen(s) <= ~(size_t)0` and `strlen(s) > ~(size_t)0` must NOT overflow
//   on either 64-bit (`UINT64_MAX`) or 32-bit (`UINT32_MAX`);
// - Widening casts (`unsigned __int128` on 64-bit, `unsigned long long` on
//   32-bit) must NOT crash `APInt::getZExtValue()` or truncate widened bounds.

#include "std-cxx.h"
using size_t = __SIZE_TYPE__;
extern "C" size_t strlen(const char *);

// X64-LABEL: cir.func {{.*}}@_Z21find_different_arraysRSt5arrayIhLj4EES1_h
// X64-NOT: cir.const #cir.int<4> : !u64i
// X64: cir.ptr_diff
// X64: cir.libc.memchr
unsigned char *find_different_arrays(std::array<unsigned char, 4> &a,
                                     std::array<unsigned char, 4> &b,
                                     unsigned char v) {
  return std::find(a.begin(), b.end(), v);
}

// X64-LABEL: cir.func {{.*}}@_Z24strlen_narrow_signed_cmpPKc
// X64-NOT: cir.libc.memchr
// X64: cir.call @strlen
// X32-LABEL: cir.func {{.*}}@_Z24strlen_narrow_signed_cmpPKc
// X32-NOT: cir.libc.memchr
// X32: cir.call @strlen
bool strlen_narrow_signed_cmp(const char *s) {
  return static_cast<int>(strlen(s)) < 300;
}

// X64-LABEL: cir.func {{.*}}@_Z20strlen_sizemax_le_gtPKc
// X64-NOT: cir.libc.memchr
// X64: cir.call @strlen
// X64: cir.call @strlen
// X32-LABEL: cir.func {{.*}}@_Z20strlen_sizemax_le_gtPKc
// X32-NOT: cir.libc.memchr
// X32: cir.call @strlen
// X32: cir.call @strlen
bool strlen_sizemax_le_gt(const char *s) {
  return (strlen(s) <= ~static_cast<size_t>(0)) &&
         !(strlen(s) > ~static_cast<size_t>(0));
}

// X32-LABEL: cir.func {{.*}}@_Z20strlen_widen_u64_cmpPKc
// X32-NOT: cir.libc.memchr
// X32: cir.call @strlen
bool strlen_widen_u64_cmp(const char *s) {
  return static_cast<unsigned long long>(strlen(s)) < 0x100000002ULL;
}

#ifdef __SIZEOF_INT128__
// X64-LABEL: cir.func {{.*}}@_Z21strlen_widen_u128_cmpPKc
// X64-NOT: cir.libc.memchr
// X64: cir.call @strlen
bool strlen_widen_u128_cmp(const char *s) {
  constexpr unsigned __int128 k = static_cast<unsigned __int128>(1) << 70;
  return static_cast<unsigned __int128>(strlen(s)) < k;
}
#endif

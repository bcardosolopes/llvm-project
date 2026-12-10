// A fortified sprintf of a buffer at a loop's index, as in bionic: the
// wrapper takes the destination's object size as a pass_object_size
// argument and calls __vsprintf_chk. LLVM's pre-link lowers the object size
// at the call to -1 (unknown), link-time IPSCCP propagates it into the
// wrapper, and InstCombine calls vsprintf instead. cir-lower-objsize lowers
// the object size the same way; without it the call stays checked.

// RUN: %clang_cc1 -triple aarch64-none-linux-android28 -std=gnu++20 -Oz \
// RUN:   -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-lower-objsize -o %t.lowered.cir
// RUN: cir-translate %t.lowered.cir -cir-to-llvmir -o %t.ll
// RUN: opt -passes='lto<O2>' %t.ll -S -o - | FileCheck %s
// RUN: cir-translate %t.cir -cir-to-llvmir -o %t.unlowered.ll
// RUN: opt -passes='lto<O2>' %t.unlowered.ll -S -o - \
// RUN:   | FileCheck %s --check-prefix=UNLOWERED

typedef __builtin_va_list va_list;
extern "C" int __vsprintf_chk(char *, int, unsigned long, const char *,
                              va_list);
static inline __attribute__((overloadable)) int
sprintf(char *const __attribute__((pass_object_size(1))) dest,
        const char *format, ...) {
  va_list va;
  __builtin_va_start(va, format);
  int result = __builtin___vsprintf_chk(dest, 0, __builtin_object_size(dest, 1),
                                         format, va);
  __builtin_va_end(va);
  return result;
}

void consume(const char *);

void hexdigest(const unsigned char *digest) {
  char buf[33];
  for (int i = 0; i < 16; i++)
    sprintf(buf + i * 2, "%02x", digest[i]);
  buf[32] = 0;
  consume(buf);
}

// CHECK: call {{.*}}@vsprintf(
// CHECK-NOT: __vsprintf_chk(
// UNLOWERED: call {{.*}}@__vsprintf_chk(

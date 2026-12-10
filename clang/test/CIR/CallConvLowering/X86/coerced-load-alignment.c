// RUN: %clang_cc1 -triple i686-unknown-linux-android29 -fclangir -O2 \
// RUN:   -mllvm -cir-fix-coerced-alignment -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=I686
// RUN: %clang_cc1 -triple x86_64-unknown-linux-android29 -fclangir -O2 \
// RUN:   -mllvm -cir-fix-coerced-alignment -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=X64
// RUN: %clang_cc1 -triple i686-unknown-linux-android29 -O2 -emit-llvm %s \
// RUN:   -o - | FileCheck %s --check-prefix=I686
// RUN: %clang_cc1 -triple x86_64-unknown-linux-android29 -O2 -emit-llvm %s \
// RUN:   -o - | FileCheck %s --check-prefix=X64
//
// The fix is on by default.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-android29 -fclangir -O2 \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=X64
//
// With -cir-fix-coerced-alignment=false the loads claim what they did before.
// -cir-report-coerced-alignment says where the fix changes that, and changes
// nothing itself.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-android29 -fclangir -O2 \
// RUN:   -mllvm -cir-fix-coerced-alignment=false -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=X64-OFF
// RUN: %clang_cc1 -triple x86_64-unknown-linux-android29 -fclangir -O2 \
// RUN:   -mllvm -cir-fix-coerced-alignment=false \
// RUN:   -mllvm -cir-report-coerced-alignment -emit-llvm %s -o %t.ll \
// RUN:   2>&1 | FileCheck %s --check-prefix=REPORT
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=X64-OFF
// REPORT: CIRALIGN{{.}}align{{.}}aligned_pointer{{.}}loc({{.*}}){{.}}16{{.}}4{{.}}
// REPORT: CIRALIGN{{.}}align{{.}}char_record{{.}}loc({{.*}}){{.}}8{{.}}1{{.}}
//
// The loads CallConvLowering makes to pass a record by value claim the
// alignment of the record's own storage, as classic CodeGen's do. Neither
// the alignment of the local that holds the pointer to it, nor that of the
// array the pointer points into, says anything about it: an aligned(16)
// pointer local made the loads claim 16 bytes, and i686 loaded the record
// with movaps from a 4-aligned address.

struct Quad {
  int a, b, c, d;
};
int take_quad(struct Quad q);

int aligned_pointer(int i) {
  int buf[16] __attribute__((aligned(16)));
  for (int k = 0; k < 16; k++)
    buf[k] = k;
  struct Quad *p __attribute__((aligned(16))) = (struct Quad *)(buf + i);
  return take_quad(*p);
}
// I686-LABEL: @aligned_pointer(
// I686-NOT: load i32, ptr %{{.*}}, align 16
// I686-NOT: load i32, ptr %{{.*}}, align 8
// I686: call {{.*}}@take_quad(
// X64-LABEL: @aligned_pointer(
// X64: load i64, ptr %{{.*}}, align 4
// X64: load i64, ptr %{{.*}}, align 4
// X64: call {{.*}}@take_quad(
// X64-OFF-LABEL: @aligned_pointer(
// X64-OFF: load i64, ptr %{{.*}}, align 16
// X64-OFF: load i64, ptr %{{.*}}, align 8

// A one-byte record passed from behind a pointer: the load is one byte,
// aligned to 1, not to the pointer local's 8.
struct Char {
  char c;
};
int take_char(struct Char c);

int char_record(struct Char *p) { return take_char(*p); }
// X64-LABEL: @char_record(
// X64: load i8, ptr %{{.*}}, align 1
// X64: call {{.*}}@take_char(
// X64-OFF-LABEL: @char_record(
// X64-OFF: load i8, ptr %{{.*}}, align 8

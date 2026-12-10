// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -emit-llvm %s -o %t.ogcg.ll
// RUN: FileCheck --input-file=%t.ogcg.ll %s

// The address of a member of an element of an array with trailing zeros. With
// eight or more trailing zero elements the array constant is a packed record
// of its leading elements and a zero array, and its LLVM global has that type.
// The offset of the member inside the element must still be added.

struct P {
  char c;
  char a[3];
  long long l;
};
struct P h[9] = {{34}};
char *q = &h[3].a[1];
long long *r = &h[5].l;

// A union element: its member's offset is zero, but an array member's index
// still adds to the address.
union V {
  char c;
  char a[3];
  long long l;
};
union V v[9] = {{.c = 34}};
char *pv = &v[3].a[1];

// CHECK: @q = {{.*}}global ptr getelementptr (i8, ptr @h, i64 50)
// CHECK: @r = {{.*}}global ptr getelementptr (i8, ptr @h, i64 88)
// CHECK: @pv = {{.*}}global ptr getelementptr (i8, ptr @v, i64 25)

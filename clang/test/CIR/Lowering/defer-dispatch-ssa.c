// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c23 -fdefer-ts -fclangir -fclangir-mem2reg -O2 -disable-llvm-passes -emit-llvm %s -o - | FileCheck %s

// `_Defer` exits that carry SSA values past the shared cleanup call.

void g(void);
void sink(char *);
char gbuf[16];

// Two groups in one function. The outer group (`g`) computes `p` again
// before its exits and erases the original, which is the argument of the
// inner group's call (`sink`): the inner group takes the copy.
// CHECK-LABEL: define {{.*}} @two_groups(
// CHECK:         %[[P:.*]] = getelementptr inbounds nuw i8, ptr @gbuf
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @g()
// CHECK:       cleanup.dispatch{{[0-9]+}}:
// CHECK-NEXT:    call void @sink(ptr noundef %[[P]])
int two_groups(unsigned x) {
  static void *t[] = {&&join};
  char *p = gbuf;
  if (x == 12345u)
    goto *t[0];
  {
    _Defer g();
    if (x & 1)
      goto out1;
    p = gbuf + (x & 3);
    for (int i = 0; i < 2; i++) {
      _Defer sink(p);
      if (x & 2)
        break;
      if (x & 4)
        continue;
    }
    if (x & 8)
      goto out4;
  }
  return 0;
out1:
  return 1;
out4:
  return *p;
join:
  return *p + 1;
}

// An exit after an address-taken label that nothing reaches goes to `D`,
// which `skip` also reaches and which reads `v`, set in `skip`. Once the
// shared block reaches `D`, `v` must dominate it: it is computed again
// before the exits.
void *volatile keep;
// CHECK-LABEL: define {{.*}} @unreached_exit(
// CHECK:         %[[V:.*]] = mul nsw i32 %{{.*}}, 5
// CHECK-NEXT:    br i1
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @g()
int unreached_exit(int n) {
  int v = 0;
  keep = &&dead;
  {
    _Defer g();
    if (n & 1)
      goto out1;
    if (n & 2)
      goto out2;
    goto skip;
  dead:
    goto D;
  }
skip:
  v = n * 5;
D:
  return v;
out1:
  return 1;
out2:
  return 2;
}

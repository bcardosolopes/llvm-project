// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fclangir-mem2reg -O1 -debug-info-kind=limited -disable-llvm-passes -Wno-string-compare -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fclangir-mem2reg -O1 -disable-llvm-passes -Wno-string-compare -emit-llvm %s -o - | FileCheck %s --check-prefix=NODEBUG

// Only a debug record reads `v` after the exits. It keeps no exits apart,
// so the code is the same with and without -g: the exits share the call,
// and the record, which `v` no longer dominates, loses its value.

void cln(unsigned *);
int load(void);
void use(int);

// CHECK-LABEL: define {{.*}} @f(
// CHECK:         #dbg_value(i32 poison, ![[W:[0-9]+]],
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @cln(
// NODEBUG-LABEL: define {{.*}} @f(
// NODEBUG:       cleanup.dispatch:
// NODEBUG-NEXT:    call void @cln(
int f(unsigned x) {
  static void *t[] = {&&join};
  int v = 0, w = 0;
  if (x == 12345u)
    goto *t[0];
  {
    unsigned c __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    v = load();
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  use(1);
  return 1;
out2:
  w = v;
join:
  return 2;
}

// `v` is set on a path that does not pass the exits' common dominator, and
// only a debug record reads it where an exit can now go. It is not moved:
// the store in `before` still reads it, and a record it no longer dominates
// takes a copy of its chain of constants (the compare), or `poison`.
void g(void);
long gv;
void *volatile keep;
// CHECK-LABEL: define {{.*}} @set_elsewhere(
// CHECK:         %[[V:.*]] = icmp eq ptr @{{.*}}, @{{.*}}
// CHECK:         #dbg_value(i64 %[[E:[0-9]+]],
// CHECK-NEXT:    store i64 %[[E]], ptr @gv
// CHECK:         #dbg_value(i64 {{poison|%[0-9]+}},
// CHECK:       }
// NODEBUG-LABEL: define {{.*}} @set_elsewhere(
long set_elsewhere(int n) {
  keep = &&dead;
  long v = 0, w = 0;
  if (n & 4)
    goto before;
  {
    unsigned c __attribute__((cleanup(cln))) = n;
    if (n & 1)
      goto out1;
    if (n & 2)
      goto out2;
    goto skip;
  dead:
    goto D;
  }
skip:
  return -1;
before:
  v = ("abcdefgh" == "xyzxyzxy");
  gv = v;
D:
  w = v;
  return 7;
out1:
  return 1;
out2:
  return 2;
}

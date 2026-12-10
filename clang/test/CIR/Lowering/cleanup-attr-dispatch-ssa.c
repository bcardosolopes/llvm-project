// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fclangir-mem2reg -O2 -disable-llvm-passes -Wno-string-compare -emit-llvm %s -o - | FileCheck %s

// The early exits of a scope with a `cleanup` attribute that call the same
// cleanup share one `cleanup.dispatch` block, as in classic CodeGen. After
// ClangIR's mem2reg an exit can carry an SSA value to where it goes: in @f,
// `r = x * 3` is set after the first exit and read after `out2`, so sending
// the exits through one block as computed would leave a phi whose incoming
// value does not dominate its edge (LLVM's verifier: "Instruction does not
// dominate all uses!"). The rewrite computes such a value again in the exits'
// common dominator, here the block of the first exit's branch, and the
// exits share the call. A value it cannot compute again (a load, a call)
// keeps the exits apart.

void cln(unsigned *);
void use(int);
int load(void);

// CHECK-LABEL: define {{.*}} @f(
// CHECK:         %[[V:.*]] = mul i32 %{{.*}}, 3
// CHECK-NEXT:    br i1
// CHECK:         phi i32 [ %[[V]], %{{.*}} ], [ 0, %{{.*}} ]
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @cln(
// CHECK:       }
int f(unsigned x) {
  static void *targets[] = {&&join, &&join};
  int r = 0;
  if (x & 8)
    goto *targets[x & 1];
  {
    unsigned cv __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    r = x * 3;
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  use(1);
  return 1;
out2:
  use(2);
join:
  use(r);
  return 2;
}

// CHECK-LABEL: define {{.*}} @kept_apart(
// CHECK-NOT:     cleanup.dispatch
// CHECK:         %[[V:.*]] = call i32 @load()
// CHECK-NOT:     cleanup.dispatch
// CHECK:         phi i32 [ %[[V]], %{{.*}} ], [ 0, %{{.*}} ]
// CHECK-NOT:     cleanup.dispatch
// CHECK:       }
int kept_apart(unsigned x) {
  static void *targets[] = {&&join, &&join};
  int r = 0;
  if (x & 8)
    goto *targets[x & 1];
  {
    unsigned cv __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    r = load();
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  use(1);
  return 1;
out2:
  use(2);
join:
  use(r);
  return 2;
}

// Exits that carry no such value share the block.
// CHECK-LABEL: define {{.*}} @g(
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @cln(
// CHECK:         switch i32 %cleanup.dest
int g(unsigned x) {
  static void *targets[] = {&&out1, &&out1};
  if (x & 8)
    goto *targets[x & 1];
  {
    unsigned cv __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  use(1);
  return 1;
out2:
  use(2);
  return 2;
}

// A value the translation folds into a constant expression, `&buf[3]`: its
// copy before the exits folds into the same constant.
// CHECK-LABEL: define {{.*}} @h(
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @cln(
static char buf[8];
int h(unsigned x) {
  static void *t[] = {&&join};
  char *p = buf;
  if (x & 8)
    goto *t[0];
  {
    unsigned c __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    p = &buf[3];
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  return p[0];
out2:
  x++;
join:
  return p[0] + x;
}

// A value that an exit's block computes from constants and is read after the
// exits is computed again at the exits' common dominator, so the exits share
// the call: `(int)(long)&buf[1]` stays an instruction (LLVM IR has no `sext`
// constant expression), and the copy is in the block before the exits.
long take(long);
// CHECK-LABEL: define {{.*}} @sext_of_address(
// CHECK:         sext i32 ptrtoint (ptr getelementptr {{.*}}@buf{{.*}} to i32) to i64
// CHECK-NEXT:    br i1
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @cln(
// CHECK-LABEL: define {{.*}} @remainder_index(
long sext_of_address(unsigned x) {
  static void *t[] = {&&join};
  long v = 0;
  if (x & 8)
    goto *t[0];
  {
    unsigned c __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    v = (int)(long)&buf[1];
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  return 1;
out2:
  x++;
join:
  return take(v) + x;
}

// `&buf[37 % 16]` and `(long)&buf[1] + 5` fold into constants: the exits
// share the call.
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @cln(
long remainder_index(unsigned x) {
  static void *t[] = {&&join};
  const char *v = 0;
  if (x & 8)
    goto *t[0];
  {
    unsigned c __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    v = &buf[37 % 16];
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  return 1;
out2:
  x++;
join:
  return take((long)v) + x;
}

// CHECK-LABEL: define {{.*}} @address_plus_constant(
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @cln(
long address_plus_constant(unsigned x) {
  static void *t[] = {&&join};
  long v = 0;
  if (x & 8)
    goto *t[0];
  {
    unsigned c __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    v = (long)&buf[1] + 5;
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  return 1;
out2:
  x++;
join:
  return take(v) + x;
}

// String literals are `unnamed_addr`, so LLVM IR does not fold their
// equality: the compare is computed again before the exits.
// CHECK-LABEL: define {{.*}} @string_equality(
// CHECK:         icmp eq ptr @{{.*}}, @{{.*}}
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @cln(
long string_equality(unsigned x) {
  static void *t[] = {&&join};
  long v = 0;
  if (x & 8)
    goto *t[0];
  {
    unsigned c __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    v = ("abcdefgh" == "xyzxyzxy");
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  return 1;
out2:
  x++;
join:
  return take(v) + x;
}

// A freeze is not computed again: a copy and the original would be two
// choices of one nondeterministic value. The exits keep their own calls.
// CHECK-LABEL: define {{.*}} @frozen(
// CHECK-NOT:     cleanup.dispatch
// CHECK:         freeze i32
// CHECK-NOT:     freeze
// CHECK-NOT:     cleanup.dispatch
// CHECK:       }
int frozen(unsigned x) {
  static void *t[] = {&&join};
  int a = 0, gt = 0;
  if (x == 12345u)
    goto *t[0];
  {
    unsigned c __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    int n = __builtin_nondeterministic_value((int)x);
    a = n | 4;
    gt = n;
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  return 1;
out2:
join:
  return a - (gt | 4);
}

// A division by a non-zero constant cannot trap, so a remainder of a
// computed constant is computed again before the exits, as the translation
// folds it; a division by a value that may be zero keeps the exits apart.
// CHECK-LABEL: define {{.*}} @remainder_of_constant(
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @cln(
long remainder_of_constant(unsigned x) {
  static void *t[] = {&&join};
  unsigned long v = 0;
  if (x & 8)
    goto *t[0];
  {
    unsigned c __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    v = ((unsigned long)(unsigned char)(218u / 5u)) % 11u;
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  return 1;
out2:
  x++;
join:
  return take((long)v) + x;
}

// CHECK-LABEL: define {{.*}} @divide_by_value(
// CHECK-NOT:     cleanup.dispatch
// CHECK:         udiv i32 100, %
// CHECK-NOT:     cleanup.dispatch
// CHECK:       }
long divide_by_value(unsigned x) {
  static void *t[] = {&&join};
  unsigned v = 0;
  if (x & 8)
    goto *t[0];
  {
    unsigned c __attribute__((cleanup(cln))) = x;
    if (x & 1)
      goto out1;
    v = 100u / x;
    if (x & 2)
      goto out2;
  }
  return 0;
out1:
  return 1;
out2:
  x++;
join:
  return take((long)v) + x;
}

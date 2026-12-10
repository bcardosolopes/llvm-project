// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c23 -fdefer-ts -fclangir -O0 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c23 -fdefer-ts -fclangir -O2 -disable-llvm-passes -emit-llvm %s -o - | FileCheck %s

// An exit that the entry block does not reach, after a label whose address is
// taken, is still one of the shared cleanup's sites. The dominance check of
// the shared `cleanup.dispatch` block leaves such a site out instead of
// asking the dominator tree about it.

void *volatile keep;
void g(void);

// CHECK-LABEL: define {{.*}} @f(
// CHECK:       cleanup.dispatch:
// CHECK-NEXT:    call void @g()
void f(int n) {
  keep = &&dead;
  for (;;) {
    _Defer g();
    if (n)
      break;
    continue;
  dead:
    break;
  }
}

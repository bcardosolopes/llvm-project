// RUN: not %clang_cc1 -triple aarch64-none-linux-android21 -O0 -fclangir \
// RUN:   -emit-llvm %s -o /dev/null 2>&1 | FileCheck %s
// RUN: not %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -emit-llvm %s -o /dev/null 2>&1 | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -emit-llvm -DSUPPORTED %s -o - | FileCheck %s --check-prefix=OK

// FlattenCFG cannot lower yet a `continue` that ends a block in a switch
// body when a case of that switch is nested in a statement: the loop lowers
// it to a branch out of the switch region before the switch is flattened,
// and the greedy driver then erases the scope with the branch. The compile
// fails instead of dropping the `continue`.

void f0(void);
void f1(void);
void g(void);

#ifndef SUPPORTED
// CHECK-COUNT-3: error: ClangIR cannot yet lower this 'continue' in a switch body without dropping it
void block_continue(int v, int n) {
  for (int i = 0; i < n; ++i) {
    switch (v) {
      {
      case 0:
        f0();
      }
      {
        continue;
      }
    }
    g();
  }
}

// The same with the case in an `if`, and behind a dead `break` in a loop.
void if_case_continue(int v, int y, int n) {
  for (int i = 0; i < n; ++i) {
    switch (v) {
      if (y) {
      case 6:
        f0();
      }
      {
        continue;
      }
    }
    g();
  }
}

void loop_case_continue(int v, int n) {
  int c = 0;
  for (int i = 0; i < n; ++i) {
    switch (v) {
      break;
      for (c = 0; c < 2; ++c) {
      case 6:
        f0();
      }
      {
        continue;
      }
    }
    g();
  }
}
#else
// A `continue` that does not end the block, or a block that holds more, is
// lowered.
// OK-LABEL: define {{.*}} @if_continue(
// OK-LABEL: define {{.*}} @call_continue(
void if_continue(int v, int n) {
  for (int i = 0; i < n; ++i) {
    switch (v) {
      {
      case 0:
        f0();
      }
      {
        if (v == 0)
          continue;
      }
    }
    g();
  }
}

void call_continue(int v, int n) {
  for (int i = 0; i < n; ++i) {
    switch (v) {
      {
      case 0:
        f0();
      }
      {
        f1();
        continue;
      }
    }
    g();
  }
}
#endif

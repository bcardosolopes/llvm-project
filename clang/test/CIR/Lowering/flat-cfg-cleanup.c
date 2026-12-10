// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=OFF
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-llvm -mllvm -cir-lower-flat-cfg-cleanup %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-llvm -O2 -mllvm -cir-lower-flat-cfg-cleanup %s -o - | FileCheck %s --check-prefix=O2

// With -cir-lower-flat-cfg-cleanup the conversion starts by removing the
// blocks flattening leaves. Without it the lowering is unchanged.

void f(void);

// `do {} while (0)` is no loop, with or without the option, as in classic
// codegen.
void do_zero(void) {
  do { f(); } while (0);
}
// OFF-LABEL: define dso_local void @do_zero()
// OFF-NOT:     br i1 false
// OFF:         call void @f()
// OFF-NOT:     br i1 false
// OFF:         ret void
// ON-LABEL:  define dso_local void @do_zero()
// ON-NEXT:     call void @f()
// ON-NEXT:     ret void
// ON-NEXT:   }

// The inner if's continuation only branches on to the outer one's: with the
// option, both edges go straight to the outer continuation.
void nested_if(int a, int b) {
  if (a) {
    if (b)
      f();
  }
  f();
}
// OFF-LABEL: define dso_local void @nested_if(
// OFF:         br i1 %{{.*}}, label %{{.*}}, label %[[OUTER:.*]]
// OFF:         br i1 %{{.*}}, label %[[THEN:.*]], label %[[INNER:.*]]
// OFF:       [[THEN]]:
// OFF:         br label %[[INNER]]
// OFF:       [[INNER]]:
// OFF-NEXT:    br label %[[OUTER]]
// OFF:       [[OUTER]]:
// OFF-NEXT:    call void @f()

// ON-LABEL:  define dso_local void @nested_if(
// ON:          br i1 %{{.*}}, label %{{.*}}, label %[[JOIN:.*]]
// ON:          br i1 %{{.*}}, label %[[THEN:.*]], label %[[JOIN]]
// ON:        [[THEN]]:
// ON-NEXT:     call void @f()
// ON-NEXT:     br label %[[JOIN]]
// ON:        [[JOIN]]:
// ON-NEXT:     call void @f()
// ON-NEXT:     ret void

// Address-taken labels in code that no edge from the entry reaches: the
// blocks there do not obey dominance and stay as they are. Erasing some of
// them, or merging a loop header into its latch there, broke the conversion.
unsigned dead_computed_goto(unsigned p) {
  unsigned a = p, c = 0;
  if (1)
    goto out;
  {
    static void *t[] = {&&A, &&B};
  A:
    a += 1;
  B:
    a += 2;
    if (c++ < 2)
      goto *t[a & 1];
  }
out:
  return a;
}
// ON-LABEL: define dso_local i32 @dead_computed_goto(
// O2-LABEL: define {{.*}} @dead_computed_goto(

#define THIS_IP ({ __label__ here; here: (unsigned long)&&here; })
unsigned long dead_this_ip(unsigned long x) {
  if (0)
    return x + THIS_IP;
  return x;
}
// ON-LABEL: define dso_local i64 @dead_this_ip(
// O2-LABEL: define {{.*}} @dead_this_ip(

unsigned dead_label_loop(unsigned p) {
  if (0) {
    unsigned g = 0;
    while (1) {
      if (g++ >= 5u)
        break;
      static void *t[] = {&&L};
    L:
      p += 1;
    }
  }
  return p;
}
// ON-LABEL: define dso_local i32 @dead_label_loop(
// O2-LABEL: define {{.*}} @dead_label_loop(

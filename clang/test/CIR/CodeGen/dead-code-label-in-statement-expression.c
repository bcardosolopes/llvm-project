// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-llvm -O2 %s -o - | FileCheck %s --check-prefix=O2

// The `goto` skips a statement whose statement expression holds a label
// whose address is taken. FlattenCFG keeps the label's block and the blocks
// it reaches, so the dead join block of the `?:`, whose argument the
// addition uses, must stay too. FlattenCFG used to erase it and leave the
// addition without its operand.

unsigned f(unsigned p, unsigned v) {
  goto out;
  v = (p ? v : 3u) + ({ __label__ h; h: (unsigned)(unsigned long)&&h; });
out:
  return v;
}

// CHECK-LABEL: define dso_local i32 @f(
// CHECK:         %[[SEL:.*]] = phi i32
// CHECK:         store i32 ptrtoint (ptr blockaddress(@f, %{{.*}}) to i32)
// CHECK:         add i32 %[[SEL]],
// CHECK:         ret i32

// O2-LABEL: define {{.*}} i32 @f(i32 {{.*}}, i32 {{.*}} %{{.*}})
// O2-NEXT:     ret i32 %{{.*}}

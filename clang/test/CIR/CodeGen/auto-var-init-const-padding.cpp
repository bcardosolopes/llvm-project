// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -ftrivial-auto-var-init=zero -fclangir -emit-cir %s -o %t.zero.cir
// RUN: FileCheck --input-file=%t.zero.cir %s --check-prefix=CIR-ZERO
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -ftrivial-auto-var-init=zero -fclangir -emit-llvm %s -o %t.zero.ll
// RUN: FileCheck --input-file=%t.zero.ll %s --check-prefixes=LLVM,LLVM-ZERO
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -ftrivial-auto-var-init=zero -emit-llvm %s -o %t.zero.og.ll
// RUN: FileCheck --input-file=%t.zero.og.ll %s --check-prefixes=LLVM,LLVM-ZERO
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -ftrivial-auto-var-init=pattern -fclangir -emit-llvm %s -o %t.pattern.ll
// RUN: FileCheck --input-file=%t.pattern.ll %s --check-prefixes=LLVM,LLVM-PATTERN
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -ftrivial-auto-var-init=pattern -emit-llvm %s -o %t.pattern.og.ll
// RUN: FileCheck --input-file=%t.pattern.og.ll %s --check-prefixes=LLVM,LLVM-PATTERN
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir -emit-llvm %s -o %t.none.ll
// RUN: FileCheck --input-file=%t.none.ll %s --check-prefix=NONE

// With trivial auto-var-init, the padding of a local's constant initializer
// is initialized as in classic CodeGen: the padding members the constant
// emitter leaves undefined get zero, or the pattern, and record padding that
// no member covers becomes explicit zero bytes. Before, the constant global
// kept undefined padding, and an optimized copy of it could leave the stack's
// old bytes in place. Without auto-var-init the padding stays undefined, as in
// classic CodeGen, and a store after a memset(0) skips an undefined part, as
// classic CodeGen does, instead of storing undef over the zeros.

extern "C" void use(void *);

// The last byte is an explicit padding member.
struct R0 {
  unsigned f0 : 7;
  unsigned char f1[4];
  signed char f2[2];
};

extern "C" void explicit_padding() {
  R0 l = {3, {1, 2, 3, 4}, {5, 6}};
  use(&l);
}
// CIR-ZERO: cir.global {{.*}} @__const.explicit_padding.l = #cir.const_record<{#cir.int<3> : !u8i, {{.*}}, #cir.int<0> : !u8i}> : !rec_R0
// LLVM-ZERO-DAG: @__const.explicit_padding.l = {{.*}} { i8 3, [4 x i8] c"\01\02\03\04", [2 x i8] c"\05\06", i8 0 }
// LLVM-PATTERN-DAG: @__const.explicit_padding.l = {{.*}} { i8 3, [4 x i8] c"\01\02\03\04", [2 x i8] c"\05\06", i8 -86 }
// NONE-DAG: @__const.explicit_padding.l = {{.*}} { i8 3, [4 x i8] c"\01\02\03\04", [2 x i8] c"\05\06", i8 undef }

// The gap after `a` is implicit in the record type; it becomes zero bytes, in
// pattern mode too.
struct P {
  char a;
  int b;
};

extern "C" void implicit_padding() {
  P p = {1, 2};
  use(&p);
  P arr[2] = {{3, 4}};
  use(arr);
}
// LLVM-DAG: @__const.implicit_padding.p = {{.*}} { i8, [3 x i8], i32 } { i8 1, [3 x i8] zeroinitializer, i32 2 }
// LLVM-DAG: @__const.implicit_padding.arr = {{.*}} [2 x { i8, [3 x i8], i32 }] [{ i8, [3 x i8], i32 } { i8 3, [3 x i8] zeroinitializer, i32 4 }, { i8, [3 x i8], i32 } zeroinitializer]
// NONE-DAG: @__const.implicit_padding.p = {{.*}} %struct.P { i8 1, i32 2 }

// A union's padding member follows its storage member.
union U {
  unsigned f0 : 5;
};
struct S {
  unsigned f0 : 8;
  U f1;
  float f2;
  signed char f3;
  long long f4[4];
};

extern "C" void union_padding() {
  S l = {};
  use(&l);
}
// LLVM-LABEL: define {{.*}} @union_padding(
// LLVM:         call void @llvm.memset.p0.i64(ptr {{.*}}, i8 0, i64 48, i1 false)
// LLVM-PATTERN: store i8 -86, ptr %{{.*}}
// LLVM-PATTERN-COUNT-5: store i8 -86
// LLVM-PATTERN-NOT: store i8 -86
// LLVM:       ret void

// The byte after the bitfield's storage is padding the constant emitter
// leaves undefined. After the memset(0) it stays zero without auto-var-init
// and in zero mode, and gets the pattern in pattern mode.
struct T1 {
  char f0;
  unsigned char f1;
  signed char f2;
  unsigned f3 : 13;
  void *f4[1];
};
struct T {
  char f0;
  T1 f1;
  long long f2;
  float f3;
};

extern "C" void undef_after_memset() {
  T l = {};
  use(&l);
}
// LLVM-LABEL: define {{.*}} @undef_after_memset(
// LLVM:         call void @llvm.memset.p0.i64(ptr {{.*}}, i8 0, i64 40, i1 false)
// LLVM-ZERO-NOT: store
// LLVM-PATTERN: store i8 -86
// LLVM-PATTERN-NOT: store
// LLVM:         call void @use(
// NONE-LABEL: define {{.*}} @undef_after_memset(
// NONE:         call void @llvm.memset.p0.i64(ptr {{.*}}, i8 0, i64 40, i1 false)
// NONE-NOT:     store i8 undef
// NONE:         call void @use(

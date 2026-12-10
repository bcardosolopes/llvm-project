// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -O2 -fclangir -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -O0 -fclangir -emit-mlir=llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=MLIR

// Extracting or inserting a `bool` member of a lowered aggregate struct must
// truncate from / zero-extend to the `i8` aggregate element type rather than
// leaving a `builtin.unrealized_conversion_cast` between `i8` and `i1`.

struct WorkTileInfo {
  int m, n, l;
  bool valid;
};

struct Sched {
  int x;
  __attribute__((device)) WorkTileInfo get_work() const {
    return {x, x + 1, x + 2, true};
  }
  __attribute__((device)) WorkTileInfo init_work() const {
    return get_work();
  }
};

// CHECK-LABEL: define dso_local ptx_kernel void @_Z8test_kerP5SchedP12WorkTileInfo(
// CHECK: store i8 1, ptr
// MLIR-NOT: builtin.unrealized_conversion_cast
// MLIR: llvm.extractvalue {{.*}}[3] : !llvm.struct<"struct.WorkTileInfo", (i32, i32, i32, i8)>
// MLIR-NEXT: llvm.trunc {{.*}} : i8 to i1
__attribute__((global)) void test_ker(Sched *s, WorkTileInfo *out) {
  *out = s->init_work();
}

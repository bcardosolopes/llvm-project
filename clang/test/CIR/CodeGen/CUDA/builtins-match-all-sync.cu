// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_70 -target-feature +ptx60 -O1 -fclangir -emit-llvm \
// RUN:   %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_70 -target-feature +ptx60 -O1 -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefix=OGCG

// Verifies `__nvvm_match_all_sync_i32p` and `__nvvm_match_all_sync_i64p`
// lower to `{ i32, i1 } @llvm.nvvm.match.all.sync.i{32,64}p`, store the
// zero-extended predicate to `*pred`, and return the mask, matching classic
// CodeGen.

__attribute__((global)) void match_all_kernel(unsigned mask, int v32,
                                              long long v64, int *pred32,
                                              int *pred64, unsigned *out) {
  out[0] = __nvvm_match_all_sync_i32p(mask, v32, pred32);
  out[1] = __nvvm_match_all_sync_i64p(mask, v64, pred64);
}

// CHECK-LABEL: define{{.*}}@_Z16match_all_kerneljixPiS_Pj
// CHECK: %[[R32:[0-9a-zA-Z_.]+]] = tail call { i32, i1 } @llvm.nvvm.match.all.sync.i32p(i32 {{.*}}, i32
// CHECK-DAG: %[[M32:[0-9a-zA-Z_.]+]] = extractvalue { i32, i1 } %[[R32]], 0
// CHECK-DAG: %[[P32:[0-9a-zA-Z_.]+]] = extractvalue { i32, i1 } %[[R32]], 1
// CHECK: %[[Z32:[0-9a-zA-Z_.]+]] = zext i1 %[[P32]] to i32
// CHECK: store i32 %[[Z32]], ptr %{{.*}}
// CHECK: store i32 %[[M32]], ptr %{{.*}}
// CHECK: %[[R64:[0-9a-zA-Z_.]+]] = tail call { i32, i1 } @llvm.nvvm.match.all.sync.i64p(i32 {{.*}}, i64
// CHECK-DAG: %[[M64:[0-9a-zA-Z_.]+]] = extractvalue { i32, i1 } %[[R64]], 0
// CHECK-DAG: %[[P64:[0-9a-zA-Z_.]+]] = extractvalue { i32, i1 } %[[R64]], 1
// CHECK: %[[Z64:[0-9a-zA-Z_.]+]] = zext i1 %[[P64]] to i32
// CHECK: store i32 %[[Z64]], ptr %{{.*}}
// CHECK: store i32 %[[M64]], ptr %{{.*}}

// OGCG-LABEL: define{{.*}}@_Z16match_all_kerneljixPiS_Pj
// OGCG: call { i32, i1 } @llvm.nvvm.match.all.sync.i32p(i32 {{.*}}, i32
// OGCG: call { i32, i1 } @llvm.nvvm.match.all.sync.i64p(i32 {{.*}}, i64

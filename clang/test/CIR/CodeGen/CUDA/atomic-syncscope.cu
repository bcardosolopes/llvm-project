// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90a -target-feature +ptx87 -O1 -fclangir \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90a -target-feature +ptx87 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-translate --cir-to-llvmir %t.cir -o - | FileCheck %s

// Verifies NVPTXTargetLoweringInfo::getLLVMSyncScope lowers CIR sync scopes
// to valid LLVM NVPTX syncscope names (singlethread, block, cluster, device,
// and default system) instead of emitting invalid "workgroup" or "wavefront"
// names that trigger reportFatalUsageError in NVPTXISelDAGToDAG.

__attribute__((global)) void test_nvptx_syncscopes(int *p, int *out) {
  out[0] = __scoped_atomic_fetch_add(p, 1, __ATOMIC_RELAXED,
                                     __MEMORY_SCOPE_SINGLE);
  out[1] = __scoped_atomic_fetch_add(p, 1, __ATOMIC_RELAXED,
                                     __MEMORY_SCOPE_WRKGRP);
  out[2] = __scoped_atomic_fetch_add(p, 1, __ATOMIC_ACQ_REL,
                                     __MEMORY_SCOPE_DEVICE);
  out[3] = __scoped_atomic_fetch_add(p, 1, __ATOMIC_SEQ_CST,
                                     __MEMORY_SCOPE_SYSTEM);
  out[4] = __scoped_atomic_fetch_add(p, 1, __ATOMIC_ACQ_REL,
                                     __MEMORY_SCOPE_CLUSTR);
  out[5] = __scoped_atomic_fetch_add(p, 1, __ATOMIC_RELAXED,
                                     __MEMORY_SCOPE_WVFRNT);
}

// CHECK-LABEL: define{{.*}}void @_Z21test_nvptx_syncscopesPiS_(
// CHECK: atomicrmw add ptr %{{.*}}, i32 1 syncscope("singlethread") monotonic, align 4
// CHECK: atomicrmw add ptr %{{.*}}, i32 1 syncscope("block") monotonic, align 4
// CHECK: atomicrmw add ptr %{{.*}}, i32 1 syncscope("device") acq_rel, align 4
// CHECK: atomicrmw add ptr %{{.*}}, i32 1 seq_cst, align 4
// CHECK: atomicrmw add ptr %{{.*}}, i32 1 syncscope("cluster") acq_rel, align 4
// CHECK: atomicrmw add ptr %{{.*}}, i32 1 syncscope("block") monotonic, align 4
// CHECK-NOT: syncscope("workgroup")
// CHECK-NOT: syncscope("wavefront")

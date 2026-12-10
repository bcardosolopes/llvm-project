// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -target-feature +ptx80 -foffload-uniform-block \
// RUN:   -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
//
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -target-feature +ptx80 -foffload-uniform-block \
// RUN:   -fclangir -emit-llvm %s -o %t.cir.ll
// RUN: FileCheck --input-file=%t.cir.ll %s --check-prefix=LLVM
//
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -target-feature +ptx80 -foffload-uniform-block \
// RUN:   -emit-llvm %s -o %t.ogcg.ll
// RUN: FileCheck --input-file=%t.ogcg.ll %s --check-prefix=LLVM

struct Desc {
  const float *ptr;
  int n;
  float scale;
};

// CIR: #[[FNATTR:.*]] = #cir<extra({{{.*}}nvvm.maxntid = "256", nvvm.minctasm = "2",{{.*}}"uniform-work-group-size" = "true"{{.*}}})>
// CIR: cir.func no_inline{{.*}}@_Z3ker4DescPf({{.*}}) cc(ptx_kernel) extra(#[[FNATTR]]) attributes {cir.nvvm.grid_constant = array<i32: 0>}
// LLVM: define dso_local ptx_kernel void @_Z3ker4DescPf(ptr {{.*}}byval(%struct.Desc) align 8 {{.*}}"nvvm.grid_constant" %{{.*}}, ptr {{.*}}) #[[ATTR:[0-9]+]]
// LLVM: attributes #[[ATTR]] = { {{.*}}noinline{{.*}}"nvvm.maxntid"="256"{{.*}}"nvvm.minctasm"="2"{{.*}}"uniform-work-group-size"="true"{{.*}} }
__attribute__((global)) __attribute__((launch_bounds(256, 2))) void
ker(const __attribute__((grid_constant)) Desc d, float *out) {
  out[0] = d.ptr[0] * d.scale;
}

// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device -target-cpu sm_80 \
// RUN:   -target-feature +ptx70 -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device -target-cpu sm_80 \
// RUN:   -target-feature +ptx70 -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device -target-cpu sm_80 \
// RUN:   -target-feature +ptx70 -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=OGCG

// Function-local `__shared__` variables in CUDA cannot have user initializers,
// but they are definitions (not declarations) and must receive `#cir.undef` /
// LLVM `undef` initializers matching classic CodeGen (`CGDecl.cpp`). Without an
// initializer, templated kernels (`linkonce_odr` / public visibility) fail CIR
// module verification and non-template kernels emit external declarations.

struct TempStorage {
  int data[8];
};

template <int N> __attribute__((device)) int helper_shared(int i) {
  __attribute__((shared)) int buf[N];
  buf[i] = i;
  return buf[i];
}

template <int N> __attribute__((global)) void templated_kernel(int *out) {
  extern __attribute__((shared)) float dyn_smem[];
  __attribute__((shared)) TempStorage ts;
  ts.data[0] = helper_shared<N>(0);
  out[0] = ts.data[0] + static_cast<int>(dyn_smem[0]);
}

__attribute__((global)) void plain_kernel(int *out) {
  __attribute__((shared)) TempStorage ts;
  ts.data[0] = 7;
  out[0] = ts.data[0];
}

template __attribute__((global)) void templated_kernel<16>(int *);

// CIR-DAG: cir.global "private" {{.*}}internal dso_local lang_address_space(offload_local) @_ZZ12plain_kernelPiE2ts : !rec_TempStorage
// CIR-DAG: cir.global {{.*}}linkonce_odr comdat lang_address_space(offload_local) @_ZZ16templated_kernelILi16EEvPiE2ts = #cir.undef : !rec_TempStorage
// CIR-DAG: cir.global {{.*}}linkonce_odr comdat lang_address_space(offload_local) @_ZZ13helper_sharedILi16EEiiE3buf = #cir.undef : !cir.array<!s32i x 16>
// CIR-DAG: cir.global "private" {{.*}}external lang_address_space(offload_local) @dyn_smem : !cir.array<!cir.float x 0>

// LLVM-DAG: @_ZZ12plain_kernelPiE2ts = internal {{.*}}addrspace(3) global %struct.TempStorage undef
// LLVM-DAG: @_ZZ16templated_kernelILi16EEvPiE2ts = linkonce_odr {{.*}}addrspace(3) global %struct.TempStorage undef, comdat
// LLVM-DAG: @_ZZ13helper_sharedILi16EEiiE3buf = linkonce_odr {{.*}}addrspace(3) global [16 x i32] undef, comdat
// LLVM-DAG: @dyn_smem = external {{.*}}addrspace(3) global [0 x float]

// OGCG-DAG: @_ZZ12plain_kernelPiE2ts = internal {{.*}}addrspace(3) global %struct.TempStorage undef
// OGCG-DAG: @_ZZ16templated_kernelILi16EEvPiE2ts = linkonce_odr {{.*}}addrspace(3) global %struct.TempStorage undef, comdat
// OGCG-DAG: @_ZZ13helper_sharedILi16EEiiE3buf = linkonce_odr {{.*}}addrspace(3) global [16 x i32] undef, comdat
// OGCG-DAG: @dyn_smem = external {{.*}}addrspace(3) global [0 x float]

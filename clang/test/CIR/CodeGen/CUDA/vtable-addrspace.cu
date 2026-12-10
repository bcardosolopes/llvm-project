// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -fclangir -emit-llvm %s -o %t.cir.ll
// RUN: FileCheck --input-file=%t.cir.ll %s --check-prefix=LLVM
//
// RUN: %clang_cc1 -triple nvptx64-nvidia-cuda -fcuda-is-device \
// RUN:   -target-cpu sm_90 -emit-llvm %s -o %t.ogcg.ll
// RUN: FileCheck --input-file=%t.ogcg.ll %s --check-prefix=LLVM

// NVPTX's DataLayout has no non-zero default globals address space, so C++
// vtables live in generic address space 0 with generic function pointer
// entries (never addrspace(1) or addrspacecast of function pointers).

struct Base {
  __attribute__((device)) virtual float eval(float x) const = 0;
};

struct Derived final : Base {
  __attribute__((device)) float eval(float x) const override {
    return x + 1.0f;
  }
};

// LLVM: @_ZTV7Derived = linkonce_odr {{.*}}constant { [3 x ptr] } { [3 x ptr] [ptr null, ptr null, ptr @_ZNK7Derived4evalEf] }
// LLVM-NOT: @_ZTV7Derived = {{.*}}addrspace(1)
// LLVM-NOT: addrspacecast (ptr @_ZNK7Derived4evalEf to ptr addrspace(1))
__attribute__((global)) void ker(const float *in, float *out) {
  Derived d;
  const Base *b = &d;
  out[0] = b->eval(in[0]);
}

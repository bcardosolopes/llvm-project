// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++20 \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir -emit-llvm %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++20 \
// RUN:   -fexceptions -fcxx-exceptions -O2 -emit-llvm %s -o - | FileCheck %s

// A static-chain call passes the chain as an argument that the callee does
// not declare. The call's own type declares it next to the callee's
// parameters, and the callee's argument attributes move past it, as classic
// codegen gives. A call to a variadic callee used to keep the callee's type,
// so LLVM read the callee's parameter attributes by position and put
// `nonnull` on the chain: -O2 then folded the `c ? x : -1` below to `x`.

struct D { ~D(); };
struct Big { long a[4]; };
int g(int &r, ...);
int k(int &r, int x);
int gi(int n, ...);
Big gs(int &r, ...);
extern "C" int gimpl(int &r, ...) { return r; }
extern "C" int galias(int &r, ...) __attribute__((alias("gimpl")));

int hv(int &r, void *c) { return __builtin_call_with_static_chain(g(r, 1), c); }
// CHECK-LABEL: define {{.*}} @_Z2hvRiPv(
// CHECK: call noundef i32 (ptr, ptr, ...) @_Z1gRiz(ptr nest noundef %{{[^,]+}}, ptr noundef nonnull align 4 dereferenceable(4) %{{[^,]+}}, i32 noundef 1)

int hv0(int &r, void *c) { return __builtin_call_with_static_chain(g(r), c); }
// CHECK-LABEL: define {{.*}} @_Z3hv0RiPv(
// CHECK: call noundef i32 (ptr, ptr, ...) @_Z1gRiz(ptr nest noundef %{{[^,]+}}, ptr noundef nonnull align 4 dereferenceable(4) %{{[^)]+}})

int hk(int &r, void *c) { return __builtin_call_with_static_chain(k(r, 1), c); }
// CHECK-LABEL: define {{.*}} @_Z2hkRiPv(
// CHECK: call noundef i32 @_Z1kRii(ptr nest noundef %{{[^,]+}}, ptr noundef nonnull align 4 dereferenceable(4) %{{[^,]+}}, i32 noundef 1)

// The chain's type differs from the callee's first parameter's.
int hi(void *c) { return __builtin_call_with_static_chain(gi(1, 2), c); }
// CHECK-LABEL: define {{.*}} @_Z2hiPv(
// CHECK: call noundef i32 (ptr, i32, ...) @_Z2giiz(ptr nest noundef %{{[^,]+}}, i32 noundef 1, i32 noundef 2)

int inv(int &r, void *c) { D d; return __builtin_call_with_static_chain(g(r, 1), c); }
// CHECK-LABEL: define {{.*}} @_Z3invRiPv(
// CHECK: invoke noundef i32 (ptr, ptr, ...) @_Z1gRiz(ptr nest noundef %{{[^,]+}}, ptr noundef nonnull align 4 dereferenceable(4) %{{[^,]+}}, i32 noundef 1)

// The chain comes after the sret argument.
Big sret(int &r, void *c) { return __builtin_call_with_static_chain(gs(r, 1), c); }
// CHECK-LABEL: define {{.*}} @_Z4sretRiPv(
// CHECK: call void (ptr, ptr, ptr, ...) @_Z2gsRiz(ptr dead_on_unwind writable sret(%struct.Big) align 8 %{{[^,]+}}, ptr nest noundef %{{[^,]+}}, ptr noundef nonnull align 4 dereferenceable(4) %{{[^,]+}}, i32 noundef 1)

// A call through an alias is lowered as an indirect call.
int al(int &r, void *c) { return __builtin_call_with_static_chain(galias(r, 1), c); }
// CHECK-LABEL: define {{.*}} @_Z2alRiPv(
// CHECK: call i32 (ptr, ptr, ...) @galias(ptr nest noundef %{{[^,]+}}, ptr noundef nonnull align 4 dereferenceable(4) %{{[^,]+}}, i32 noundef 1)

int nul(int &r, void *c) {
  int x = __builtin_call_with_static_chain(g(r, 1), c);
  return c ? x : -1;
}
// CHECK-LABEL: define {{.*}} @_Z3nulRiPv(ptr noundef nonnull align 4 dereferenceable(4) %{{[^,]+}}, ptr noundef %{{[^)]+}})
// CHECK: icmp eq ptr %{{.*}}, null
// CHECK: select i1 %{{.*}}, i32 -1, i32 %{{.*}}

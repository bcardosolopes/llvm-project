// A call through a C1 constructor alias of C2 carries the attributes of each
// of its own arguments, as in classic, also when a coerced aggregate argument
// with no attributes sits between attributed ones. The constructor comes
// before the caller, so the alias is lowered before the call.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -mconstructor-aliases -emit-llvm %s -o - | FileCheck %s --check-prefix=A64
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -mconstructor-aliases -emit-llvm %s -o - | FileCheck %s --check-prefix=A64
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi24 -fclangir -mconstructor-aliases -emit-llvm %s -o - | FileCheck %s --check-prefix=A32
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi24 -mconstructor-aliases -emit-llvm %s -o - | FileCheck %s --check-prefix=A32

struct SR { void *a, *b; };
struct V { long x[3]; };
struct Node {
  Node(SR r, int n, const V &v);
  int k;
};
Node::Node(SR r, int n, const V &v) : k(n + (int)v.x[0] + (r.a != r.b)) {}
Node make(SR r, const V &v) { return Node(r, 7, v); }

// A64: call void @_ZN4NodeC1E2SRiRK1V(ptr noundef nonnull align 4 dereferenceable(4) %{{.*}}, [2 x ptr] %{{.*}}, i32 noundef 7, ptr noundef nonnull align 8 dereferenceable(24) %{{.*}})
// A32: call noundef ptr @_ZN4NodeC1E2SRiRK1V(ptr noundef nonnull align 4 dereferenceable(4) %{{.*}}, [2 x i32] %{{.*}}, i32 noundef 7, ptr noundef nonnull align 4 dereferenceable(12) %{{.*}})

// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-lowering-prepare %s \
// RUN:   -o %t.cir 2> %t.after.cir
// RUN: FileCheck --check-prefix=CIR --input-file=%t.after.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-llvm %s -o %t.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -emit-llvm %s \
// RUN:   -o %t.ogcg.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.ogcg.ll %s

// init_priority on a template static data member, an inline variable or a
// weak variable puts its initializer in the priority group's
// _GLOBAL__I_NNNNNN wrapper, with no COMDAT key, as classic CodeGen does: the
// init_priority check comes before the COMDAT-keyed entry of a vague-linkage
// variable. A template member without init_priority keeps its keyed entry.

extern "C" int external_value();
struct Obj {
  int v;
  Obj() : v(external_value()) {}
};
template <class T> struct S { static Obj m; };
template <class T> Obj S<T>::m __attribute__((init_priority(200)));
inline Obj inl __attribute__((init_priority(300)));
Obj plain __attribute__((init_priority(300)));
__attribute__((weak)) Obj weak_obj __attribute__((init_priority(250)));
template <class T> struct U { static Obj n; };
template <class T> Obj U<T>::n;
extern "C" __attribute__((used)) int use() {
  return S<int>::m.v + inl.v + plain.v + weak_obj.v + U<int>::n.v;
}

// CIR: cir.global_ctors = [#cir.global_ctor<"[[UINIT:__cxx_global_var_init[.0-9]*]]", 65535, "_ZN1UIiE1nE">, #cir.global_ctor<"_GLOBAL__I_000200", 200>, #cir.global_ctor<"_GLOBAL__I_000250", 250>, #cir.global_ctor<"_GLOBAL__I_000300", 300>]

// LLVM: @llvm.global_ctors = appending global {{.*}} [{ i32, ptr, ptr } { i32 65535, ptr @[[UFN:__cxx_global_var_init[.0-9]*]], ptr @_ZN1UIiE1nE }, { i32, ptr, ptr } { i32 200, ptr @_GLOBAL__I_000200, ptr null }, { i32, ptr, ptr } { i32 250, ptr @_GLOBAL__I_000250, ptr null }, { i32, ptr, ptr } { i32 300, ptr @_GLOBAL__I_000300, ptr null }
// LLVM: @llvm.used = appending global [1 x ptr] [ptr @_ZN1UIiE1nE]

// LLVM: define internal void @[[INL:__cxx_global_var_init]]() {{.*}}section ".text.startup" {
// LLVM: call void @_ZN3ObjC1Ev(ptr {{.*}}@inl)
// LLVM: define internal void @[[PLAIN:__cxx_global_var_init.1]]() {{.*}}section ".text.startup" {
// LLVM: call void @_ZN3ObjC1Ev(ptr {{.*}}@plain)
// LLVM: define internal void @[[WEAK:__cxx_global_var_init.2]]() {{.*}}section ".text.startup" {
// LLVM: call void @_ZN3ObjC1Ev(ptr {{.*}}@weak_obj)
// LLVM: define internal void @[[SM:__cxx_global_var_init.3]]() {{.*}}section ".text.startup" {
// LLVM: call void @_ZN3ObjC1Ev(ptr {{.*}}@_ZN1SIiE1mE)
// LLVM: define internal void @[[UFN]]() {{.*}}section ".text.startup" comdat($_ZN1UIiE1nE) {

// LLVM: define internal void @_GLOBAL__I_000200()
// LLVM-NOT: call
// LLVM: call void @[[SM]]()
// LLVM-NEXT: ret void
// LLVM: define internal void @_GLOBAL__I_000250()
// LLVM-NOT: call
// LLVM: call void @[[WEAK]]()
// LLVM-NEXT: ret void
// LLVM: define internal void @_GLOBAL__I_000300()
// LLVM-NOT: call
// LLVM: call void @[[INL]]()
// LLVM-NEXT: call void @[[PLAIN]]()
// LLVM-NEXT: ret void

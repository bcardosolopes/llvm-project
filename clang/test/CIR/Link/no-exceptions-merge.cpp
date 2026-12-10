// --merge-no-exceptions-inlines: an inline function that TUs built with and
// without C++ exceptions both define keeps one definition, the
// exception-enabled one, under its own name, whichever input comes first.
//
// Without the option the -fno-exceptions copy stays apart as
// <name>.cirlink.noexcept (no-exceptions-inlines.cpp), and profiles collected
// on a classic build, which name the function without the suffix, miss it: in one
// app the startup order missed 60 such functions in one library.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir -fclangir-fat-objects \
// RUN:     -O1 -c %t/eh.cpp -o %t/eh.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir -fclangir-fat-objects \
// RUN:     -O1 -fno-exceptions -c %t/noeh.cpp -o %t/noeh.o
//
// Without the option: two definitions, and each caller and each vtable uses
// the copy of its own mode. The -fno-exceptions TU comes first, so its vtable
// is the one kept.
// RUN: cir-link %t/noeh.o %t/eh.o --emit-llvm --emit-llvm-text -o %t/two.ll
// RUN: FileCheck --input-file=%t/two.ll %s --check-prefix=TWO
// TWO-DAG: @_ZTV1S = linkonce_odr hidden {{.*}}ptr @_ZN1S1vEv.cirlink.noexcept
// TWO-DAG: define {{.*}}void @_Z4failv() {{.*}}{
// TWO-DAG: define {{.*}}void @_Z4failv.cirlink.noexcept() {{.*}}{
// TWO-DAG: call void @_Z4failv()
// TWO-DAG: call void @_Z4failv.cirlink.noexcept()
//
// With it, in both input orders: one definition, which throws, and both callers
// and the vtable use it. A function only the -fno-exceptions TU defines takes
// its name back, as without the option, also when only a dropped copy called
// it.
// RUN: cir-link --merge-no-exceptions-inlines %t/noeh.o %t/eh.o --emit-llvm \
// RUN:     --emit-llvm-text -o %t/ne.ll
// RUN: cir-link --merge-no-exceptions-inlines %t/eh.o %t/noeh.o --emit-llvm \
// RUN:     --emit-llvm-text -o %t/en.ll
// RUN: FileCheck --input-file=%t/ne.ll %s --check-prefixes=ONE,ONE-NE \
// RUN:     --implicit-check-not=cirlink.noexcept --implicit-check-not='call void @abort'
// RUN: FileCheck --input-file=%t/en.ll %s --check-prefix=ONE \
// RUN:     --implicit-check-not=cirlink.noexcept --implicit-check-not='call void @abort'
// RUN: FileCheck --input-file=%t/ne.ll %s --check-prefix=CALLERS
// RUN: FileCheck --input-file=%t/en.ll %s --check-prefix=CALLERS
// ONE-NE-DAG: @_ZTV1S = linkonce_odr hidden {{.*}}ptr @_ZN1S1vEv
// ONE-DAG: define {{.*}}void @_Z4failv() {{.*}}{
// ONE-DAG: call void @__cxa_throw(
// ONE-DAG: define {{.*}}i32 @_Z9noeh_onlyv() {{.*}}{
// ONE-DAG: define {{.*}}void @_Z9noeh_notev() {{.*}}{
// CALLERS-DAG: define {{.*}}i32 @_Z9eh_calleri(
// CALLERS-DAG: define {{.*}}i32 @_Z11noeh_calleri(
// CALLERS-DAG: call void @_Z4failv()
// CALLERS-DAG: call void @_Z4failv()
//
// --warn-odr-divergence counts the copies the option dropped.
// RUN: cir-link --merge-no-exceptions-inlines --warn-odr-divergence \
// RUN:     %t/noeh.o %t/eh.o -o %t/ne.cir 2>&1 | FileCheck %s --check-prefix=COUNT
// COUNT: 3 -fno-exceptions copies merged, 0 -fno-exceptions copies kept apart
//
// A copy stays apart when the exception-enabled definition is not hidden, so
// that no call to the copy becomes preemptible.
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir -fclangir-fat-objects \
// RUN:     -O1 -c %t/vis_eh.cpp -o %t/vis_eh.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir -fclangir-fat-objects \
// RUN:     -O1 -fno-exceptions -c %t/vis_noeh.cpp -o %t/vis_noeh.o
// RUN: cir-link --merge-no-exceptions-inlines --warn-odr-divergence \
// RUN:     %t/vis_noeh.o %t/vis_eh.o --emit-llvm --emit-llvm-text -o %t/vis.ll \
// RUN:     2>&1 | FileCheck %s --check-prefix=VIS-COUNT
// RUN: FileCheck --input-file=%t/vis.ll %s --check-prefix=VIS
// VIS-COUNT: 0 -fno-exceptions copies merged, 1 -fno-exceptions copies kept apart
// VIS-DAG: define linkonce_odr dso_local {{.*}}i32 @_Z3visv() {{.*}}{
// VIS-DAG: define linkonce_odr hidden {{.*}}i32 @_Z3visv.cirlink.noexcept() {{.*}}{

//--- fail.h
#if !__cpp_exceptions
[[gnu::visibility("hidden"), gnu::noinline]] inline void noeh_note() {}
#endif
[[gnu::visibility("hidden"), gnu::noinline]] inline void fail() {
#if __cpp_exceptions
  throw 1;
#else
  noeh_note();
  __builtin_abort();
#endif
}
struct [[gnu::visibility("hidden")]] S {
  virtual int v() { return 1; }
};

//--- eh.cpp
#include "fail.h"
int eh_caller(int x) {
  if (x)
    fail();
  return 0;
}
S *make_eh() { return new S; }

//--- noeh.cpp
#include "fail.h"
[[gnu::visibility("hidden"), gnu::noinline]] inline int noeh_only() {
  return 7;
}
int noeh_caller(int x) {
  if (x)
    fail();
  return noeh_only();
}
S *make_noeh() { return new S; }

//--- vis.h
#if __cpp_exceptions
#define VIS "default"
#else
#define VIS "hidden"
#endif
[[gnu::visibility(VIS), gnu::noinline]] inline int vis() { return 3; }

//--- vis_eh.cpp
#include "vis.h"
int vis_eh() { return vis(); }

//--- vis_noeh.cpp
#include "vis.h"
int vis_noeh() { return vis(); }

// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-list=%t/skip.list -fclangir -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=SKIP
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-list=%t/skip.list -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=SKIP
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-list=%t/forbid.list -fclangir -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=FORBID
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-list=%t/forbid.list -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=FORBID
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-list=%t/names.list -fclangir -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=NAMES
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-list=%t/names.list -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=NAMES
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-function-groups=3 -fprofile-selected-function-group=2 -fclangir -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=GROUPS
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-function-groups=3 -fprofile-selected-function-group=2 -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=GROUPS
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-list=%t/names.list -fclangir -mllvm -cir-ast-free-lowering-prepare -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=NAMES
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-function-groups=3 -fprofile-selected-function-group=2 -fclangir -mllvm -cir-ast-free-lowering-prepare -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=GROUPS
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-list=%t/other.list -fclangir -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=NONE --implicit-check-not=skipprofile --implicit-check-not=noprofile
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-list=%t/skip.list -fclangir -emit-llvm %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=NONE --implicit-check-not=skipprofile --implicit-check-not=noprofile
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fprofile-instrument=llvm -fprofile-list=%t/skip.list -fclangir -emit-cir %t/main.cpp -o - | FileCheck %t/main.cpp --check-prefix=CIR --implicit-check-not=cir.generated_func_profile
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++20 -fprofile-instrument=llvm -fprofile-list=%t/gen.list -fclangir -emit-llvm %t/gen.cpp -o - | FileCheck %t/gen.cpp --check-prefix=GEN
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++20 -fprofile-instrument=llvm -fprofile-list=%t/gen.list -emit-llvm %t/gen.cpp -o - | FileCheck %t/gen.cpp --check-prefix=GEN

// The functions LoweringPrepare creates for global initializers and
// cleanups take the -fprofile-list decision OGCG gives them: a function rule
// for _GLOBAL__sub_I_ or __tls_init, else the main file's rule, else the
// default, and then the function group; also when LoweringPrepare runs
// without the ASTContext.

//--- skip.list
[llvm]
source:*main.cpp=skip

//--- forbid.list
[llvm]
source:*main.cpp=forbid

//--- names.list
[llvm]
function:_GLOBAL__sub_I_*=forbid
function:__tls_init=forbid
default:skip

//--- other.list
[llvm]
source:*other.cpp=skip

//--- main.cpp
struct S {
  S();
  ~S();
};
S s1;
S arr[2];
thread_local S tls;
int f();
int g = f();
S *use() { return &tls; }

// The helpers share one attribute group in both pipelines.
// SKIP-DAG: define internal void @__cxx_global_var_init() [[A:#[0-9]+]]
// SKIP-DAG: define internal void @__cxx_global_var_init.1() [[A]]
// SKIP-DAG: define internal void @__cxx_global_array_dtor(ptr {{.*}}) [[A]]
// SKIP-DAG: define internal void @_GLOBAL__sub_I_main.cpp() [[A]]
// SKIP-DAG: define internal void @__tls_init() [[A]]
// SKIP: attributes [[A]] = {{{.*}} skipprofile

// FORBID-DAG: define internal void @__cxx_global_var_init() [[A:#[0-9]+]]
// FORBID-DAG: define internal void @__cxx_global_var_init.1() [[A]]
// FORBID-DAG: define internal void @__cxx_global_array_dtor(ptr {{.*}}) [[A]]
// FORBID-DAG: define internal void @_GLOBAL__sub_I_main.cpp() [[A]]
// FORBID-DAG: define internal void @__tls_init() [[A]]
// FORBID: attributes [[A]] = {{{.*}} noprofile

// NAMES-DAG: define internal void @__cxx_global_var_init() [[S:#[0-9]+]]
// NAMES-DAG: define internal void @__cxx_global_array_dtor(ptr {{.*}}) [[S]]
// NAMES-DAG: define internal void @__tls_init() [[F:#[0-9]+]]
// NAMES-DAG: define internal void @_GLOBAL__sub_I_main.cpp() [[F]]
// NAMES-DAG: attributes [[S]] = {{{.*}} skipprofile
// NAMES-DAG: attributes [[F]] = {{{.*}} noprofile

// The name decides the group: crc32 modulo 3 is 0 for
// __cxx_global_var_init and __cxx_global_var_init.2, and 2 for the others.
// GROUPS-DAG: define internal void @__cxx_global_var_init() [[S:#[0-9]+]]
// GROUPS-DAG: define internal void @__cxx_global_var_init.2() [[S]]
// GROUPS-DAG: define internal void @__cxx_global_var_init.1() [[N:#[0-9]+]]
// GROUPS-DAG: define internal void @__cxx_global_array_dtor(ptr {{.*}}) [[N]]
// GROUPS-DAG: define internal void @_GLOBAL__sub_I_main.cpp() [[N]]
// GROUPS-DAG: define internal void @__tls_init() [[N]]
// GROUPS-DAG: attributes [[S]] = {{{.*}} skipprofile
// GROUPS-DAG: attributes [[N]] = { noinline nounwind "no-trapping-math"="true" "stack-protector-buffer-size"="8" }

// NONE: define internal void @_GLOBAL__sub_I_main.cpp()

// CIR: #[[A:fn_attr[0-9]*]] = #cir<extra({{.*}}skipprofile
// CIR: cir.func {{.*}}@__cxx_global_var_init() {{.*}}extra(#[[A]])

//--- gen.list
[llvm]
source:*gen.cpp=skip

//--- gen.cpp
// Functions CIRGen generates without a declaration take the decision too:
// array destroy helpers of a static local and of a lifetime-extended
// temporary, coroutine await_suspend wrappers, captured statements and
// os_log helpers.
namespace std {
template <typename R, typename... Args> struct coroutine_traits {
  using promise_type = typename R::promise_type;
};
template <typename P = void> struct coroutine_handle {
  static coroutine_handle from_address(void *a) noexcept {
    coroutine_handle h;
    h.p = a;
    return h;
  }
  void *address() const noexcept { return p; }
  void *p = nullptr;
};
template <> struct coroutine_handle<void> {
  static coroutine_handle from_address(void *a) noexcept {
    coroutine_handle h;
    h.p = a;
    return h;
  }
  template <typename P>
  coroutine_handle(coroutine_handle<P> o) noexcept : p(o.address()) {}
  coroutine_handle() = default;
  void *address() const noexcept { return p; }
  void *p = nullptr;
};
} // namespace std
struct suspend_always {
  bool await_ready() noexcept { return false; }
  void await_suspend(std::coroutine_handle<>) noexcept {}
  void await_resume() noexcept {}
};
struct task {
  struct promise_type {
    task get_return_object() { return {}; }
    suspend_always initial_suspend() noexcept { return {}; }
    suspend_always final_suspend() noexcept { return {}; }
    void return_void() {}
    void unhandled_exception() {}
  };
};
task coro() { co_await suspend_always{}; }

struct S {
  S();
  ~S();
};
int use_local() {
  static S larr[3];
  return 0;
}
using A2 = S[2];
const A2 &ref = A2{};
void captured() {
#pragma clang __debug captured
  { (void)0; }
}
void oslog(char *buf, int i) { __builtin_os_log_format(buf, "%d", i); }

// GEN-DAG: define internal void @__cxx_global_array_dtor(ptr {{.*}}) [[H:#[0-9]+]]
// GEN-DAG: define internal void @__cxx_global_array_dtor.1(ptr {{.*}}) [[H]]
// GEN-DAG: define linkonce_odr hidden void @__os_log_helper_1_0_1_4_0({{.*}}) [[H]]
// GEN-DAG: define internal void @_Z4corov.__await_suspend_wrapper__await({{.*}}) [[W:#[0-9]+]]
// GEN-DAG: define internal void @__captured_stmt(ptr {{.*}}) [[C:#[0-9]+]]
// GEN-DAG: attributes [[H]] = {{{.*}} skipprofile
// GEN-DAG: attributes [[W]] = {{{.*}} skipprofile
// GEN-DAG: attributes [[C]] = {{{.*}} skipprofile

// cir-global-opt's alias rules do what LLVM GlobalOpt's OptimizeGlobalAliases
// and CanonicalizeAliasesPass do in the pre-link pipeline. Each unit is
// compiled both ways: classic codegen with the LTO pre-link pipeline, and
// ClangIR with the first structured mem2reg and the alias rules, lowered to
// LLVM IR. The same checks hold for both.
//
// DEFINE: %{cc1} = %clang_cc1 -triple armv7-none-linux-androideabi29 -O2 -mrelocation-model pic -pic-level 2
// DEFINE: %{cxx} = -std=c++17 -mconstructor-aliases
// DEFINE: %{on} = builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none aliases=true canonicalize-aliases=true})
// DEFINE: %{off} = builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none})
// DEFINE: %{noast} = sed -e 's/, cir.debug.var_decl = #cir.var.decl.ast//g' -e 's/cir.debug.var_decl = #cir.var.decl.ast, //g' -e 's/{cir.debug.var_decl = #cir.var.decl.ast}//g'
//
// RUN: rm -rf %t && split-file %s %t
//
// A vtable slot and a call name the destructor an alias stands for; the
// alias stays, since other units may name it.
// RUN: %{cc1} %{cxx} -flto=full -emit-llvm %t/det.cpp -o %t/det.classic.ll
// RUN: %{cc1} %{cxx} -fclangir -emit-cir %t/det.cpp -o %t/det.cir
// RUN: cir-opt %t/det.cir --pass-pipeline='%{on}' -o - | cir-translate --cir-to-llvmir -o %t/det.on.ll
// RUN: %{cc1} %{cxx} -fclangir -debug-info-kind=constructor -dwarf-version=5 -emit-cir %t/det.cpp -o - | %{noast} > %t/det.g.cir
// RUN: cir-opt %t/det.g.cir --pass-pipeline='%{on}' -o - | cir-translate --cir-to-llvmir -o %t/det.g.ll
// RUN: cir-opt %t/det.cir --pass-pipeline='%{off}' -o - | cir-translate --cir-to-llvmir -o - | FileCheck %s --check-prefix=DET-OFF
// RUN: FileCheck %s --check-prefix=DET < %t/det.classic.ll
// RUN: FileCheck %s --check-prefix=DET < %t/det.on.ll
// RUN: FileCheck %s --check-prefix=DET < %t/det.g.ll
// RUN: FileCheck %s --check-prefix=DESTROY < %t/det.classic.ll
// RUN: FileCheck %s --check-prefix=DESTROY < %t/det.on.ll
// RUN: FileCheck %s --check-prefix=DESTROY < %t/det.g.ll
// RUN: FileCheck %s --check-prefix=DERIVED < %t/det.classic.ll
// RUN: FileCheck %s --check-prefix=DERIVED < %t/det.on.ll
// RUN: FileCheck %s --check-prefix=DERIVED < %t/det.g.ll
//
// A call through the alias of a base class's destructor names the base's
// destructor; ClangIR bitcasts the pointer, which LLVM IR does not show.
// RUN: %{cc1} %{cxx} -fvisibility=hidden -flto=full -emit-llvm %t/derived.cpp -o - | FileCheck %s --check-prefix=BASE
// RUN: %{cc1} %{cxx} -fvisibility=hidden -fclangir -emit-cir %t/derived.cpp -o %t/derived.cir
// RUN: cir-opt %t/derived.cir --pass-pipeline='%{on}' -o - | cir-translate --cir-to-llvmir -o - | FileCheck %s --check-prefix=BASE
//
// Chains of aliases, one through an alias other units may replace.
// RUN: %{cc1} -flto=full -emit-llvm %t/chain.c -o %t/chain.classic.ll
// RUN: %{cc1} -fclangir -emit-cir %t/chain.c -o %t/chain.cir
// RUN: cir-opt %t/chain.cir --pass-pipeline='%{on}' -o - | cir-translate --cir-to-llvmir -o %t/chain.on.ll
// RUN: FileCheck %s --check-prefix=CHAIN < %t/chain.classic.ll
// RUN: FileCheck %s --check-prefix=CHAIN < %t/chain.on.ll
// RUN: FileCheck %s --check-prefix=CHAIN-USE < %t/chain.classic.ll
// RUN: FileCheck %s --check-prefix=CHAIN-USE < %t/chain.on.ll
// RUN: FileCheck %s --check-prefix=NCHAIN-USE < %t/chain.classic.ll
// RUN: FileCheck %s --check-prefix=NCHAIN-USE < %t/chain.on.ll
//
// Aliases that may change at link time, or whose object may, stay named.
// RUN: %{cc1} -flto=full -emit-llvm %t/keep.c -o - | FileCheck %s --check-prefix=KEEP
// RUN: %{cc1} -fclangir -emit-cir %t/keep.c -o %t/keep.cir
// RUN: cir-opt %t/keep.cir --pass-pipeline='%{on}' -o - | cir-translate --cir-to-llvmir -o - | FileCheck %s --check-prefix=KEEP
//
// Local aliases go; a local object that only its alias names takes the
// alias's name, also when the alias is used only by `used`.
// RUN: %{cc1} -flto=full -emit-llvm %t/local.c -o %t/local.classic.ll
// RUN: %{cc1} -fclangir -emit-cir %t/local.c -o %t/local.cir
// RUN: cir-opt %t/local.cir --pass-pipeline='%{on}' -o - | cir-translate --cir-to-llvmir -o %t/local.on.ll
// RUN: FileCheck %s --check-prefix=LOCAL --implicit-check-not=@lalias --implicit-check-not=@rimpl --implicit-check-not=@dealias --implicit-check-not=@uimpl --implicit-check-not=@valias < %t/local.classic.ll
// RUN: FileCheck %s --check-prefix=LOCAL --implicit-check-not=@lalias --implicit-check-not=@rimpl --implicit-check-not=@dealias --implicit-check-not=@uimpl --implicit-check-not=@valias < %t/local.on.ll

//--- det.cpp
// DET: @_ZTV9DETModule = hidden unnamed_addr constant {{.*}} ptr @_ZN9DETModuleD2Ev, ptr @_ZN9DETModuleD0Ev
// DET-DAG: @_ZN9DETModuleD1Ev = hidden unnamed_addr alias ptr (ptr), ptr @_ZN9DETModuleD2Ev
// DET-DAG: @_ZN7DerivedD1Ev = unnamed_addr alias ptr (ptr), ptr @_ZN9DETModuleD2Ev
// DET-OFF: @_ZTV9DETModule = {{.*}} ptr @_ZN9DETModuleD1Ev, ptr @_ZN9DETModuleD0Ev
// DESTROY-LABEL: define {{.*}} @_Z7destroyR9DETModule(
// DESTROY: call {{.*}} @_ZN9DETModuleD2Ev(
// DERIVED-LABEL: define {{.*}} @_Z15destroy_derivedR7Derived(
// DERIVED: call {{.*}} @_ZN7DerivedD1Ev(
extern int destroyed;
struct __attribute__((visibility("hidden"))) DETModule {
  __attribute__((noinline)) virtual ~DETModule();
  virtual int run();
  int x = 0;
};
DETModule::~DETModule() { ++destroyed; }
int DETModule::run() { return x; }
void destroy(DETModule &m) { m.DETModule::~DETModule(); }
struct Derived : DETModule {
  ~Derived() override;
};
Derived::~Derived() {}
void destroy_derived(Derived &d) { d.Derived::~Derived(); }

//--- derived.cpp
// BASE-DAG: @_ZN8Derived2D2Ev = hidden unnamed_addr alias ptr (ptr), ptr @_ZN4BaseD2Ev
// BASE-DAG: @_ZN8Derived2D1Ev = hidden unnamed_addr alias ptr (ptr), ptr @_ZN4BaseD2Ev
// BASE-LABEL: define hidden void @_Z8destroy2R8Derived2(
// BASE: call noundef ptr @_ZN4BaseD2Ev(ptr noundef nonnull align 4 dereferenceable(4) %{{[a-z0-9]+}})
extern int g;
struct Base {
  __attribute__((noinline)) ~Base();
  int b;
};
Base::~Base() { g = 1; }
struct Derived2 : Base {
  ~Derived2();
};
Derived2::~Derived2() {}
void destroy2(Derived2 &d) { d.Derived2::~Derived2(); }

//--- chain.c
// CHAIN-DAG: @cmid = hidden alias i32 (i32), ptr @cbase
// CHAIN-DAG: @ctop = hidden alias i32 (i32), ptr @cbase
// CHAIN-DAG: @nmid = alias i32 (i32), ptr @nbase
// CHAIN-DAG: @ntop = hidden alias i32 (i32), ptr @nbase
// CHAIN-USE-LABEL: define {{.*}} @use_chain(
// CHAIN-USE: call {{.*}} @cbase(
// NCHAIN-USE-LABEL: define {{.*}} @use_nchain(
// NCHAIN-USE: call {{.*}} @ntop(
__attribute__((visibility("hidden"), noinline)) int cbase(int x) { return x + 2; }
__attribute__((visibility("hidden"))) int cmid(int) __attribute__((alias("cbase")));
__attribute__((visibility("hidden"))) int ctop(int) __attribute__((alias("cmid")));
int use_chain(int x) { return ctop(x); }
__attribute__((noinline)) int nbase(int x) { return x + 4; }
int nmid(int) __attribute__((alias("nbase")));
__attribute__((visibility("hidden"))) int ntop(int) __attribute__((alias("nmid")));
int use_nchain(int x) { return ntop(x); }

//--- keep.c
// A preemptible alias, an alias of a weak object, and a weak alias.
// KEEP-DAG: @dalias = alias i32 (i32), ptr @dimpl
// KEEP-DAG: @ialias = hidden alias i32 (i32), ptr @itarget
// KEEP-DAG: @walias = weak hidden alias i32 (i32), ptr @wimpl
// KEEP-LABEL: define {{.*}} @use_kept(
// KEEP: call {{.*}} @dalias(
// KEEP: call {{.*}} @ialias(
// KEEP: call {{.*}} @walias(
__attribute__((noinline)) int dimpl(int x) { return x ^ 5; }
int dalias(int) __attribute__((alias("dimpl")));
__attribute__((weak, noinline)) int itarget(int x) { return x + 7; }
__attribute__((visibility("hidden"))) int ialias(int) __attribute__((alias("itarget")));
__attribute__((noinline)) int wimpl(int x) { return x - 1; }
__attribute__((visibility("hidden"))) int walias(int) __attribute__((weak, alias("wimpl")));
int use_kept(int x) { return dalias(x) + ialias(x) + walias(x); }

//--- local.c
// LOCAL-DAG: @llvm.compiler.used = appending global [1 x ptr] [ptr @ualias], section "llvm.metadata"
// LOCAL-DAG: define hidden i32 @ralias(
// LOCAL-DAG: define internal {{.*}}i32 @ualias(
// LOCAL-DAG: define {{.*}} @use_local(
// LOCAL-DAG: call {{.*}} @limpl(
// LOCAL-DAG: define {{.*}} @use_varargs(
// LOCAL-DAG: call {{.*}} @vimpl(
static __attribute__((noinline)) int limpl(int x) { return x + 1; }
static int lalias(int) __attribute__((alias("limpl")));
int use_local(int x) { return lalias(x); }
static int rimpl(int x) { return x * 3; }
__attribute__((visibility("hidden"))) int ralias(int) __attribute__((alias("rimpl")));
__attribute__((noinline)) int deimpl(int x) { return x; }
static int dealias(int) __attribute__((alias("deimpl")));
static int uimpl(int x) { return x << 1; }
static int ualias(int) __attribute__((alias("uimpl"), used));
extern int vsink;
static __attribute__((noinline)) int vimpl(int x, ...) {
  vsink = x;
  return x + 1;
}
static int valias(int x, ...) __attribute__((alias("vimpl")));
int use_varargs(int y) { return valias(y, 1, 2); }

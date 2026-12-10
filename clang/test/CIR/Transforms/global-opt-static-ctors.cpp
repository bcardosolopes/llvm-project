// cir-global-opt static-ctors evaluates a translation unit's static
// constructors as LLVM's pre-link GlobalOpt does. Each unit below is compiled
// both ways: classic codegen with the LTO pre-link pipeline, and ClangIR with
// the first structured mem2reg and the evaluation, lowered to LLVM IR. The same
// checks hold for both, so each fold, and each constructor left alone, is the
// one classic makes, with the same value.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/vptr.cpp -o - | FileCheck %s --check-prefix=VPTR
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/vptr.cpp -o %t/vptr.cir
// RUN: cir-opt %t/vptr.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/vptr.sc.cir
// RUN: cir-translate %t/vptr.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=VPTR
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/atexit.cpp -o - | FileCheck %s --check-prefix=ATEXIT
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/atexit.cpp -o %t/atexit.cir
// RUN: cir-opt %t/atexit.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/atexit.sc.cir
// RUN: cir-translate %t/atexit.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ATEXIT
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/copy.cpp -o - | FileCheck %s --check-prefix=COPY
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/copy.cpp -o %t/copy.cir
// RUN: cir-opt %t/copy.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/copy.sc.cir
// RUN: cir-translate %t/copy.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=COPY
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/invariant.cpp -o - | FileCheck %s --check-prefix=INVARIANT
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/invariant.cpp -o %t/invariant.cir
// RUN: cir-opt %t/invariant.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/invariant.sc.cir
// RUN: cir-translate %t/invariant.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=INVARIANT
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/order.cpp -o - | FileCheck %s --check-prefix=ORDER
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/order.cpp -o %t/order.cir
// RUN: cir-opt %t/order.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/order.sc.cir
// RUN: cir-translate %t/order.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ORDER
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/comdat.cpp -o - | FileCheck %s --check-prefix=COMDAT
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/comdat.cpp -o %t/comdat.cir
// RUN: cir-opt %t/comdat.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/comdat.sc.cir
// RUN: cir-translate %t/comdat.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=COMDAT-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loops.cpp -o - | FileCheck %s --check-prefix=LOOPS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loops.cpp -o %t/loops.cir
// RUN: cir-opt %t/loops.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loops.sc.cir
// RUN: cir-translate %t/loops.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=LOOPS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/memset.cpp -o - | FileCheck %s --check-prefix=MEMSET
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/memset.cpp -o %t/memset.cir
// RUN: cir-opt %t/memset.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/memset.sc.cir
// RUN: cir-translate %t/memset.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=MEMSET
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/fail.cpp -o - | FileCheck %s --check-prefix=FAIL
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/fail.cpp -o %t/fail.cir
// RUN: cir-opt %t/fail.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/fail.sc.cir
// RUN: cir-translate %t/fail.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=FAIL
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/mutable.cpp -o - | FileCheck %s --check-prefix=MUTABLE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/mutable.cpp -o %t/mutable.cir
// RUN: cir-opt %t/mutable.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/mutable.sc.cir
// RUN: cir-translate %t/mutable.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=MUTABLE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/escape.cpp -o - | FileCheck %s --check-prefix=ESCAPE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/escape.cpp -o %t/escape.cir
// RUN: cir-opt %t/escape.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/escape.sc.cir
// RUN: cir-translate %t/escape.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ESCAPE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/self.cpp -o - | FileCheck %s --check-prefix=SELF
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/self.cpp -o %t/self.cir
// RUN: cir-opt %t/self.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/self.sc.cir
// RUN: cir-translate %t/self.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=SELF
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/r5r.cpp -o - | FileCheck %s --check-prefix=R5R
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/r5r.cpp -o %t/r5r.cir
// RUN: cir-opt %t/r5r.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/r5r.sc.cir
// RUN: cir-translate %t/r5r.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=R5R
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/r5w.cpp -o - | FileCheck %s --check-prefix=R5W
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/r5w.cpp -o %t/r5w.cir
// RUN: cir-opt %t/r5w.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/r5w.sc.cir
// RUN: cir-translate %t/r5w.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=R5W
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/r5v.cpp -o - | FileCheck %s --check-prefix=R5V
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/r5v.cpp -o %t/r5v.cir
// RUN: cir-opt %t/r5v.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/r5v.sc.cir
// RUN: cir-translate %t/r5v.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=R5V
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/atomic.cpp -o - | FileCheck %s --check-prefix=ATOMIC
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/atomic.cpp -o %t/atomic.cir
// RUN: cir-opt %t/atomic.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/atomic.sc.cir
// RUN: cir-translate %t/atomic.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ATOMIC
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/math.cpp -o - | FileCheck %s --check-prefix=MATH
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/math.cpp -o %t/math.cir
// RUN: cir-opt %t/math.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/math.sc.cir
// RUN: cir-translate %t/math.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=MATH
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/sin.cpp -o - | FileCheck %s --check-prefix=SIN
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/sin.cpp -o %t/sin.cir
// RUN: cir-opt %t/sin.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sin.sc.cir
// RUN: cir-translate %t/sin.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=SIN
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/constant.cpp -o - | FileCheck %s --check-prefix=CONSTANT
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/constant.cpp -o %t/constant.cir
// RUN: cir-opt %t/constant.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/constant.sc.cir
// RUN: cir-translate %t/constant.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=CONSTANT
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/counter.cpp -o - | FileCheck %s --check-prefix=COUNTERCLASSIC
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/counter.cpp -o %t/counter.cir
// RUN: cir-opt %t/counter.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/counter.sc.cir
// RUN: cir-translate %t/counter.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=COUNTER
//
// With debug information the evaluation makes the same folds. (The
// declaration attribute does not read back, so it goes first.)
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -debug-info-kind=constructor -dwarf-version=5 -emit-cir %t/vptr.cpp -o - \
// RUN:   | sed -e 's/,* *cir.debug.var_decl = #cir.var.decl.ast//g' > %t/vptr.g.cir
// RUN: cir-opt %t/vptr.g.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/vptr.g.sc.cir
// RUN: cir-translate %t/vptr.g.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=VPTR
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -debug-info-kind=constructor -dwarf-version=5 -emit-cir %t/escape.cpp -o - \
// RUN:   | sed -e 's/,* *cir.debug.var_decl = #cir.var.decl.ast//g' > %t/escape.g.cir
// RUN: cir-opt %t/escape.g.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/escape.g.sc.cir
// RUN: cir-translate %t/escape.g.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ESCAPE
//
// Off, nothing changes: the variable rules alone leave the list.
// RUN: cir-opt %t/atexit.cir -pass-pipeline='builtin.module(cir-global-opt{rules=none})' -o - \
// RUN:   | FileCheck %s --check-prefix=OFF
// OFF: cir.global_ctors = [#cir.global_ctor<"_GLOBAL__sub_I_atexit.cpp", 65535>]

//--- vptr.cpp
// An object with a vtable pointer and members that a constructor with a call
// sets becomes data.
struct Base {
  Base();
  virtual ~Base();
  virtual int f() { return 1; }
  char a, b;
  int c;
};
static int all() { return 255; }
Base::Base() : a(7), b(22), c(all()) {}
Base::~Base() {}
Base Null;
// VPTR: @Null = {{.*}}global %struct.Base { ptr getelementptr inbounds {{(nuw )?}}inrange(-16, 24) ({{.*}}ptr @_ZTV4Base, {{.*}}), i8 7, i8 22, i32 255 }
// VPTR-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- atexit.cpp
// The registration of an empty destructor goes, then the constructor folds.
struct T {
  int x;
  T() : x(5) {}
  ~T() {}
};
T t;
// ATEXIT: @t = {{.*}}global %struct.T { i32 5 }
// ATEXIT-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- copy.cpp
// A copy of 8 bytes becomes an integer load and store (LLVM's InstCombine),
// which folds; a copy of 16 bytes stays a memcpy, which llvm::Evaluator
// refuses, so the unit's list stays.
struct Dur { long long r; };
static Dur d1 = {10};
Dur d2 = d1;
struct Wide { unsigned char b[16]; };
const Wide kUninit = {{255, 255, 255, 255, 255, 255, 255, 255,
                       255, 255, 255, 255, 255, 255, 255, 255}};
struct P {
  Wide w;
  P() : w(kUninit) {}
};
P p;
// COPY: @d2 = {{.*}}global %struct.Dur zeroinitializer
// COPY: @p = {{.*}}global %struct.P zeroinitializer
// COPY: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_copy.cpp

//--- invariant.cpp
// A const object with a dynamic initializer: the value, and
// llvm.invariant.start over the whole object makes it constant.
struct U {
  int v;
  U(int x) : v(x) {}
};
const U kU(3);
const U *use() { return &kU; }
// INVARIANT: @_ZL2kU = {{.*}}constant %struct.U { i32 3 }
// INVARIANT-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- order.cpp
// A constructor that calls out fails at priority 101; a later priority is not
// tried, so `late` keeps its constructor.
extern "C" int external();
int early;
int late;
__attribute__((constructor(101))) static void a() { early = external(); }
__attribute__((constructor(200))) static void b() { late = 4; }
// ORDER: @early = {{.*}}global i32 0
// ORDER: @late = {{.*}}global i32 0
// ORDER: @llvm.global_ctors = {{.*}} i32 101, ptr @_ZL1av{{.*}} i32 200, ptr @_ZL1bv

//--- comdat.cpp
// A comdat-keyed initializer writes a linkonce_odr variable, which
// llvm::Evaluator refuses. The unit's other entry has the same priority, so
// classic still tries it, and folds it. The failed entry stays and runs at
// load time first, so the evaluation tries no entry after it and keeps s's
// constructor (-PASS row). The order of a template's initializer is
// unordered, but the evaluation does not tell it from an inline variable's,
// which is partially ordered.
int h();
template <class X> struct Tm { static int v; };
template <class X> int Tm<X>::v = h();
int use() { return Tm<int>::v; }
int plain;
struct S { S() { plain = 9; } } s;
// COMDAT-DAG: @plain = {{.*}}global i32 9
// COMDAT-DAG: @_ZN2TmIiE1vE = linkonce_odr {{.*}}global i32 0
// COMDAT: @llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @__cxx_global_var_init{{[^,]*}}, ptr @_ZN2TmIiE1vE }]
// COMDAT-PASS-DAG: @plain = {{.*}}global i32 0
// COMDAT-PASS-DAG: @_ZN2TmIiE1vE = linkonce_odr {{.*}}global i32 0
// COMDAT-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_comdat.cpp

//--- loops.cpp
// A loop whose body never runs folds; one whose body runs would run a block
// again, which llvm::Evaluator refuses.
int none[4];
int once[4];
struct L1 { L1() { for (int i = 0; i < 0; ++i) none[i] = 1; none[2] = 9; } } l1;
// LOOPS: @none = {{.*}}global [4 x i32] [i32 0, i32 0, i32 9, i32 0]
// LOOPS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- memset.cpp
// A memset that writes what the memory holds succeeds; one that changes it
// fails.
extern "C" void *memset(void *, int, unsigned long);
char zeroed[8];
char filled[8];
struct M1 { M1() { memset(zeroed, 0, 8); zeroed[1] = 5; } } m1;
struct M2 { M2() { memset(filled, 1, 8); } } m2;
// MEMSET: @zeroed = {{.*}}global [8 x i8] zeroinitializer
// MEMSET: @filled = {{.*}}global [8 x i8] zeroinitializer
// MEMSET: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_memset.cpp

//--- fail.cpp
// Recursion and a volatile store fail.
int depth;
int down(int n) { return n ? down(n - 1) : 0; }
volatile int vol;
struct F1 { F1() { depth = down(2); vol = 1; } } f1;
// FAIL: @depth = {{.*}}global i32 0
// FAIL: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_fail.cpp

//--- mutable.cpp
// A const object with a mutable member gets no llvm.invariant.start: the
// value folds and the variable stays writable.
struct Mu {
  int v;
  mutable int hits;
  Mu(int x) : v(x), hits(0) {}
};
const Mu kMu(6);
const Mu *useMu() { return &kMu; }
// MUTABLE: @_ZL3kMu = {{.*}}internal global %struct.Mu { i32 6, i32 0 }
// MUTABLE-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- escape.cpp
// A constructor that keeps `this` in a variable folds to its address; one
// that passes `this` to unknown code fails, and so does its whole unit's
// constructor function, which runs both.
struct Node;
Node *head;
extern "C" void reg(Node *);
struct Node {
  Node *next = nullptr;
  Node() { head = this; }
};
Node n;
struct Esc { Esc() { reg(nullptr); } } esc;
// ESCAPE: @head = {{.*}}global ptr null
// ESCAPE: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_escape.cpp

//--- self.cpp
// The same constructor alone in its unit folds: `head` holds `n`'s address.
struct Node;
Node *head;
struct Node {
  Node *next = nullptr;
  Node() { head = this; }
};
Node n;
// SELF: @head = {{.*}}global ptr @n
// SELF-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- r5r.cpp
// 353d12f6's withheld-unit case, one unit at a time: r's own evaluation
// reads r_flag as 0, so r_late stores nothing and both of r's constructors
// fold, as classic folds them.
extern int v_var;
int r_early_value;
int r_flag;
__attribute__((constructor(101))) static void r_early() { r_early_value = 1; }
__attribute__((constructor(250))) static void r_late() {
  if (r_flag)
    v_var = 7;
}
// R5R: @r_early_value = {{.*}}global i32 1
// R5R-NOT: @llvm.global_ctors = {{.*}}@_ZL6r_latev

//--- r5w.cpp
// w_mid calls out, so it stays.
extern "C" int external_value();
extern int r_flag;
__attribute__((constructor(200))) static void w_mid() {
  r_flag = external_value();
}
// R5W: @llvm.global_ctors = {{.*}} i32 200, ptr @_ZL5w_midv

//--- r5v.cpp
// v_late folds.
int v_var;
__attribute__((constructor(300))) static void v_late() { v_var = 5; }
// R5V: @v_var = {{.*}}global i32 5
// R5V-NOT: @llvm.global_ctors = {{.*}}@_ZL6v_latev

//--- atomic.cpp
// llvm::Evaluator checks only that a store is not volatile, so an atomic
// store folds.
int at;
struct A { A() { __atomic_store_n(&at, 5, __ATOMIC_RELAXED); } } a;
// ATOMIC: @at = {{.*}}global i32 5
// ATOMIC-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- math.cpp
// An exp that underflows is not folded, so the unit's list stays, and with
// it the sinf below.
float s;
double e;
struct M1 { M1() { s = __builtin_sinf(0x1.3542f6p+0f); } } m1;
struct M2 { M2() { e = __builtin_exp(-1000.0); } } m2;
// MATH: @s = {{.*}}global float 0.000000e+00
// MATH: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_math.cpp

//--- sin.cpp
// A math function of a float is computed in double and rounded, where the
// host's sinf can differ in the last bit (here 0x1.deaebcp-1).
float s;
struct M1 { M1() { s = __builtin_sinf(0x1.3542f6p+0f); } } m1;
// SIN: @s = {{.*}}global float 0x3FEDEAEBE0000000
// SIN-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- constant.cpp
// A local variable the evaluation wrote that only loads read becomes
// constant, once the evaluated constructor that stored to it is dead.
static int tbl[2];
__attribute__((constructor)) static void fill() {
  tbl[0] = 1;
  tbl[1] = 2;
}
int get(int i) { return tbl[i]; }
// CONSTANT: @_ZL3tbl = internal {{.*}}constant [2 x i32] [i32 1, i32 2]
// CONSTANT-NOT: @llvm.global_ctors = {{.*}}@_ZL4fillv

//--- counter.cpp
// An inline function that only the evaluated constructor calls stays until
// symbol DCE, and the link may pick it for another unit's call, so the
// variable it stores to stays writable. Classic deletes the function first,
// makes the variable constant and folds its loads.
static int counter;
inline void bump() { ++counter; }
int read() { return counter; }
struct I { I() { counter = 3; bump(); } } i;
// COUNTER: @_ZL7counter = internal global i32 4
// COUNTER-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// COUNTER: define linkonce_odr {{.*}}@_Z4bumpv
// COUNTERCLASSIC-NOT: @_ZL7counter = internal global
// COUNTERCLASSIC: define {{.*}}i32 @_Z4readv()
// COUNTERCLASSIC-NEXT: entry:
// COUNTERCLASSIC-NEXT: ret i32 4

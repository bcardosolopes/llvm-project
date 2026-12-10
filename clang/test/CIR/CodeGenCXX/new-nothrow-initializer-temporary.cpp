// The initializer of a new-expression whose operator new cannot throw runs
// only when the allocation succeeded. A temporary the initializer builds
// therefore exists only then, and its destructor must not run when operator
// new returns null. OGCG evaluates the initializer as a conditional, which
// gives the temporary's cleanup an active flag that is false before the null
// check; ClangIR does the same.
//
// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android29 -fcxx-exceptions -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --check-prefix=CIR --input-file=%t.cir %s
// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android29 -fcxx-exceptions -fexceptions -fclangir -emit-llvm %s -o %t-cir.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t-cir.ll %s
// RUN: %clang_cc1 -std=c++17 -triple aarch64-linux-android29 -fcxx-exceptions -fexceptions -emit-llvm %s -o %t-ogcg.ll
// RUN: FileCheck --check-prefix=OGCG --input-file=%t-ogcg.ll %s

struct Ref {
  Ref();
  Ref(const Ref &);
  ~Ref();
};
Ref makeRef();

struct Shim {
  static void *operator new(unsigned long) noexcept;
  Shim(Ref);
};

Shim *make() { return new Shim(makeRef()); }

// CIR-LABEL: cir.func {{.*}}@_Z4makev()
// CIR:         %[[TMP:.*]] = cir.alloca !rec_Ref, !cir.ptr<!rec_Ref>, ["agg.tmp0"]
// CIR:         %[[FLAG:.*]] = cir.alloca !cir.bool, !cir.ptr<!cir.bool>, ["cleanup.cond"]
// CIR:         %[[MEM:.*]] = cir.call @_ZN4ShimnwEm(
// CIR:         %[[NOTNULL:.*]] = cir.cmp(ne, %[[MEM]], %{{.*}})
// CIR-NEXT:    %[[NO:.*]] = cir.const #false
// CIR-NEXT:    cir.store {{.*}}%[[NO]], %[[FLAG]]
// CIR-NEXT:    cir.if %[[NOTNULL]] {
// CIR:           cir.call exception @_Z7makeRefv()
// CIR:           cir.store {{.*}}, %[[TMP]]
// CIR:           %[[YES:.*]] = cir.const #true
// CIR-NEXT:      cir.store {{.*}}%[[YES]], %[[FLAG]]
// CIR:           cir.call exception @_ZN4ShimC1E3Ref(
// CIR:         } else {
// CIR:         }
// CIR:         %[[ACTIVE:.*]] = cir.load {{.*}}%[[FLAG]]
// CIR-NEXT:    cir.if %[[ACTIVE]] {
// CIR-NEXT:      cir.call @_ZN3RefD1Ev(%[[TMP]])

// Both code generators destroy the temporary only on the path where operator
// new returned memory.

// LLVM-LABEL: define {{.*}}@_Z4makev()
// LLVM:         icmp ne ptr
// LLVM-NEXT:    store i8 0, ptr %[[FLAG:[0-9]+]]
// LLVM-NEXT:    br i1 %{{.*}}, label %{{[0-9]+}}, label %[[NULL:[0-9]+]]
// LLVM:         invoke void @_Z7makeRefv(
// LLVM-NEXT:      to label %[[MADE:[0-9]+]] unwind
// LLVM:       [[MADE]]:
// LLVM-NEXT:    store i8 1, ptr %[[FLAG]]
// LLVM:       [[NULL]]:
// LLVM:         %[[ACTIVE:.*]] = load i8, ptr %[[FLAG]]
// LLVM-NEXT:    %[[ACTIVE1:.*]] = trunc i8 %[[ACTIVE]] to i1
// LLVM-NEXT:    br i1 %[[ACTIVE1]], label %[[DTOR:[0-9]+]], label %{{[0-9]+}}
// LLVM:       [[DTOR]]:
// LLVM-NEXT:    call void @_ZN3RefD1Ev(

// OGCG-LABEL: define {{.*}}@_Z4makev()
// OGCG:         store i1 false, ptr %[[FLAG:cleanup.cond]]
// OGCG:         store i1 true, ptr %[[FLAG]]
// OGCG:         %[[ACTIVE:.*]] = load i1, ptr %[[FLAG]]
// OGCG-NEXT:    br i1 %[[ACTIVE]], label %[[DTOR:.*]], label %{{.*}}
// OGCG:       [[DTOR]]:
// OGCG-NEXT:    call void @_ZN3RefD1Ev(

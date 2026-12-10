// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -Wno-unused-value -mconstructor-aliases -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --check-prefix=CIR --input-file=%t.cir %s
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -Wno-unused-value -fcxx-exceptions -fexceptions -mconstructor-aliases -fclangir -emit-cir %s -o %t.eh.cir
// RUN: FileCheck --check-prefix=CIR_EH --input-file=%t.eh.cir %s
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -Wno-unused-value -fcxx-exceptions -fexceptions -mconstructor-aliases -fclangir -emit-mlir=cir-flat -fno-clangir-call-conv-lowering %s -o %t.eh.flat.cir
// RUN: FileCheck --check-prefix=CIR_FLAT_EH --input-file=%t.eh.flat.cir %s

typedef __typeof(sizeof(0)) size_t;

// Declare the reserved global placement new.
void *operator new(size_t, void*);

namespace test7 {
  struct A { A(); ~A(); };
  struct B {
    static void *operator new(size_t size) throw();
    B(const A&, B*);
    ~B();
  };

  B *test() {
    return new B(A(), new B(A(), 0));
  }
}

// CIR-DAG: ![[A:.*]] = !cir.record<struct "test7::A" padded {!u8i}
// CIR-DAG: ![[B:.*]] = !cir.record<struct "test7::B" padded {!u8i}

// Each `A` temporary is built only when its `operator new` returned memory, so
// its destructor is guarded by an active flag that is false before the outer
// null check and set once the temporary is built, as in classic codegen.

// CIR-LABEL: _ZN5test74testEv
// CIR:   %[[RET_VAL:.*]] = cir.alloca !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>, ["__retval", return_slot] {alignment = 8 : i64}
// CIR:   %[[TMP_A0:.*]] = cir.alloca ![[A]], !cir.ptr<![[A]]>, ["ref.tmp0"] {alignment = 1 : i64}
// CIR:   %[[FLAG_A0:.*]] = cir.alloca !cir.bool, !cir.ptr<!cir.bool>, ["cleanup.cond"]
// CIR:   %[[TMP_A1:.*]] = cir.alloca ![[A]], !cir.ptr<![[A]]>, ["ref.tmp1"] {alignment = 1 : i64}
// CIR:   %[[FLAG_A1:.*]] = cir.alloca !cir.bool, !cir.ptr<!cir.bool>, ["cleanup.cond"]
// CIR:   cir.scope {
// CIR:     %[[RESULT0_SLOT:.*]] = cir.alloca !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>, ["new.result"] {alignment = 8 : i64}
// CIR:     %[[RESULT1_SLOT:.*]] = cir.alloca !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>, ["new.result"] {alignment = 8 : i64}

// CIR:     %[[NULL_CHECK0:.*]] = cir.cmp(ne
// CIR:     cir.store align(1) %{{.*}}, %[[FLAG_A0]]
// CIR:     cir.store align(1) %{{.*}}, %[[FLAG_A1]]
// CIR:     cir.if %[[NULL_CHECK0]] {
// CIR:       %[[PTR_B0:.*]] = cir.cast bitcast

// Ctor call: @test7::A::A()
// CIR:       cir.call @_ZN5test71AC1Ev(%[[TMP_A0]]) : (!cir.ptr<![[A]]>) -> ()
// CIR-NEXT:  %[[TRUE0:.*]] = cir.const #true
// CIR-NEXT:  cir.store align(1) %[[TRUE0]], %[[FLAG_A0]]

// CIR:       %[[NULL_CHECK1:.*]] = cir.cmp(ne
// CIR:       cir.if %[[NULL_CHECK1]] {
// CIR:         %[[PTR_B1_INNER:.*]] = cir.cast bitcast

// Ctor call: @test7::A::A()
// CIR:         cir.call @_ZN5test71AC1Ev(%[[TMP_A1]]) : (!cir.ptr<![[A]]>) -> ()
// CIR-NEXT:    %[[TRUE1:.*]] = cir.const #true
// CIR-NEXT:    cir.store align(1) %[[TRUE1]], %[[FLAG_A1]]
// Ctor call: @test7::B::B()
// CIR:         cir.call @_ZN5test71BC1ERKNS_1AEPS0_(%[[PTR_B1_INNER]], %[[TMP_A1]], {{.*}}) : (!cir.ptr<![[B]]>, !cir.ptr<![[A]]>, !cir.ptr<![[B]]>) -> ()
// CIR:         cir.store align(8) %[[PTR_B1_INNER]], %[[RESULT1_SLOT]] : !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>
// CIR:       } else {
// CIR:         cir.store align(8) {{.*}}, %[[RESULT1_SLOT]] : !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>
// CIR:       }
// CIR:       %[[PTR_B1:.*]] = cir.load align(8) %[[RESULT1_SLOT]] : !cir.ptr<!cir.ptr<![[B]]>>, !cir.ptr<![[B]]>

// Ctor call: @test7::B::B()
// CIR:       cir.call @_ZN5test71BC1ERKNS_1AEPS0_(%[[PTR_B0]], %[[TMP_A0]], %[[PTR_B1]]) : (!cir.ptr<![[B]]>, !cir.ptr<![[A]]>, !cir.ptr<![[B]]>) -> ()
// CIR:       cir.store align(8) %[[PTR_B0]], %[[RESULT0_SLOT]] : !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>
// CIR:     } else {
// CIR:       cir.store align(8) {{.*}}, %[[RESULT0_SLOT]] : !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>
// CIR:     }
// CIR:     %[[RESULT0:.*]] = cir.load align(8) %[[RESULT0_SLOT]] : !cir.ptr<!cir.ptr<![[B]]>>, !cir.ptr<![[B]]>
// CIR:     cir.store{{.*}} %[[RESULT0]], %[[RET_VAL]] : !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>
// Dtor calls: @test7::A::~A(), each only if its temporary was built
// CIR:     %[[ACTIVE1:.*]] = cir.load align(1) %[[FLAG_A1]]
// CIR-NEXT: cir.if %[[ACTIVE1]] {
// CIR-NEXT:   cir.call @_ZN5test71AD1Ev(%[[TMP_A1]]) nothrow : (!cir.ptr<![[A]]>) -> ()
// CIR:     %[[ACTIVE0:.*]] = cir.load align(1) %[[FLAG_A0]]
// CIR-NEXT: cir.if %[[ACTIVE0]] {
// CIR-NEXT:   cir.call @_ZN5test71AD1Ev(%[[TMP_A0]]) nothrow : (!cir.ptr<![[A]]>) -> ()
// CIR:   }
// CIR:   cir.return
// CIR: }

// CIR_EH-DAG: ![[A:.*]] = !cir.record<struct "test7::A" padded {!u8i}
// CIR_EH-DAG: ![[B:.*]] = !cir.record<struct "test7::B" padded {!u8i}

// CIR_EH-LABEL: @_ZN5test74testEv
// CIR_EH:   %[[RET_VAL:.*]] = cir.alloca !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>, ["__retval", return_slot] {alignment = 8 : i64}
// CIR_EH:   %[[TMP_A0:.*]] = cir.alloca ![[A]], !cir.ptr<![[A]]>, ["ref.tmp0"] {alignment = 1 : i64}
// CIR_EH:   %[[FLAG_A0:.*]] = cir.alloca !cir.bool, !cir.ptr<!cir.bool>, ["cleanup.cond"]
// CIR_EH:   %[[TMP_A1:.*]] = cir.alloca ![[A]], !cir.ptr<![[A]]>, ["ref.tmp1"] {alignment = 1 : i64}
// CIR_EH:   %[[FLAG_A1:.*]] = cir.alloca !cir.bool, !cir.ptr<!cir.bool>, ["cleanup.cond"]
// CIR_EH:   cir.scope {
// CIR_EH:     %[[RESULT0_SLOT:.*]] = cir.alloca !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>, ["new.result"] {alignment = 8 : i64}
// CIR_EH:     %[[RESULT1_SLOT:.*]] = cir.alloca !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>, ["new.result"] {alignment = 8 : i64}
// CIR_EH:     %[[SIZE0:.*]] = cir.const #cir.int<1> : !u64i
// CIR_EH:     %[[MEM0:.*]] = cir.call @_ZN5test71BnwEm(%[[SIZE0]]) nothrow
// CIR_EH:     %[[NULL_CHECK0:.*]] = cir.cmp(ne
// CIR_EH:     cir.if %[[NULL_CHECK0]] {
// CIR_EH:       %[[PTR_B0:.*]] = cir.cast bitcast %[[MEM0]]
// First A::A() call with operator delete cleanup for outer new B
// CIR_EH:       cir.try synthetic cleanup {
// CIR_EH:         cir.call exception @_ZN5test71AC1Ev(%[[TMP_A0]]) : (!cir.ptr<![[A]]>) -> () cleanup {
// CIR_EH:           cir.call @_ZdlPvm(%[[MEM0]], %[[SIZE0]])
// CIR_EH:           cir.yield
// CIR_EH:         }
// CIR_EH:         cir.yield
// CIR_EH:       } unwind {
// CIR_EH:         cir.resume
// CIR_EH:       }
// CIR_EH:       %[[TRUE0:.*]] = cir.const #true
// CIR_EH-NEXT:  cir.store align(1) %[[TRUE0]], %[[FLAG_A0]]
// CIR_EH:       %[[SIZE1:.*]] = cir.const #cir.int<1> : !u64i
// CIR_EH:       %[[MEM1:.*]] = cir.call @_ZN5test71BnwEm(%[[SIZE1]]) nothrow
// CIR_EH:       %[[NULL_CHECK1:.*]] = cir.cmp(ne
// CIR_EH:       cir.if %[[NULL_CHECK1]] {
// CIR_EH:         %[[PTR_B1_INNER:.*]] = cir.cast bitcast %[[MEM1]]
// Second A::A() call: an exception frees both allocations and destroys the
// first temporary.
// CIR_EH:         cir.try synthetic cleanup {
// CIR_EH:           cir.call exception @_ZN5test71AC1Ev(%[[TMP_A1]]) : (!cir.ptr<![[A]]>) -> () cleanup {
// CIR_EH:             cir.call @_ZdlPvm(%[[MEM1]], %[[SIZE1]])
// CIR_EH:             cir.if %{{.*}} {
// CIR_EH-NEXT:          cir.call @_ZN5test71AD1Ev(%[[TMP_A0]])
// CIR_EH:             cir.call @_ZdlPvm(%[[MEM0]], %[[SIZE0]])
// CIR_EH:             cir.yield
// CIR_EH:           }
// CIR_EH:           cir.yield
// CIR_EH:         } unwind {
// CIR_EH:           cir.resume
// CIR_EH:         }
// CIR_EH:         %[[TRUE1:.*]] = cir.const #true
// CIR_EH-NEXT:    cir.store align(1) %[[TRUE1]], %[[FLAG_A1]]
// Inner B::B() call with both A destructors, each under its flag
// CIR_EH:         cir.try synthetic cleanup {
// CIR_EH:           cir.call exception @_ZN5test71BC1ERKNS_1AEPS0_(%[[PTR_B1_INNER]], %[[TMP_A1]], {{.*}}) : (!cir.ptr<![[B]]>, !cir.ptr<![[A]]>, !cir.ptr<![[B]]>) -> () cleanup {
// CIR_EH:             %[[F1:.*]] = cir.load align(1) %[[FLAG_A1]]
// CIR_EH-NEXT:        cir.if %[[F1]] {
// CIR_EH-NEXT:          cir.call @_ZN5test71AD1Ev(%[[TMP_A1]])
// CIR_EH:             cir.call @_ZdlPvm(%[[MEM1]], %[[SIZE1]])
// CIR_EH:             %[[F0:.*]] = cir.load align(1) %[[FLAG_A0]]
// CIR_EH-NEXT:        cir.if %[[F0]] {
// CIR_EH-NEXT:          cir.call @_ZN5test71AD1Ev(%[[TMP_A0]])
// CIR_EH:             cir.call @_ZdlPvm(%[[MEM0]], %[[SIZE0]])
// CIR_EH:             cir.yield
// CIR_EH:           }
// CIR_EH:           cir.yield
// CIR_EH:         } unwind {
// CIR_EH:           cir.resume
// CIR_EH:         }
// CIR_EH:         cir.store align(8) %[[PTR_B1_INNER]], %[[RESULT1_SLOT]] : !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>
// CIR_EH:       } else {
// CIR_EH:         cir.store align(8) {{.*}}, %[[RESULT1_SLOT]] : !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>
// CIR_EH:       }
// CIR_EH:       %[[PTR_B1:.*]] = cir.load align(8) %[[RESULT1_SLOT]] : !cir.ptr<!cir.ptr<![[B]]>>, !cir.ptr<![[B]]>
// Outer B::B() call: the inner temporary is destroyed only if it was built
// CIR_EH:       cir.try synthetic cleanup {
// CIR_EH:         cir.call exception @_ZN5test71BC1ERKNS_1AEPS0_(%[[PTR_B0]], %[[TMP_A0]], %[[PTR_B1]]) : (!cir.ptr<![[B]]>, !cir.ptr<![[A]]>, !cir.ptr<![[B]]>) -> () cleanup {
// CIR_EH:           %[[F1:.*]] = cir.load align(1) %[[FLAG_A1]]
// CIR_EH-NEXT:      cir.if %[[F1]] {
// CIR_EH-NEXT:        cir.call @_ZN5test71AD1Ev(%[[TMP_A1]])
// CIR_EH:           %[[F0:.*]] = cir.load align(1) %[[FLAG_A0]]
// CIR_EH-NEXT:      cir.if %[[F0]] {
// CIR_EH-NEXT:        cir.call @_ZN5test71AD1Ev(%[[TMP_A0]])
// CIR_EH:           cir.call @_ZdlPvm(%[[MEM0]], %[[SIZE0]])
// CIR_EH:           cir.yield
// CIR_EH:         }
// CIR_EH:         cir.yield
// CIR_EH:       } unwind {
// CIR_EH:         cir.resume
// CIR_EH:       }
// CIR_EH:       cir.store align(8) %[[PTR_B0]], %[[RESULT0_SLOT]] : !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>
// CIR_EH:     } else {
// CIR_EH:       cir.store align(8) {{.*}}, %[[RESULT0_SLOT]] : !cir.ptr<![[B]]>, !cir.ptr<!cir.ptr<![[B]]>>
// CIR_EH:     }
// CIR_EH:     %[[RESULT0:.*]] = cir.load align(8) %[[RESULT0_SLOT]] : !cir.ptr<!cir.ptr<![[B]]>>, !cir.ptr<![[B]]>
// CIR_EH:     cir.store{{.*}} %[[RESULT0]], %[[RET_VAL]]
// Dtor calls in normal flow, each under its flag
// CIR_EH:     %[[ACTIVE1:.*]] = cir.load align(1) %[[FLAG_A1]]
// CIR_EH-NEXT: cir.if %[[ACTIVE1]] {
// CIR_EH-NEXT:   cir.call @_ZN5test71AD1Ev(%[[TMP_A1]]) nothrow
// CIR_EH:     %[[ACTIVE0:.*]] = cir.load align(1) %[[FLAG_A0]]
// CIR_EH-NEXT: cir.if %[[ACTIVE0]] {
// CIR_EH-NEXT:   cir.call @_ZN5test71AD1Ev(%[[TMP_A0]]) nothrow
// CIR_EH:   }
// CIR_EH:   cir.return

// Nothing special, just test it passes!
// CIR_FLAT_EH-LABEL: @_ZN5test74testEv

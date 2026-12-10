// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fcxx-exceptions -fexceptions -emit-llvm -mllvm -cir-lower-eh-carry-landingpad %s -o - | FileCheck %s --check-prefix=CARRY
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -fcxx-exceptions -fexceptions -emit-llvm %s -o - | FileCheck %s --check-prefix=DEFAULT

// With -cir-lower-eh-carry-landingpad, an exception pointer and selector
// that reach llvm.resume unchanged are resumed as the landingpad value
// itself: one phi of { ptr, i32 } where landing pads meet, and no
// extractvalue or insertvalue for the resume. Without the option, the
// lowering extracts both fields and rebuilds the value.

struct S { S(); ~S(); };
void g();

void two_pads() { S a; g(); S b; g(); }
// CARRY-LABEL: define dso_local void @_Z8two_padsv()
// CARRY:         %[[LP1:.*]] = landingpad { ptr, i32 }
// CARRY-NOT:     extractvalue
// CARRY:         %[[LP2:.*]] = landingpad { ptr, i32 }
// CARRY-NOT:     extractvalue
// CARRY:         %[[PHI:.*]] = phi { ptr, i32 } [ %[[LP2]], %{{.*}} ], [ %[[LP1]], %{{.*}} ]
// CARRY-NOT:     insertvalue
// CARRY:         resume { ptr, i32 } %[[PHI]]

// DEFAULT-LABEL: define dso_local void @_Z8two_padsv()
// DEFAULT:         phi ptr
// DEFAULT:         phi i32
// DEFAULT:         insertvalue { ptr, i32 } poison, ptr
// DEFAULT:         %[[VAL:.*]] = insertvalue { ptr, i32 }
// DEFAULT:         resume { ptr, i32 } %[[VAL]]

void one_pad() { S a; g(); }
// CARRY-LABEL: define dso_local void @_Z7one_padv()
// CARRY:         %[[LP:.*]] = landingpad { ptr, i32 }
// CARRY-NOT:     extractvalue
// CARRY:         resume { ptr, i32 } %[[LP]]

// The handler's dispatch still reads the selector, and the handler the
// exception pointer.
void catch_int() {
  S a;
  try { g(); } catch (int) { g(); }
}
// CARRY-LABEL: define dso_local void @_Z9catch_intv()
// CARRY:         %[[LP:.*]] = landingpad { ptr, i32 }
// CARRY:           catch ptr @_ZTIi
// CARRY-NEXT:    %[[EXN:.*]] = extractvalue { ptr, i32 } %[[LP]], 0
// CARRY-NEXT:    %[[SEL:.*]] = extractvalue { ptr, i32 } %[[LP]], 1
// CARRY:         icmp eq i32 %[[SEL]]
// CARRY:         call ptr @__cxa_begin_catch(
// CARRY-NOT:     insertvalue
// CARRY:         resume { ptr, i32 } %[[LP]]

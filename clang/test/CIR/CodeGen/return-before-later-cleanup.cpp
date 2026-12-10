// RUN: %clang_cc1 -triple aarch64-none-linux-android28 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: FileCheck --check-prefix=CIR --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android28 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -O1 -emit-llvm %s -o %t.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.ll %s

// A return must run only the cleanups that are active where it is. CIRGen
// routes every branch to a scope's return block through the cleanups the
// scope holds when it ends. A return taken before a later local was declared
// therefore ran that local's destructor on an object that was never
// constructed. Two shapes reached it: dead code after an if whose condition
// folds to a constant (emitted, unlike in OGCG), and a local reached through
// a label after the return, with or without an earlier local alive at the
// return. An app shipped the first one in
// `IValuePacker<std::vector<bool>>::pack`, where `if constexpr` returns
// before two locals with destructors.

struct L {
  L();
  ~L();
};
int use(const L &);

int foldedIf() {
  if (1)
    return 1;
  L l;
  return use(l);
}

// CIR-LABEL: cir.func {{.*}}@_Z8foldedIfv()
// CIR:         %[[ONE:.*]] = cir.const #cir.int<1> : !s32i
// CIR-NEXT:    cir.store %[[ONE]], %[[RETVAL:[0-9]+]] :
// CIR-NEXT:    cir.br ^[[RET:bb[0-9]+]]
// CIR-NEXT:  ^[[RET]]:
// CIR-NEXT:    %{{.*}} = cir.load %[[RETVAL]]
// CIR-NEXT:    cir.return

// LLVM-LABEL: define {{.*}}i32 @_Z8foldedIfv()
// LLVM-NEXT:    ret i32 1
// LLVM-NEXT:  }

struct V {
  V(int);
  ~V();
};

template <bool B> V pack(int x) {
  if constexpr (B) {
    return x;
  }
  L list;
  return V(use(list));
}
template V pack<true>(int);

// CIR-LABEL: cir.func {{.*}}@_Z4packILb1EE1Vi(
// CIR:         cir.call @_ZN1VC1Ei(%[[RETVAL:[0-9]+]], %{{.*}})
// CIR-NEXT:    cir.br ^[[RET:bb[0-9]+]]
// CIR-NEXT:  ^[[RET]]:
// CIR-NEXT:    %{{.*}} = cir.load %[[RETVAL]]
// CIR-NEXT:    cir.return

// LLVM-LABEL: define {{.*}}void @_Z4packILb1EE1Vi(
// LLVM-NEXT:    tail call void @_ZN1VC1Ei(
// LLVM-NEXT:    ret void
// LLVM-NEXT:  }

int returnBeforeLabel(int c) {
  if (c)
    goto later;
  return 0;
later:
  L l;
  return use(l);
}

// CIR-LABEL: cir.func {{.*}}@_Z17returnBeforeLabeli(
// CIR:         %[[ZERO:.*]] = cir.const #cir.int<0> : !s32i
// CIR-NEXT:    cir.store %[[ZERO]], %[[RETVAL:[0-9]+]] :
// CIR-NEXT:    cir.br ^[[RET:bb[0-9]+]]
// CIR-NEXT:  ^[[RET]]:
// CIR-NEXT:    %{{.*}} = cir.load %[[RETVAL]]
// CIR-NEXT:    cir.return
// CIR:         cir.label "later"
// CIR:         cir.store %{{.*}}, %[[RETVAL]] :
// CIR-NEXT:    cir.call @_ZN1LD1Ev(
// CIR-NEXT:    cir.br ^[[RET]]

// LLVM-LABEL: define {{.*}}i32 @_Z17returnBeforeLabeli(
// LLVM:         br i1 %{{.*}}, label %[[RET:[0-9]+]], label %[[LATER:[0-9]+]]
// LLVM:       {{^}}[[RET]]:
// LLVM-NEXT:    %[[V:.*]] = phi i32 {{.*}}[ 0, %{{[0-9]+}} ]
// LLVM-NEXT:    ret i32 %[[V]]
// LLVM:       {{^}}[[LATER]]:
// LLVM:         call void @_ZN1LC1Ev(

int returnWithLocalBeforeLabel(int c) {
  L first;
  if (c)
    goto later;
  return 0;
later:
  L second;
  return use(second);
}

// CIR-LABEL: cir.func {{.*}}@_Z26returnWithLocalBeforeLabeli(
// CIR:         %[[RETVAL:.*]] = cir.alloca !s32i, {{.*}} ["__retval", return_slot]
// CIR:         %[[FIRST:.*]] = cir.alloca !rec_L, {{.*}} ["first", init]
// CIR:         %[[SECOND:.*]] = cir.alloca !rec_L, {{.*}} ["second", init]
// CIR:         %[[ZERO:.*]] = cir.const #cir.int<0> : !s32i
// CIR-NEXT:    cir.store %[[ZERO]], %[[RETVAL]] :
// CIR-NEXT:    cir.call @_ZN1LD1Ev(%[[FIRST]])
// CIR-NEXT:    cir.br ^[[RET:bb[0-9]+]]
// CIR-NEXT:  ^[[RET]]:
// CIR-NEXT:    %{{.*}} = cir.load %[[RETVAL]]
// CIR-NEXT:    cir.return
// CIR:         cir.label "later"
// CIR:         cir.store %{{.*}}, %[[RETVAL]] :
// CIR-NEXT:    cir.call @_ZN1LD1Ev(%[[SECOND]])
// CIR-NEXT:    cir.call @_ZN1LD1Ev(%[[FIRST]])
// CIR-NEXT:    cir.br ^[[RET]]

// LLVM-LABEL: define {{.*}}i32 @_Z26returnWithLocalBeforeLabeli(
// LLVM:         %[[FIRST:.*]] = alloca %struct.L
// LLVM:         br i1 %{{.*}}, label %[[RET:[0-9]+]], label %[[LATER:[0-9]+]]
// LLVM:       {{^}}[[RET]]:
// LLVM-NEXT:    %{{.*}} = phi i32 {{.*}}[ 0, %{{[0-9]+}} ]
// LLVM-NEXT:    call void @_ZN1LD1Ev(ptr {{.*}}%[[FIRST]])
// LLVM-NEXT:    call void @llvm.lifetime.end.p0(ptr {{.*}}%[[FIRST]])
// LLVM-NEXT:    ret i32

// A condition that folds through `||`, reduced from boost geometry's
// `return_if_one_input_is_empty` for an intersection, which once shipped
// miscompiled: the return path destroyed a `std::deque` and two `std::map`
// locals that were never constructed.
enum overlay_type { overlay_union, overlay_intersection, overlay_difference };
bool isEmpty(int);

template <overlay_type Type> int returnIfOneInputIsEmpty(int geometry, int out) {
  if (Type == overlay_intersection ||
      (Type == overlay_difference && isEmpty(geometry)))
    return out;
  L empty;
  L allOfOneOfThem;
  use(empty);
  L rings;
  return use(rings) + use(allOfOneOfThem);
}
template int returnIfOneInputIsEmpty<overlay_intersection>(int, int);

// CIR-LABEL: cir.func {{.*}}@_Z23returnIfOneInputIsEmptyIL12overlay_type1EEiii(
// CIR:         %[[OUT:.*]] = cir.alloca !s32i, {{.*}} ["out", init]
// CIR:         %[[RETVAL:.*]] = cir.alloca !s32i, {{.*}} ["__retval", return_slot]
// CIR:         %[[V:.*]] = cir.load {{.*}}%[[OUT]] :
// CIR-NEXT:    cir.store %[[V]], %[[RETVAL]] :
// CIR-NEXT:    cir.br ^[[RET:bb[0-9]+]]
// CIR-NEXT:  ^[[RET]]:
// CIR-NEXT:    %{{.*}} = cir.load %[[RETVAL]]
// CIR-NEXT:    cir.return

// LLVM-LABEL: define {{.*}}i32 @_Z23returnIfOneInputIsEmptyIL12overlay_type1EEiii(
// LLVM-NEXT:    ret i32 %{{[0-9]+}}
// LLVM-NEXT:  }

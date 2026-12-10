// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -fclangir -emit-llvm %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s --check-prefix=A64
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=A64
// RUN: %clang_cc1 -triple thumbv7-linux-androideabi21 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -fclangir -emit-llvm %s -o %t-cir-v7.ll
// RUN: FileCheck --input-file=%t-cir-v7.ll %s --check-prefix=V7
// RUN: %clang_cc1 -triple thumbv7-linux-androideabi21 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -emit-llvm %s -o %t-v7.ll
// RUN: FileCheck --input-file=%t-v7.ll %s --check-prefix=V7
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -fclangir -emit-llvm %s -o %t-cir-x86.ll
// RUN: FileCheck --input-file=%t-cir-x86.ll %s --check-prefix=X86
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -emit-llvm %s -o %t-x86.ll
// RUN: FileCheck --input-file=%t-x86.ll %s --check-prefix=X86
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -fclangir -emit-llvm \
// RUN:   -debug-info-kind=constructor -dwarf-version=4 %s -o %t-g.ll
// RUN: FileCheck --input-file=%t-g.ll %s --check-prefix=A64

// A thunk that adjusts `this` and returns a complex value returns the
// callee's result directly, as it does a scalar: startThunk gives it no
// return slot to store the value through. CIRGen asserted in
// Address::getPointer here. The thunks lower to classic CodeGen's
// signatures: complex results in registers on AArch64 and x86-64, through
// sret on armv7; a variadic method's thunk calls with musttail; a virtual
// base's thunk adjusts by a vcall offset. A covariant-return thunk cannot
// return a complex value: only pointers and references to classes are
// covariant.

struct A {
  virtual _Complex float f();
  virtual _Complex double d();
  virtual _Complex int i();
  virtual _Complex long double ld();
  virtual _Complex float va(int, ...);
  virtual _Complex float arg(_Complex float x, _Complex double y);
};
struct B { virtual void g(); };
struct C : B, A {
  _Complex float f() override;
  _Complex double d() override;
  _Complex int i() override;
  _Complex long double ld() override;
  _Complex float va(int, ...) override;
  _Complex float arg(_Complex float x, _Complex double y) override;
};
_Complex float C::f() { return {1.0f, 2.0f}; }
_Complex double C::d() { return {1.0, 2.0}; }
_Complex int C::i() { return {1, 2}; }
_Complex long double C::ld() { return {1.0L, 2.0L}; }
_Complex float C::va(int, ...) { return {3.0f, 4.0f}; }
_Complex float C::arg(_Complex float x, _Complex double y) {
  return x + (_Complex float)y;
}

// A virtual base: the thunk adjusts by a vcall offset.
struct V { virtual _Complex float vf(); virtual _Complex double vd(); };
struct W : virtual V {
  _Complex float vf() override;
  _Complex double vd() override;
};
_Complex float W::vf() { return {5.0f, 6.0f}; }
_Complex double W::vd() { return {5.0, 6.0}; }

// Complex members of a returned record (an HFA on AArch64): an aggregate.
struct H { _Complex float a, b; };
struct HA { virtual H h(); };
struct HC : B, HA { H h() override; };
H HC::h() { return {{1.0f, 2.0f}, {3.0f, 4.0f}}; }

// CIR-LABEL: cir.func {{.*}}@_ZThn8_N1C1fEv(
// CIR:         %[[F:.*]] = cir.call tail @_ZN1C1fEv(%{{.*}}) : (!cir.ptr<!rec_C>) -> !cir.complex<!cir.float>
// CIR-NEXT:    cir.return %[[F]] : !cir.complex<!cir.float>
// CIR-LABEL: cir.func {{.*}}@_ZThn8_N1C1dEv(
// CIR:         %[[D:.*]] = cir.call tail @_ZN1C1dEv(%{{.*}}) : (!cir.ptr<!rec_C>) -> !cir.complex<!cir.double>
// CIR-NEXT:    cir.return %[[D]] : !cir.complex<!cir.double>
// CIR-LABEL: cir.func {{.*}}@_ZThn8_N1C1iEv(
// CIR:         %[[I:.*]] = cir.call tail @_ZN1C1iEv(%{{.*}}) : (!cir.ptr<!rec_C>) -> !cir.complex<!s32i>
// CIR-NEXT:    cir.return %[[I]] : !cir.complex<!s32i>
// CIR-LABEL: cir.func {{.*}}@_ZThn8_N1C2ldEv(
// CIR:         cir.return %{{.*}} : !cir.complex<!cir.long_double<!cir.f128>>
// CIR-LABEL: cir.func {{.*}}@_ZTv0_n24_N1W2vfEv(
// CIR:         cir.return %{{.*}} : !cir.complex<!cir.float>

// A64-LABEL: define dso_local noundef { float, float } @_ZThn8_N1C1fEv(ptr noundef %{{.*}})
// A64-LABEL: define dso_local noundef { double, double } @_ZThn8_N1C1dEv(ptr noundef %{{.*}})
// A64-LABEL: define dso_local noundef i64 @_ZThn8_N1C1iEv(ptr noundef %{{.*}})
// A64-LABEL: define dso_local noundef { fp128, fp128 } @_ZThn8_N1C2ldEv(ptr noundef %{{.*}})
// A64-LABEL: define dso_local noundef { float, float } @_ZThn8_N1C2vaEiz(ptr noundef %{{.*}}, i32 noundef %{{.*}}, ...)
// A64-LABEL: define dso_local noundef { float, float } @_ZThn8_N1C3argECfCd(ptr noundef %{{.*}}, [2 x float] noundef alignstack(8) %{{.*}}, [2 x double] noundef alignstack(8) %{{.*}})
// A64-LABEL: define dso_local noundef { float, float } @_ZTv0_n24_N1W2vfEv(ptr noundef %{{.*}})
// A64-LABEL: define dso_local noundef { double, double } @_ZTv0_n32_N1W2vdEv(ptr noundef %{{.*}})
// A64-LABEL: define dso_local %{{.*}}H{{.*}} @_ZThn8_N2HC1hEv(ptr noundef %{{.*}})

// V7-LABEL: define dso_local void @_ZThn4_N1C1fEv(ptr dead_on_unwind noalias writable sret({ float, float }) align 4 %{{.*}}, ptr noundef %{{.*}})
// V7-LABEL: define dso_local void @_ZThn4_N1C1dEv(ptr dead_on_unwind noalias writable sret({ double, double }) align 8 %{{.*}}, ptr noundef %{{.*}})
// V7-LABEL: define dso_local void @_ZThn4_N1C1iEv(ptr dead_on_unwind noalias writable sret({ i32, i32 }) align 4 %{{.*}}, ptr noundef %{{.*}})
// V7-LABEL: define dso_local void @_ZThn4_N1C2ldEv(ptr dead_on_unwind noalias writable sret({ double, double }) align 8 %{{.*}}, ptr noundef %{{.*}})
// V7-LABEL: define dso_local void @_ZThn4_N1C2vaEiz(ptr dead_on_unwind noalias writable sret({ float, float }) align 4 %{{.*}}, ptr noundef nonnull align 4 dereferenceable(8) %{{.*}}, i32 noundef %{{.*}}, ...)
// V7-LABEL: define dso_local void @_ZThn4_N1C3argECfCd(ptr dead_on_unwind noalias writable sret({ float, float }) align 4 %{{.*}}, ptr noundef %{{.*}}, [2 x i32] noundef %{{.*}}, [2 x i64] noundef %{{.*}})
// V7-LABEL: define dso_local void @_ZTv0_n12_N1W2vfEv(ptr dead_on_unwind noalias writable sret({ float, float }) align 4 %{{.*}}, ptr noundef %{{.*}})
// V7-LABEL: define dso_local void @_ZTv0_n16_N1W2vdEv(ptr dead_on_unwind noalias writable sret({ double, double }) align 8 %{{.*}}, ptr noundef %{{.*}})
// V7-LABEL: define dso_local void @_ZThn4_N2HC1hEv(ptr dead_on_unwind noalias writable sret(%{{.*}}H{{.*}}) align 4 %{{.*}}, ptr noundef %{{.*}})

// X86-LABEL: define dso_local noundef <2 x float> @_ZThn8_N1C1fEv(ptr noundef %{{.*}})
// X86-LABEL: define dso_local noundef { double, double } @_ZThn8_N1C1dEv(ptr noundef %{{.*}})
// X86-LABEL: define dso_local noundef i64 @_ZThn8_N1C1iEv(ptr noundef %{{.*}})
// X86-LABEL: define dso_local noundef { x86_fp80, x86_fp80 } @_ZThn8_N1C2ldEv(ptr noundef %{{.*}})
// X86-LABEL: define dso_local noundef <2 x float> @_ZThn8_N1C2vaEiz(ptr noundef %{{.*}}, i32 noundef %{{.*}}, ...)
// X86-LABEL: define dso_local noundef <2 x float> @_ZThn8_N1C3argECfCd(ptr noundef %{{.*}}, <2 x float> noundef %{{.*}}, double noundef %{{.*}}, double noundef %{{.*}})
// X86-LABEL: define dso_local noundef <2 x float> @_ZTv0_n24_N1W2vfEv(ptr noundef %{{.*}})
// X86-LABEL: define dso_local noundef { double, double } @_ZTv0_n32_N1W2vdEv(ptr noundef %{{.*}})
// X86-LABEL: define dso_local { <2 x float>, <2 x float> } @_ZThn8_N2HC1hEv(ptr noundef %{{.*}})

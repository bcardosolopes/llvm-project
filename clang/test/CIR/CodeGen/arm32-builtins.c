// RUN: %clang_cc1 -triple armv8.2a-none-linux-androideabi24 -target-feature +neon -target-feature +fp16 -target-feature +fullfp16 -target-feature +dotprod -target-abi aapcs-linux -mfloat-abi softfp -ffreestanding -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple armv8.2a-none-linux-androideabi24 -target-feature +neon -target-feature +fp16 -target-feature +fullfp16 -target-feature +dotprod -target-abi aapcs-linux -mfloat-abi softfp -ffreestanding -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM

// 32-bit ARM builtins that the armv7 Android builds use: the exclusive
// monitor, the hint and debug instructions, __clear_cache, and NEON
// directed rounding, fp16 arithmetic, fp16 conversion and dot product.
// ClangIR must call the same LLVM intrinsics as classic CodeGen.

#include <arm_neon.h>

// LLVM-LABEL: define {{.*}} i32 @ldrex(
// LLVM: call i32 @llvm.arm.ldrex.p0(ptr elementtype(i32) %{{.*}})
int ldrex(int *p) { return __builtin_arm_ldrex(p); }

// LLVM-LABEL: define {{.*}} i32 @strex(
// LLVM: call i32 @llvm.arm.strex.p0(i32 %{{.*}}, ptr elementtype(i32) %{{.*}})
int strex(int v, int *p) { return __builtin_arm_strex(v, p); }

// LLVM-LABEL: define {{.*}} i64 @ldrexd(
// LLVM: call { i32, i32 } @llvm.arm.ldrexd(ptr %{{.*}})
long long ldrexd(long long *p) { return __builtin_arm_ldrexd(p); }

// LLVM-LABEL: define {{.*}} i32 @strexd(
// LLVM: call i32 @llvm.arm.strexd(i32 %{{.*}}, i32 %{{.*}}, ptr %{{.*}})
int strexd(long long v, long long *p) { return __builtin_arm_strexd(v, p); }

// LLVM-LABEL: define {{.*}} void @clrex(
// LLVM: call void @llvm.arm.clrex()
void clrex(void) { __builtin_arm_clrex(); }

// LLVM-LABEL: define {{.*}} void @yield(
// LLVM: call void @llvm.arm.hint(i32 1)
void yield(void) { __builtin_arm_yield(); }

// LLVM-LABEL: define {{.*}} void @dbg(
// LLVM: call void @llvm.arm.dbg(i32 3)
void dbg(void) { __builtin_arm_dbg(3); }

// LLVM-LABEL: define {{.*}} void @clear_cache(
// LLVM: call void @__clear_cache(ptr %{{.*}}, ptr %{{.*}})
void clear_cache(char *b, char *e) { __clear_cache(b, e); }

// LLVM-LABEL: define {{.*}} <4 x float> @rndp(
// LLVM: call <4 x float> @llvm.ceil.v4f32(<4 x float> %{{.*}})
float32x4_t rndp(float32x4_t a) { return vrndpq_f32(a); }

// LLVM-LABEL: define {{.*}} <4 x float> @rndn(
// LLVM: call <4 x float> @llvm.roundeven.v4f32(<4 x float> %{{.*}})
float32x4_t rndn(float32x4_t a) { return vrndnq_f32(a); }

// LLVM-LABEL: define {{.*}} <8 x half> @minh(
// LLVM: call <8 x half> @llvm.arm.neon.vmins.v8f16(<8 x half> %{{.*}}, <8 x half> %{{.*}})
float16x8_t minh(float16x8_t a, float16x8_t b) { return vminq_f16(a, b); }

// LLVM-LABEL: define {{.*}} <4 x half> @cvt_f16(
// LLVM: call <4 x i16> @llvm.arm.neon.vcvtfp2hf(<4 x float> %{{.*}})
float16x4_t cvt_f16(float32x4_t a) { return vcvt_f16_f32(a); }

// LLVM-LABEL: define {{.*}} <4 x float> @cvt_f32(
// LLVM: call <4 x float> @llvm.arm.neon.vcvthf2fp(<4 x i16> %{{.*}})
float32x4_t cvt_f32(float16x4_t a) { return vcvt_f32_f16(a); }

// LLVM-LABEL: define {{.*}} <4 x i32> @dot(
// LLVM: call <4 x i32> @llvm.arm.neon.udot.v4i32.v16i8(<4 x i32> %{{.*}}, <16 x i8> %{{.*}}, <16 x i8> %{{.*}})
uint32x4_t dot(uint32x4_t acc, uint8x16_t a, uint8x16_t b) {
  return vdotq_u32(acc, a, b);
}

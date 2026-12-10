// With -arm-lowest-architecture, ARM and Thumb units of several
// architectures link to a module of the oldest architecture's triple,
// whichever input it came from; a linkonce function keeps the oldest
// architecture's copy; and each unit's module asm is assembled in its own
// instruction set and architecture. Without it, the earlier input's triple
// and copy are kept, as LLVM's IR mover keeps them, and armv7 code gets
// armv8 instructions.
//
// REQUIRES: arm-registered-target
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple armv8.2a-none-linux-android26 -target-feature +neon \
// RUN:   -target-feature +fullfp16 -fclangir -emit-cir -O1 -I %t \
// RUN:   %t/fp16.cpp -o %t/fp16.cir
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 -I %t %t/v7.cpp -o %t/v7.cir
// RUN: %clang_cc1 -triple armv6-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 -x c %t/v6.c -o %t/v6.cir
//
// Without the option, the armv8.2a unit first: an armv8.2a module, whose
// armv7 Thumb code divides with sdiv, and whose inline function is the
// armv8.2a unit's ARM copy.
// RUN: cir-link %t/fp16.cir %t/v7.cir --emit-llvm --emit-llvm-text \
// RUN:   -o %t/first.ll
// RUN: FileCheck %s --check-prefix=FIRST-LL --input-file=%t/first.ll
// RUN: %clang_cc1 -triple armv8.2a-none-linux-android26 -O2 -S -x ir \
// RUN:   %t/first.ll -o - 2>/dev/null | FileCheck %s --check-prefix=FIRST-S
// FIRST-LL: target triple = "armv8.2a-none-linux-android26"
// FIRST-LL: define linkonce_odr {{.*}}@_Z3mixjj({{.*}} #[[M:[0-9]+]]
// FIRST-LL: attributes #[[M]] = {{.*}}"target-features"="+armv8.2-a,{{.*}}-thumb-mode
// FIRST-S: .thumb_func
// FIRST-S-NEXT: qdiv:
// FIRST-S: sdiv
//
// With it, in both orders: a thumbv7 module, armv7 division through
// `__aeabi_idiv`, the armv7 unit's Thumb copy of the inline function, the
// fp16 kernel still ARM code of armv8.2-a, and the armv8.2a unit's asm in
// its own instruction set and architecture.
// RUN: cir-link --arm-lowest-architecture %t/fp16.cir %t/v7.cir -o - \
// RUN:   | FileCheck %s --check-prefix=LOW
// RUN: cir-link --arm-lowest-architecture %t/fp16.cir %t/v7.cir --emit-llvm \
// RUN:   --emit-llvm-text -o %t/low.ll
// RUN: FileCheck %s --check-prefix=LOW-LL --input-file=%t/low.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -O2 -S -x ir \
// RUN:   %t/low.ll -o - 2>/dev/null | FileCheck %s --check-prefix=LOW-S
// RUN: cir-link --arm-lowest-architecture %t/v7.cir %t/fp16.cir -o - \
// RUN:   | FileCheck %s --check-prefix=LOW2
// RUN: cir-link --arm-lowest-architecture %t/v7.cir %t/fp16.cir --emit-llvm \
// RUN:   --emit-llvm-text -o %t/low2.ll
// RUN: FileCheck %s --check-prefix=LOW-LL --input-file=%t/low2.ll
// LOW: cir.module_asm = [".arch armv8.2-a\0A.fpu crypto-neon-fp-armv8", ".text\0A.balign 4\0A.arm", ".globl top_fp16\0Atop_fp16: bx lr", ".arch armv7-a\0A.fpu neon", ".text\0A.balign 2\0A.thumb", ".globl top_v7\0Atop_v7: movw r0, #1\0A bx lr", ".arch armv8.2-a\0A.fpu crypto-neon-fp-armv8", ".text\0A.balign 4\0A.arm", ".arch armv7-a\0A.fpu neon", ".text\0A.balign 2\0A.thumb"]
// LOW-SAME: cir.triple = "thumbv7-none-linux-android26"
// LOW2: cir.module_asm = [".globl top_v7\0Atop_v7: movw r0, #1\0A bx lr", ".arch armv8.2-a\0A.fpu crypto-neon-fp-armv8", ".text\0A.balign 4\0A.arm", ".globl top_fp16\0Atop_fp16: bx lr", ".arch armv7-a\0A.fpu neon", ".text\0A.balign 2\0A.thumb"]
// LOW2-SAME: cir.triple = "thumbv7-none-linux-android26"
// LOW-LL: target triple = "thumbv7-none-linux-android26"
// LOW-LL: define linkonce_odr {{.*}}@_Z3mixjj({{.*}} #[[M:[0-9]+]]
// LOW-LL: attributes #[[M]] = {{.*}}"target-features"="+armv7-a,{{.*}}+thumb-mode
// LOW-S: .type f16_vdiv,%function
// LOW-S-NEXT: .code 32
// LOW-S-NEXT: f16_vdiv:
// LOW-S: vdiv.f16
// LOW-S: .thumb_func
// LOW-S-NEXT: qdiv:
// LOW-S-NOT: sdiv
// LOW-S: __aeabi_idiv
//
// An armv6 unit first: an armv6 module, in which the armv7 unit's Thumb2 asm
// assembles in its own architecture. Without the option it does not.
// RUN: cir-link --arm-lowest-architecture %t/v6.cir %t/v7.cir -o - \
// RUN:   | FileCheck %s --check-prefix=V6
// RUN: cir-link --arm-lowest-architecture %t/v6.cir %t/v7.cir --emit-llvm \
// RUN:   -o %t/v6.bc
// RUN: %clang_cc1 -triple armv6-none-linux-android26 -O2 -emit-obj -x ir \
// RUN:   %t/v6.bc -o /dev/null
// RUN: cir-link %t/v6.cir %t/v7.cir --emit-llvm --emit-llvm-text \
// RUN:   -o %t/v6-first.ll
// RUN: not %clang_cc1 -triple armv6-none-linux-android26 -O2 -emit-obj -x ir \
// RUN:   %t/v6-first.ll -o /dev/null 2>&1 | FileCheck %s --check-prefix=V6-FIRST
// V6: cir.module_asm = [".globl top_v6\0Atop_v6: bx lr", ".arch armv7-a\0A.fpu neon", ".text\0A.balign 2\0A.thumb", ".globl top_v7\0Atop_v7: movw r0, #1\0A bx lr", ".arch armv6\0A.fpu vfpv2", ".text\0A.balign 4\0A.arm"]
// V6-SAME: cir.triple = "armv6-none-linux-android26"
// V6-FIRST: instruction requires: armv8m.base
//
// At one version the base architecture is older than its variants: an
// armv7ve unit first still gives a thumbv7 module, whose armv7 code has no
// hardware divide.
// RUN: %clang_cc1 -triple armv7ve-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 -x c %t/v6.c -o %t/ve.cir
// RUN: cir-link --arm-lowest-architecture %t/ve.cir %t/v7.cir -o - \
// RUN:   | FileCheck %s --check-prefix=VE
// VE: cir.triple = "thumbv7-none-linux-android26"
//
// A vtable follows the rank as functions do: the armv8.2a unit, built without
// exceptions, names its own copies of the inline functions
// (`.cirlink.noexcept`), and armv7 code calling through its vtable would run
// armv8.2-a code.
// RUN: %clang --target=armv7a-linux-androideabi26 -march=armv8.2-a+fp16 -marm \
// RUN:   -mfpu=neon-fp-armv8 -mfloat-abi=softfp -fclangir -fclangir-fat-objects \
// RUN:   -O1 -fno-exceptions -fvisibility-inlines-hidden -I %t -c %t/fbox.cpp \
// RUN:   -o %t/fbox.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mthumb -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -fvisibility-inlines-hidden -I %t \
// RUN:   -c %t/vbox.cpp -o %t/vbox.o
// RUN: cir-link %t/fbox.o %t/vbox.o --emit-llvm --emit-llvm-text -o %t/box.ll
// RUN: FileCheck %s --check-prefix=BOX-FIRST --input-file=%t/box.ll
// RUN: cir-link --arm-lowest-architecture %t/fbox.o %t/vbox.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/box-low.ll
// RUN: FileCheck %s --check-prefix=BOX-LOW --input-file=%t/box-low.ll
// BOX-FIRST: @_ZTV3Box = {{.*}}@_ZNK3Box3getEv.cirlink.noexcept
// BOX-LOW: @_ZTV3Box = {{.*}}@_ZNK3Box3getEv,
//
// With --merge-no-exceptions-inlines too, the -fno-exceptions copy of an
// inline function stays apart from the exception-enabled definition when the
// definition may run instructions that a caller of the copy lacks. The
// `target-features` and `target-cpu` of the two functions decide. The armv7
// caller keeps its own armv7 copy, which divides through `__aeabi_idiv`; the
// definition divides with sdiv. The definition is armv8.2-a, in both input
// orders; armv7 for cortex-a15, which has hardware divide; or armv8.2-a from
// an earlier link with an armv7 unit, which gave its module a thumbv7 triple.
// RUN: %clang --target=armv7a-linux-androideabi26 -march=armv8.2-a+fp16 -marm \
// RUN:   -mfpu=neon-fp-armv8 -mfloat-abi=softfp -fclangir -fclangir-fat-objects \
// RUN:   -O1 -I %t -c %t/qeh.cpp -o %t/qeh82.o
// RUN: %clang --target=armv7a-linux-androideabi26 -march=armv8.2-a+fp16 -marm \
// RUN:   -mfpu=neon-fp-armv8 -mfloat-abi=softfp -fclangir -fclangir-fat-objects \
// RUN:   -O1 -fno-exceptions -I %t -c %t/qnoeh.cpp -o %t/qnoeh82.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mthumb -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -I %t -c %t/qeh.cpp -o %t/qeh7.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mthumb -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -fno-exceptions -I %t \
// RUN:   -c %t/qnoeh.cpp -o %t/qnoeh7.o
// RUN: %clang --target=armv7a-linux-androideabi26 -marm -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -I %t -c %t/qeh.cpp -o %t/qeh7arm.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mcpu=cortex-a15 -mthumb \
// RUN:   -mfloat-abi=softfp -fclangir -fclangir-fat-objects -O1 -I %t \
// RUN:   -c %t/qeh.cpp -o %t/qeha15.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mcpu=cortex-a9 -mthumb \
// RUN:   -mfloat-abi=softfp -fclangir -fclangir-fat-objects -O1 -I %t \
// RUN:   -c %t/qeh.cpp -o %t/qeha9.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mcpu=cortex-a9 -mthumb \
// RUN:   -mfloat-abi=softfp -fclangir -fclangir-fat-objects -O1 -fno-exceptions \
// RUN:   -I %t -c %t/qnoeh.cpp -o %t/qnoeha9.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mthumb -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -c %t/v7only.cpp -o %t/v7only.o
// RUN: cir-link --arm-lowest-architecture %t/qeh82.o %t/v7only.o \
// RUN:   -o %t/stage1.cir
//
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7.o %t/qeh82.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-apart.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: FileCheck %s --check-prefixes=Q-APART,Q-APART-V82 \
// RUN:   --input-file=%t/q-apart.ll
// RUN: FileCheck %s --check-prefix=Q-CALL --input-file=%t/q-apart.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -O2 -S -x ir \
// RUN:   %t/q-apart.ll -o %t/q-apart.s 2>/dev/null
// RUN: FileCheck %s --check-prefix=Q-COPY-S --input-file=%t/q-apart.s
// RUN: FileCheck %s --check-prefix=Q-DEF-S --input-file=%t/q-apart.s
//
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qeh82.o %t/qnoeh7.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-apart2.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: FileCheck %s --check-prefixes=Q-APART,Q-APART-V82 \
// RUN:   --input-file=%t/q-apart2.ll
// RUN: FileCheck %s --check-prefix=Q-CALL --input-file=%t/q-apart2.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -O2 -S -x ir \
// RUN:   %t/q-apart2.ll -o %t/q-apart2.s 2>/dev/null
// RUN: FileCheck %s --check-prefix=Q-COPY-S --input-file=%t/q-apart2.s
// RUN: FileCheck %s --check-prefix=Q-DEF-S --input-file=%t/q-apart2.s
//
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7.o %t/qeha15.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-a15.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: FileCheck %s --check-prefixes=Q-APART,Q-APART-A15 \
// RUN:   --input-file=%t/q-a15.ll
// RUN: FileCheck %s --check-prefix=Q-CALL --input-file=%t/q-a15.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -O2 -S -x ir \
// RUN:   %t/q-a15.ll -o %t/q-a15.s 2>/dev/null
// RUN: FileCheck %s --check-prefix=Q-COPY-S --input-file=%t/q-a15.s
// RUN: FileCheck %s --check-prefix=Q-DEF-S --input-file=%t/q-a15.s
//
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/stage1.cir %t/qnoeh7.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-two.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: FileCheck %s --check-prefixes=Q-APART,Q-APART-V82 \
// RUN:   --input-file=%t/q-two.ll
// RUN: FileCheck %s --check-prefix=Q-CALL --input-file=%t/q-two.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -O2 -S -x ir \
// RUN:   %t/q-two.ll -o %t/q-two.s 2>/dev/null
// RUN: FileCheck %s --check-prefix=Q-COPY-S --input-file=%t/q-two.s
// RUN: FileCheck %s --check-prefix=Q-DEF-S --input-file=%t/q-two.s
//
// Q-APART-COUNT: 0 -fno-exceptions copies merged, 1 -fno-exceptions copies kept apart
// Q-APART-DAG: define linkonce_odr hidden {{.*}}@_Z1qii.cirlink.noexcept({{.*}} #[[QN:[0-9]+]]
// Q-APART-DAG: define linkonce_odr hidden {{.*}}@_Z1qii({{.*}} #[[QE:[0-9]+]]
// Q-APART-DAG: invoke {{.*}}@_Z1qii(
// Q-APART-DAG: attributes #[[QN]] = {{.*}}"target-cpu"="generic" "target-features"="+armv7-a,
// Q-APART-V82-DAG: attributes #[[QE]] = {{.*}}"target-features"="+armv8.2-a,
// Q-APART-A15-DAG: attributes #[[QE]] = {{.*}}"target-cpu"="cortex-a15" "target-features"="+armv7-a,{{.*}},+hwdiv-arm,
// Q-CALL-LABEL: define dso_local {{.*}}@_Z11noeh_callerii(
// Q-CALL-NEXT: call {{.*}}@_Z1qii.cirlink.noexcept(
// Q-COPY-S-LABEL: {{^}}_Z1qii.cirlink.noexcept:
// Q-COPY-S-NOT: sdiv
// Q-COPY-S-NOT: .fnend
// Q-COPY-S: __aeabi_idiv
// Q-DEF-S-LABEL: {{^}}_Z1qii:
// Q-DEF-S-NOT: .fnend
// Q-DEF-S: sdiv
//
// A definition for a CPU other than `generic` stays apart from a copy for
// another CPU even with the same features: the CPU implies more (cortex-a9's
// `mp`).
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7.o %t/qeha9.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-a9.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: FileCheck %s --check-prefix=Q-CALL --input-file=%t/q-a9.ll
//
// Where a function has no `target-features`, the architectures of the two
// inputs' triples decide.
// RUN: %clang_cc1 -triple armv8.2a-none-linux-android26 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir -O1 -I %t %t/qeh.cpp -o - \
// RUN:   | sed -e 's/, "target-features" = "[^"]*"//g' > %t/qeh82-nf.cir
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir -O1 -I %t %t/qeh.cpp -o - \
// RUN:   | sed -e 's/, "target-features" = "[^"]*"//g' > %t/qeh7-nf.cir
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 -I %t %t/qnoeh.cpp -o - \
// RUN:   | sed -e 's/, "target-features" = "[^"]*"//g' \
// RUN:       -e '/^module /s/attributes {/attributes {cir.no_cxx_exceptions, /' \
// RUN:   > %t/qnoeh7-nf.cir
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7-nf.cir %t/qeh82-nf.cir --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-nf.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: FileCheck %s --check-prefix=Q-CALL --input-file=%t/q-nf.ll
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7-nf.cir %t/qeh7-nf.cir -o %t/q-nf7.cir \
// RUN:   2>&1 | FileCheck %s --check-prefix=Q-MERGED-COUNT
//
// With `target-features` on one side only, the CPU still decides, and so does
// a feature of the copy that restricts code generation: a cortex-a15
// definition and a `+strict-align` copy keep the copy apart.
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -target-cpu cortex-a15 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir -O1 -I %t \
// RUN:   %t/qeh.cpp -o %t/qeha15-cc1.cir
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 \
// RUN:   -target-feature +strict-align -fclangir -emit-cir -O1 -I %t \
// RUN:   %t/qnoeh.cpp -o - \
// RUN:   | sed -e '/^module /s/attributes {/attributes {cir.no_cxx_exceptions, /' \
// RUN:   > %t/qnoeh7sa-cc1.cir
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7-nf.cir %t/qeha15-cc1.cir \
// RUN:   -o %t/q-nf-a15.cir 2>&1 | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7sa-cc1.cir %t/qeh7-nf.cir \
// RUN:   -o %t/q-nf-sa.cir 2>&1 | FileCheck %s --check-prefix=Q-APART-COUNT
//
// A copy from a triple without an architecture version, which `-cc1` can
// give, is judged by the features too and stays apart from an armv8.2-a
// definition. Two such units merge.
// RUN: %clang_cc1 -triple arm-none-linux-android26 -fclangir -emit-cir -O1 \
// RUN:   -I %t %t/qnoeh.cpp -o - \
// RUN:   | sed -e '/^module /s/attributes {/attributes {cir.no_cxx_exceptions, /' \
// RUN:   > %t/qnoeh-vl.cir
// RUN: %clang_cc1 -triple armv8.2a-none-linux-android26 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir -O1 -I %t %t/qeh.cpp \
// RUN:   -o %t/qeh82-cc1.cir
// RUN: %clang_cc1 -triple arm-none-linux-android26 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir -O1 -I %t %t/qeh.cpp -o %t/qeh-vl.cir
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh-vl.cir %t/qeh82-cc1.cir \
// RUN:   -o %t/q-vl.cir 2>&1 | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh-vl.cir %t/qeh-vl.cir -o %t/q-vl2.cir \
// RUN:   2>&1 | FileCheck %s --check-prefix=Q-MERGED-COUNT
//
// Only an A-profile architecture includes the older ones. A v8-M Baseline
// copy stays apart from a v7-M definition, whose Thumb-2 code v8-M Baseline
// lacks. Two v8-M Baseline units merge.
// RUN: %clang_cc1 -triple thumbv8m.base-none-eabi -fclangir -emit-cir -O1 \
// RUN:   -I %t %t/qnoeh.cpp -o - \
// RUN:   | sed -e '/^module /s/attributes {/attributes {cir.no_cxx_exceptions, /' \
// RUN:   > %t/qnoeh-v8mb.cir
// RUN: %clang_cc1 -triple thumbv7m-none-eabi -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -O1 -I %t %t/qeh.cpp -o %t/qeh-v7m.cir
// RUN: %clang_cc1 -triple thumbv8m.base-none-eabi -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir -O1 -I %t %t/qeh.cpp \
// RUN:   -o %t/qeh-v8mb.cir
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh-v8mb.cir %t/qeh-v7m.cir \
// RUN:   -o %t/q-m.cir 2>&1 | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh-v8mb.cir %t/qeh-v8mb.cir \
// RUN:   -o %t/q-m2.cir 2>&1 | FileCheck %s --check-prefix=Q-MERGED-COUNT
//
// A copy built with a feature that restricts code generation stays apart from
// a definition built without it, in both input orders. The caller of a
// `+strict-align` copy keeps that copy, which loads the word byte by byte;
// the definition loads it with one `ldr`. A `+reserve-r9` copy stays apart
// too. The same restriction on both sides merges, and so does a restriction
// on the definition alone.
// RUN: %clang --target=armv7a-linux-androideabi26 -mthumb -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -I %t -c %t/ueh.cpp -o %t/ueh7.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mthumb -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -mno-unaligned-access -I %t \
// RUN:   -c %t/ueh.cpp -o %t/ueh7sa.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mthumb -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -fno-exceptions -I %t \
// RUN:   -c %t/unoeh.cpp -o %t/unoeh7.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mthumb -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -fno-exceptions \
// RUN:   -mno-unaligned-access -I %t -c %t/unoeh.cpp -o %t/unoeh7sa.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mthumb -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -ffixed-r9 -I %t \
// RUN:   -c %t/qeh.cpp -o %t/qeh7r9.o
// RUN: %clang --target=armv7a-linux-androideabi26 -mthumb -mfloat-abi=softfp \
// RUN:   -fclangir -fclangir-fat-objects -O1 -fno-exceptions -ffixed-r9 -I %t \
// RUN:   -c %t/qnoeh.cpp -o %t/qnoeh7r9.o
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/unoeh7sa.o %t/ueh7.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/u-apart.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: FileCheck %s --check-prefix=U-IR --input-file=%t/u-apart.ll
// RUN: FileCheck %s --check-prefix=U-CALL --input-file=%t/u-apart.ll
// RUN: %clang_cc1 -triple thumbv7-none-linux-android26 -O2 -S -x ir \
// RUN:   %t/u-apart.ll -o %t/u-apart.s 2>/dev/null
// RUN: FileCheck %s --check-prefix=U-COPY-S --input-file=%t/u-apart.s
// RUN: FileCheck %s --check-prefix=U-DEF-S --input-file=%t/u-apart.s
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/ueh7.o %t/unoeh7sa.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/u-apart2.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: FileCheck %s --check-prefix=U-CALL --input-file=%t/u-apart2.ll
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7r9.o %t/qeh7.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-r9.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: FileCheck %s --check-prefix=Q-CALL --input-file=%t/q-r9.ll
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qeh7.o %t/qnoeh7r9.o -o %t/q-r9-2.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-APART-COUNT
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/unoeh7sa.o %t/ueh7sa.o -o %t/u-both.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-MERGED-COUNT
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/unoeh7.o %t/ueh7sa.o -o %t/u-def.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-MERGED-COUNT
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7r9.o %t/qeh7r9.o -o %t/q-r9-both.cir \
// RUN:   2>&1 | FileCheck %s --check-prefix=Q-MERGED-COUNT
// U-IR-DAG: define linkonce_odr hidden {{.*}}@_Z1uPKc.cirlink.noexcept({{.*}} #[[UN:[0-9]+]]
// U-IR-DAG: define linkonce_odr hidden {{.*}}@_Z1uPKc({{.*}} #[[UE:[0-9]+]]
// U-IR-DAG: invoke {{.*}}@_Z1uPKc(
// U-IR-DAG: attributes #[[UN]] = {{.*}}"target-features"="{{[^"]*}}+strict-align
// U-IR-DAG: attributes #[[UE]] = {{.*}}"target-features"="+armv7-a,
// U-CALL-LABEL: define dso_local {{.*}}@_Z12unoeh_callerPKc(
// U-CALL-NOT: define
// U-CALL: call {{.*}}@_Z1uPKc.cirlink.noexcept(
// U-COPY-S-LABEL: {{^}}_Z1uPKc.cirlink.noexcept:
// U-COPY-S-NOT: {{ldr[[:space:]]}}
// U-COPY-S-COUNT-4: ldrb
// U-COPY-S-NOT: {{ldr[[:space:]]}}
// U-COPY-S: .fnend
// U-DEF-S-LABEL: {{^}}_Z1uPKc:
// U-DEF-S-NOT: ldrb
// U-DEF-S: {{ldr[[:space:]]+r[0-9]+, \[r[0-9]+\]$}}
//
// The copy merges as before when the definition needs nothing the copy lacks:
// the same architecture, an older one, the same features in ARM rather than
// Thumb code, or a copy for a CPU and a definition for `generic`. Without
// -arm-lowest-architecture every copy merges, and the armv7 caller calls the
// armv8.2-a definition.
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7.o %t/qeh7.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-same.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-MERGED-COUNT
// RUN: FileCheck %s --check-prefixes=Q-ONE,Q-ONE-V7 --input-file=%t/q-same.ll \
// RUN:   --implicit-check-not=cirlink.noexcept
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh82.o %t/qeh7.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-older.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-MERGED-COUNT
// RUN: FileCheck %s --check-prefixes=Q-ONE,Q-ONE-V7 --input-file=%t/q-older.ll \
// RUN:   --implicit-check-not=cirlink.noexcept
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeh7.o %t/qeh7arm.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-arm.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-MERGED-COUNT
// RUN: FileCheck %s --check-prefixes=Q-ONE,Q-ONE-V7 --input-file=%t/q-arm.ll \
// RUN:   --implicit-check-not=cirlink.noexcept
// RUN: cir-link --arm-lowest-architecture --merge-no-exceptions-inlines \
// RUN:   --warn-odr-divergence %t/qnoeha9.o %t/qeh7.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/q-cpu.ll 2>&1 \
// RUN:   | FileCheck %s --check-prefix=Q-MERGED-COUNT
// RUN: FileCheck %s --check-prefixes=Q-ONE,Q-ONE-V7 --input-file=%t/q-cpu.ll \
// RUN:   --implicit-check-not=cirlink.noexcept
// RUN: cir-link --merge-no-exceptions-inlines --warn-odr-divergence \
// RUN:   %t/qnoeh7.o %t/qeh82.o --emit-llvm --emit-llvm-text \
// RUN:   -o %t/q-nolow.ll 2>&1 | FileCheck %s --check-prefix=Q-MERGED-COUNT
// RUN: FileCheck %s --check-prefixes=Q-ONE,Q-ONE-V82 \
// RUN:   --input-file=%t/q-nolow.ll --implicit-check-not=cirlink.noexcept
// Q-MERGED-COUNT: 1 -fno-exceptions copies merged, 0 -fno-exceptions copies kept apart
// Q-ONE-LABEL: define dso_local {{.*}}@_Z11noeh_callerii(
// Q-ONE-NEXT: call {{.*}}@_Z1qii(
// Q-ONE: define linkonce_odr hidden {{.*}}@_Z1qii({{.*}} #[[Q:[0-9]+]]
// Q-ONE-V7: attributes #[[Q]] = {{.*}}"target-features"="+armv7-a,
// Q-ONE-V82: attributes #[[Q]] = {{.*}}"target-features"="+armv8.2-a,

//--- hdr.h
inline unsigned mix(unsigned a, unsigned b) { return a / b + 1u; }

//--- fp16.cpp
#include "hdr.h"
extern "C" void f16_vdiv(int n, const __fp16 *a, const __fp16 *b, __fp16 *y) {
  for (int i = 0; i < n; i++)
    y[i] = (__fp16)(a[i] / b[i]);
}
extern "C" unsigned fp16_use(unsigned x) { return mix(x, 5u); }
__asm__(".globl top_fp16\ntop_fp16: bx lr");

//--- v7.cpp
#include "hdr.h"
extern "C" int qdiv(int a, int b) { return a / b; }
extern "C" unsigned v7_use(unsigned x) { return mix(x, x % 7u + 2u); }
__asm__(".globl top_v7\ntop_v7: movw r0, #1\n bx lr");

//--- box.h
struct Box {
  unsigned v;
  virtual unsigned get() const { return v / 3u; }
  virtual ~Box() {}
};

//--- fbox.cpp
#include "box.h"
extern "C" unsigned fp16_box(unsigned x) {
  Box b;
  b.v = x;
  Box *p = &b;
  return p->get();
}

//--- vbox.cpp
#include "box.h"
extern "C" unsigned v7_box(unsigned x) {
  Box b;
  b.v = x;
  Box *p = &b;
  return p->get();
}

//--- q.h
[[gnu::visibility("hidden"), gnu::noinline]] inline int q(int a, int b) {
  if (b == 0) {
#if __cpp_exceptions
    throw a;
#else
    __builtin_abort();
#endif
  }
  return a / b;
}

//--- qeh.cpp
#include "q.h"
int eh_caller(int a, int b) {
  try {
    return q(a, b);
  } catch (...) {
    return 0;
  }
}

//--- qnoeh.cpp
#include "q.h"
int noeh_caller(int a, int b) { return q(a, b); }

//--- u.h
[[gnu::visibility("hidden"), gnu::noinline]] inline int u(const char *p) {
  int v;
  __builtin_memcpy(&v, p, sizeof v);
  if (v < 0) {
#if __cpp_exceptions
    throw v;
#else
    __builtin_abort();
#endif
  }
  return v;
}

//--- ueh.cpp
#include "u.h"
int ueh_caller(const char *p) {
  try {
    return u(p);
  } catch (...) {
    return 0;
  }
}

//--- unoeh.cpp
#include "u.h"
int unoeh_caller(const char *p) { return u(p + 1); }

//--- v7only.cpp
extern "C" int v7_only(int x) { return x + 1; }

//--- v6.c
int v6_add(int a, int b) { return a + b; }
__asm__(".globl top_v6\ntop_v6: bx lr");

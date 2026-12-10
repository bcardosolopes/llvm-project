// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --check-prefix=CIR --input-file=%t.cir %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.ll %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -emit-llvm %s -o %t.ogcg.ll
// RUN: FileCheck --check-prefix=OGCG --input-file=%t.ogcg.ll %s

// Global initializer with address of union member array element. LLVM unions
// are flattened to their storage member, so a place in another member is a
// byte offset in the global_view, lowered to a byte-offset GEP.

union reg {
    unsigned char b[2][2];
    unsigned short w[2];
    unsigned int d;
};
struct cpu { union reg pc; };
extern struct cpu cpu;
struct svar { void *ptr; };

struct svar svars[] = {
    { &((cpu.pc).b[0][1]) }
};

// CIR: cir.global external @svars
// CIR-SAME: #cir.global_view<@cpu, byte_offset = 1 : i64>

// LLVM: @svars = global [1 x %struct.svar] [%struct.svar { ptr getelementptr {{.*}}(i8, ptr @cpu, i64 1) }]

// OGCG: @svars = global [1 x %struct.svar] [%struct.svar { ptr getelementptr {{.*}}(i8, ptr @cpu, i64 1) }]

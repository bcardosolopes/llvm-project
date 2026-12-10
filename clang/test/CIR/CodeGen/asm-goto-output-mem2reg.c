// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-mem2reg \
// RUN:   -emit-llvm %s -o %t.ll
// RUN: FileCheck --check-prefix=LLVM %s --input-file=%t.ll
// With variable debug info, CIR mem2reg is off and the lowering promotes the
// lowered allocas instead; it must leave the output slots alone too.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-mem2reg \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o %t.g.ll
// RUN: FileCheck --check-prefix=LLVM %s --input-file=%t.g.ll
// REQUIRES: x86-registered-target

// An `asm goto` with a register output stores the asm result into the output
// slot only on the fallthrough edge in CIR; the stores on the indirect (label)
// edges are materialized later, in split blocks, during LLVM-IR translation.
// CIR mem2reg runs before that, so promoting the output slot would compute the
// reaching definition on the indirect edge from the pre-asm value and drop the
// asm output on the branch-taken edge. The output slot must therefore survive
// CIR mem2reg with its callbr-result stores on both the fallthrough and the
// split (indirect) edge; LLVM's own mem2reg promotes it afterwards. The label
// path must observe the asm output, not the pre-asm input.

int single_output(int cond) {
  asm goto("addl %0, %0; jnz %l[nz];" : "+r"(cond) : : "cc" : nz);
  return 100;
nz:
  return cond;
}

// LLVM-LABEL: @single_output
// LLVM: %[[CBR:.*]] = callbr i32 asm
// The split (indirect) edge stores the asm result, not the pre-asm input.
// LLVM: split:
// LLVM-NEXT: store i32 %[[CBR]], ptr

int multi_label(int cond) {
  asm goto("addl %0, %0; jz %l[z]; jmp %l[nz];" : "+r"(cond) : : "cc" : z, nz);
  return 100;
z:
  return 200;
nz:
  return cond;
}

// LLVM-LABEL: @multi_label
// LLVM: %[[MCBR:.*]] = callbr i32 asm
// Both indirect edges get a split block that stores the asm result.
// LLVM: split{{[0-9]*}}:
// LLVM-NEXT: store i32 %[[MCBR]], ptr
// LLVM: split{{[0-9]*}}:
// LLVM-NEXT: store i32 %[[MCBR]], ptr

// With several outputs, the asm result record goes through a temporary and
// each output slot takes a field of it. Those slots are output slots too: the
// split edge stores each field into its slot, and the label path reads the
// slots, not undef. Before, CIR mem2reg promoted them, so the label path read
// undef and the split edge stored into the fallthrough path's destinations.

int multi_output(int x, int *a, int *b) {
  int o0, o1;
  asm goto("mov %2, %0; lea 7(%2), %1; cmp $5, %2; jg %l[big]"
           : "=&r"(o0), "=&r"(o1) : "r"(x) : "cc" : big);
  *a = o0;
  *b = o1;
  return 0;
big:
  *a = o0 + 1000;
  *b = o1 + 2000;
  return 1;
}

// LLVM-LABEL: @multi_output
// LLVM: %[[RES:.*]] = callbr { i32, i32 } asm
// LLVM: store { i32, i32 } %[[RES]], ptr
// LLVM: %[[L0:.*]] = load i32, ptr
// LLVM: %[[L1:.*]] = load i32, ptr
// LLVM-NEXT: store i32 %[[L0]], ptr %[[O0:[0-9]+]]
// LLVM-NEXT: store i32 %[[L1]], ptr %[[O1:[0-9]+]]
// LLVM: split:
// LLVM-NEXT: %[[F0:.*]] = extractvalue { i32, i32 } %[[RES]], 0
// LLVM-NEXT: store i32 %[[F0]], ptr %[[O0]]
// LLVM-NEXT: %[[F1:.*]] = extractvalue { i32, i32 } %[[RES]], 1
// LLVM-NEXT: store i32 %[[F1]], ptr %[[O1]]
// LLVM: load i32, ptr %[[O0]]
// LLVM-NEXT: add nsw i32 %{{.*}}, 1000
// LLVM-NOT: undef
// LLVM: {{^}}}

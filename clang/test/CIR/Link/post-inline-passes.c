// cir-link --post-inline-passes runs a pipeline on the merged module after the
// CIR inliner and mem2reg, before the conversion to LLVM IR. The merged object
// stands in for the inputs on the link line, so it carries their
// .cir_opportunity reports, followed by a "stage": "link" aggregate for the
// passes cir-link ran.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -Xclang -fclangir-emit-pass-remarks=embed \
// RUN:     -c %t/a.c -o %t/a.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -Xclang -fclangir-emit-pass-remarks=embed \
// RUN:     -c %t/b.c -o %t/b.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -c %t/b.c -o %t/b-noreport.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -Xclang -fclangir-emit-pass-remarks=embed \
// RUN:     -Xclang -fclangir-opt-evaluate-only -c %t/a.c -o %t/a-eval.o
//
// RUN: cir-link %t/a.o %t/b.o --inline --emit-llvm --emit-llvm-text \
// RUN:     --post-inline-passes=cir-sccp -o %t/sccp.ll
// RUN: FileCheck --input-file=%t/sccp.ll %s --check-prefixes=SCCP,SCCP-REPORT
//
// The partitioned lowering takes the same module; piece 0 carries the report.
// RUN: cir-link %t/a.o %t/b.o --inline --emit-llvm --emit-llvm-text \
// RUN:     --post-inline-passes=cir-sccp --partitions=2 -o %t/pieces.ll
// RUN: cat %t/pieces.ll %t/pieces.ll.1 > %t/pieces.all.ll
// RUN: FileCheck --input-file=%t/pieces.all.ll %s --check-prefix=SCCP
// RUN: FileCheck --input-file=%t/pieces.ll %s --check-prefix=SCCP-REPORT
//
// Without passes the inputs' reports are still carried, and nothing is added.
// RUN: cir-link %t/a.o %t/b.o --inline --emit-llvm --emit-llvm-text \
// RUN:     -o %t/plain.ll
// RUN: FileCheck --input-file=%t/plain.ll %s --check-prefixes=PLAIN,PLAIN-REPORT
//
// Inputs whose reports differ merge: each compile also leaves its report on
// the module as cir.opportunity_report, which the merged module drops.
// RUN: cir-link %t/a-eval.o %t/b.o --inline --emit-llvm --emit-llvm-text \
// RUN:     -o %t/differ.ll
// RUN: FileCheck --input-file=%t/differ.ll %s --check-prefix=DIFFER
// DIFFER: \22evaluate_only\22: true
// DIFFER-SAME: \22evaluate_only\22: false
// DIFFER-SAME: section ".cir_opportunity"

// Inputs without a report and no passes: nothing is embedded.
// RUN: cir-link %t/b-noreport.o --inline --emit-llvm --emit-llvm-text \
// RUN:     -o %t/none.ll
// RUN: FileCheck --input-file=%t/none.ll %s --check-prefix=NONE

// The two inputs' aggregates, then the link-stage one with cir-sccp's counts.
// SCCP-REPORT:      @llvm.embedded.object = private constant
// SCCP-REPORT-COUNT-2: \22kind\22: \22aggregate\22,\0A  \22evaluate_only\22
// SCCP-REPORT-SAME: \22kind\22: \22aggregate\22,\0A  \22stage\22: \22link\22,
// SCCP-REPORT-SAME: \22pass\22: \22cir-sccp\22,\0A      \22applied\22: 1,
// SCCP-REPORT-SAME: \22reason\22: \22NumSCCPBranchesFolded\22,{{.*}}\22count\22: 1
// SCCP-REPORT-SAME: section ".cir_opportunity"

// The branch on `mode` survives the inliner; cir-sccp decides it and erases
// the arm not taken.
// SCCP-LABEL: define {{.*}}i32 @api(
// SCCP-NOT:     br i1
// SCCP-NOT:     mul
// SCCP:         add nsw i32 %{{.*}}, 1
// SCCP:         ret i32

// PLAIN-REPORT:      @llvm.embedded.object = private constant
// PLAIN-REPORT-COUNT-2: \22kind\22: \22aggregate\22,\0A  \22evaluate_only\22
// PLAIN-REPORT-NOT:  \22stage\22
// PLAIN-REPORT-SAME: section ".cir_opportunity"
// PLAIN-LABEL: define {{.*}}i32 @api(
// PLAIN:         br i1 true
// PLAIN:         mul nsw i32

// NONE-NOT: llvm.embedded.object
// NONE-NOT: .cir_opportunity

//--- a.c
int other(int v) { return v - 1; }

//--- b.c
static int pick(int mode, int v) {
  if (mode == 1)
    return v + 1;
  return v * 3;
}
int api(int v) { return pick(1, v); }

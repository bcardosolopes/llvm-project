// A fat-object compile that makes its own native code takes the debug
// information CIRGen describes, as a compile without fat objects does: its
// lowering declares the recorded variables and keeps CIR mem2reg, so the code
// is the same with and without -g. On the old route the lowering describes
// the variables from the allocas that survive the conversion and promotes the
// locals after it, with LLVM-dialect mem2reg: a bool local then merges as an
// i8. -clangir-debug-info-from-allocas selects the old route. A compile that
// records the lowering's debug information on its ClangIR
// (-fclangir-fat-objects-debug-info) takes CIRGen's as well, and records the
// variables of that lowering on the allocas of its ClangIR.
//
// The ClangIR the object carries is the old route's: it holds none of what
// CIRGen recorded for the lowering, including the scope notes on the
// locations a range-based for loop's hint holds.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-mem2reg -emit-llvm \
// RUN:     -disable-llvm-passes %s -o %t.g0.ll
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-mem2reg -emit-llvm \
// RUN:     -disable-llvm-passes -debug-info-kind=limited -dwarf-version=5 %s \
// RUN:     -o %t.g.ll
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-mem2reg -emit-llvm \
// RUN:     -disable-llvm-passes -debug-info-kind=limited -dwarf-version=5 \
// RUN:     -mllvm -clangir-debug-info-from-allocas %s -o %t.old.ll
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-fat-objects-debug-info \
// RUN:     -fclangir-mem2reg -emit-llvm -disable-llvm-passes \
// RUN:     -debug-info-kind=limited -dwarf-version=5 %s -o %t.harvest.ll
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-fat-objects-debug-info \
// RUN:     -fclangir-mem2reg -emit-llvm -disable-llvm-passes %s \
// RUN:     -o %t.harvest.g0.ll
//
// The code, without the embedded ClangIR, debug records, debug attachments
// and metadata numbers.
// RUN: sed -E '/^!/d; /@llvm.embedded.object/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.g0.ll > %t.g0.code
// RUN: sed -E '/^!/d; /@llvm.embedded.object/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.g.ll > %t.g.code
// RUN: diff %t.g0.code %t.g.code
// RUN: sed -E '/^!/d; /@llvm.embedded.object/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.harvest.g0.ll > %t.harvest.g0.code
// RUN: sed -E '/^!/d; /@llvm.embedded.object/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.harvest.ll > %t.harvest.code
// RUN: diff %t.harvest.g0.code %t.harvest.code
// RUN: FileCheck %s --check-prefixes=CODE,NEW --input-file=%t.g.ll
// RUN: FileCheck %s --check-prefixes=CODE,OLD --input-file=%t.old.ll
// RUN: FileCheck %s --check-prefixes=CODE,NEW --input-file=%t.harvest.ll
// RUN: FileCheck %s --check-prefix=VARS --input-file=%t.g.ll
// RUN: FileCheck %s --check-prefix=VARS --input-file=%t.harvest.ll
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-mem2reg -emit-obj \
// RUN:     -debug-info-kind=limited -dwarf-version=5 %s -o %t.new.o
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-mem2reg -emit-obj \
// RUN:     -debug-info-kind=limited -dwarf-version=5 \
// RUN:     -mllvm -clangir-debug-info-from-allocas %s -o %t.old.o
// RUN: llvm-objcopy --dump-section=.cir=%t.new.cir %t.new.o /dev/null
// RUN: llvm-objcopy --dump-section=.cir=%t.old.cir %t.old.o /dev/null
// RUN: cmp %t.new.cir %t.old.cir
// RUN: cir-opt %t.new.cir --mlir-print-debuginfo --mlir-print-local-scope -o - \
// RUN:   | FileCheck %s --check-prefix=FAT
//
// The harvest records the variables of the lowering that took CIRGen's debug
// information.
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-fat-objects-debug-info \
// RUN:     -fclangir-mem2reg -emit-obj -debug-info-kind=limited \
// RUN:     -dwarf-version=5 %s -o %t.harvest.o
// RUN: llvm-objcopy --dump-section=.cir=%t.harvest.cir %t.harvest.o /dev/null
// RUN: cir-opt %t.harvest.cir --mlir-print-debuginfo -o - \
// RUN:   | FileCheck %s --check-prefix=HARVEST
//
// The old route builds the variables' debug information in the lowering, so
// it does not take CIRGen's description too.
// RUN: not %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:     -fclangir-debug-info-at-cirgen -emit-llvm \
// RUN:     -debug-info-kind=limited -mllvm -clangir-debug-info-from-allocas \
// RUN:     %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=CONFLICT
//
// With -fclangir-debug-info-at-cirgen, CIRGen's description goes on the fat
// module only. The modules that are lowered here, the object's own and the
// copy for the bitcode, keep no scope notes, in the loop's hint neither.
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-mem2reg -emit-llvm \
// RUN:     -disable-llvm-passes -debug-info-kind=limited -dwarf-version=5 \
// RUN:     -fclangir-debug-info-at-cirgen \
// RUN:     -mmlir --mlir-print-ir-before=cir-flatten-cfg \
// RUN:     -mmlir --mlir-print-debuginfo -mmlir --mlir-print-local-scope \
// RUN:     %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=EXPLICIT

// CODE-LABEL: define {{.*}} @find(
// NEW: phi i1
// NEW-NOT: phi i8
// OLD: phi i8
// CODE: ret i32

// VARS-DAG: !DILocalVariable(name: "found",
// VARS-DAG: !DILocalVariable(name: "total",
// VARS-DAG: !DILocalVariable(name: "v",
// VARS-DAG: !DILocalVariable(name: "key", arg: 3,

// HARVEST: cir.func {{.*}}@find(
// HARVEST: cir.alloca {{.*}}["key", init] {{.*}}cir.debug_local = #di_local_variable{{[0-9]*}}, cir.debug_local_loc = #loc{{[0-9]+}}}
// HARVEST: cir.alloca {{.*}}["found", init] {{.*}}cir.debug_local = #di_local_variable{{[0-9]*}}, cir.debug_local_loc = #loc{{[0-9]+}}}
// HARVEST: cir.alloca {{.*}}["total", init] {{.*}}cir.debug_local = #di_local_variable{{[0-9]*}}, cir.debug_local_loc = #loc{{[0-9]+}}}

// FAT: loopHint = {{{.*}}loop_end_loc = loc(
// FAT-NOT: cir.debug_scope
// FAT-NOT: cir.debug_pending_local

// CONFLICT: error: -clangir-debug-info-from-allocas is not allowed with -fclangir-debug-info-at-cirgen

// EXPLICIT: IR Dump Before
// EXPLICIT-NOT: cir.debug_scope
// EXPLICIT: loopHint = {{{.*}}loop_end_loc = loc(
// EXPLICIT-NOT: cir.debug_scope

extern "C" int find(const int *p, int n, int key) {
  bool found = false;
  for (int i = 0; i < n; ++i) {
    if (p[i] == key) {
      found = true;
      break;
    }
  }
  if (!found)
    return -1;
  int total = 0;
  if (n > 1) {
    const int(&a)[2] = *reinterpret_cast<const int(*)[2]>(p);
    for (int v : a)
      total += v;
  }
  return total;
}

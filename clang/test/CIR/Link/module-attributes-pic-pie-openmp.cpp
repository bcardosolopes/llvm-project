// Verifies cir-link module-attribute merge rules matching LLVM's IRMover:
// - `cir.pic_level`: Min (absent + present -> 0 : i64; present + present -> min)
// - `cir.pie_level`, `cir.openmp`, `cir.openmp_device`: Max (absent = no say)
// - `omp.is_gpu`, `omp.is_target_device`: present + absent accepted; differing
//   boolean values refused.
//
// RUN: rm -rf %t && split-file %s %t
//
// 1. `cir.pic_level` Min: fPIC (2) + fpic (1) -> 1; fPIC (2) + non-PIC (absent)
//    -> 0 : i64 (in both link orders), matching LLVM IRMover's `Module::Min`.
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir -Xclang -emit-cir \
// RUN:     -S -O1 -fPIC %t/a.c -o %t/pic2.cir
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir -Xclang -emit-cir \
// RUN:     -S -O1 -fpic %t/b.c -o %t/pic1.cir
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir -Xclang -emit-cir \
// RUN:     -S -O1 -fno-pic %t/b.c -o %t/nopic.cir
// RUN: cir-link %t/pic2.cir %t/pic1.cir -o %t/pic_21.cir
// RUN: cir-link %t/pic1.cir %t/pic2.cir -o %t/pic_12.cir
// RUN: FileCheck --input-file=%t/pic_21.cir %s --check-prefix=PIC1
// RUN: FileCheck --input-file=%t/pic_12.cir %s --check-prefix=PIC1
// PIC1: module {{.*}}cir.pic_level = 1 : i64
// RUN: cir-link %t/pic2.cir %t/nopic.cir -o %t/pic_20.cir
// RUN: cir-link %t/nopic.cir %t/pic2.cir -o %t/pic_02.cir
// RUN: FileCheck --input-file=%t/pic_20.cir %s --check-prefix=PIC0
// RUN: FileCheck --input-file=%t/pic_02.cir %s --check-prefix=PIC0
// PIC0: module {{.*}}cir.pic_level = 0 : i64
// RUN: cir-translate --cir-to-llvmir %t/pic_20.cir -o %t/pic_20.ll
// RUN: FileCheck --input-file=%t/pic_20.ll %s --check-prefix=LL-PIC0
// LL-PIC0: !{i32 8, !"PIC Level", i32 0}
//
// 2. `cir.pie_level` Max: fPIE (2) + fpie (1) -> 2; fPIE (2) + fPIC (absent) -> 2
//    in both link orders, matching LLVM IRMover's `Module::Max`.
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir -Xclang -emit-cir \
// RUN:     -S -O1 -fPIE %t/a.c -o %t/pie2.cir
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir -Xclang -emit-cir \
// RUN:     -S -O1 -fpie %t/b.c -o %t/pie1.cir
// RUN: cir-link %t/pie2.cir %t/pie1.cir -o %t/pie_21.cir
// RUN: cir-link %t/pie1.cir %t/pie2.cir -o %t/pie_12.cir
// RUN: FileCheck --input-file=%t/pie_21.cir %s --check-prefix=PIE2
// RUN: FileCheck --input-file=%t/pie_12.cir %s --check-prefix=PIE2
// RUN: cir-link %t/pie2.cir %t/pic2.cir -o %t/pie_2a.cir
// RUN: cir-link %t/pic2.cir %t/pie2.cir -o %t/pie_a2.cir
// RUN: FileCheck --input-file=%t/pie_2a.cir %s --check-prefix=PIE2
// RUN: FileCheck --input-file=%t/pie_a2.cir %s --check-prefix=PIE2
// PIE2: module {{.*}}cir.pie_level = 2 : i64
//
// 3. `cir.openmp` / `cir.openmp_device` Max + `omp.is_gpu` / `omp.is_target_device`
//    present+absent accepted, conflicting bool values refused.
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir -Xclang -emit-cir \
// RUN:     -S -O1 -fPIC -fopenmp -fopenmp-version=50 %t/a.c -o %t/omp50.cir
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir -Xclang -emit-cir \
// RUN:     -S -O1 -fPIC -fopenmp -fopenmp-version=51 %t/b.c -o %t/omp51.cir
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir -Xclang -emit-cir \
// RUN:     -S -O1 -fPIC %t/b.c -o %t/noomp.cir
// RUN: cir-link %t/omp50.cir %t/noomp.cir -o %t/omp_a.cir
// RUN: cir-link %t/noomp.cir %t/omp50.cir -o %t/omp_b.cir
// RUN: FileCheck --input-file=%t/omp_a.cir %s --check-prefix=OMP50
// RUN: FileCheck --input-file=%t/omp_b.cir %s --check-prefix=OMP50
// OMP50-DAG: cir.openmp = 50 : i32
// OMP50-DAG: omp.is_gpu = false
// OMP50-DAG: omp.is_target_device = false
// RUN: cir-link %t/omp50.cir %t/omp51.cir -o %t/omp_5051.cir
// RUN: cir-link %t/omp51.cir %t/omp50.cir -o %t/omp_5150.cir
// RUN: FileCheck --input-file=%t/omp_5051.cir %s --check-prefix=OMP51
// RUN: FileCheck --input-file=%t/omp_5150.cir %s --check-prefix=OMP51
// OMP51: module {{.*}}cir.openmp = 51 : i32
//
// `cir.openmp_device` Max merge (synthetic module attr).
// RUN: sed -E 's/^(module .*attributes \{)/\1cir.openmp_device = 45 : i32, /' \
// RUN:     %t/pic2.cir > %t/ompd45.cir
// RUN: sed -E 's/^(module .*attributes \{)/\1cir.openmp_device = 51 : i32, /' \
// RUN:     %t/noomp.cir > %t/ompd51.cir
// RUN: cir-link %t/ompd45.cir %t/ompd51.cir -o %t/ompd_m1.cir
// RUN: cir-link %t/ompd51.cir %t/ompd45.cir -o %t/ompd_m2.cir
// RUN: FileCheck --input-file=%t/ompd_m1.cir %s --check-prefix=OMPD51
// RUN: FileCheck --input-file=%t/ompd_m2.cir %s --check-prefix=OMPD51
// OMPD51: module {{.*}}cir.openmp_device = 51 : i32
//
// Conflicting `omp.is_gpu` / `omp.is_target_device` bools and malformed
// non-signless-integer / non-bool attributes MUST be refused without crashing.
// RUN: sed -E 's/omp\.is_gpu = false/omp.is_gpu = true/' %t/omp51.cir > %t/omp_gpu.cir
// RUN: not cir-link %t/omp50.cir %t/omp_gpu.cir -o %t/omp_err1.cir 2>&1 \
// RUN:     | FileCheck %s --check-prefix=ERR-GPU
// RUN: not cir-link %t/noomp.cir %t/omp_gpu.cir -o %t/omp_err1b.cir 2>&1 \
// RUN:     | FileCheck %s --check-prefix=ERR-GPU-ABS
// ERR-GPU: error: module attribute 'omp.is_gpu' is true here but false in earlier inputs, and there is no rule for merging it
// ERR-GPU-ABS: error: module attribute 'omp.is_gpu' is true here but (absent) in earlier inputs, and there is no rule for merging it
// RUN: sed -E 's/omp\.is_target_device = false/omp.is_target_device = true/' %t/omp51.cir > %t/omp_dev.cir
// RUN: not cir-link %t/omp50.cir %t/omp_dev.cir -o %t/omp_err2.cir 2>&1 \
// RUN:     | FileCheck %s --check-prefix=ERR-DEV
// ERR-DEV: error: module attribute 'omp.is_target_device' is true here but false in earlier inputs, and there is no rule for merging it
// RUN: sed -E 's/cir\.pic_level = 2 : i64/cir.pic_level = "bad"/' %t/pic2.cir > %t/pic_bad.cir
// RUN: not cir-link %t/pic_bad.cir %t/pic1.cir -o %t/pic_err1.cir 2>&1 \
// RUN:     | FileCheck %s --check-prefix=ERR-PIC-BAD
// ERR-PIC-BAD: error: module attribute 'cir.pic_level' is 1 : i64 here but "bad" in earlier inputs, and there is no rule for merging it
// RUN: sed -E 's/cir\.pic_level = 2 : i64/cir.pic_level = 2 : ui64/' %t/pic2.cir > %t/pic_ui2.cir
// RUN: sed -E 's/cir\.pic_level = 1 : i64/cir.pic_level = 1 : ui64/' %t/pic1.cir > %t/pic_ui1.cir
// RUN: not cir-link %t/pic_ui2.cir %t/pic_ui1.cir -o %t/pic_err2.cir 2>&1 \
// RUN:     | FileCheck %s --check-prefix=ERR-PIC-UI
// ERR-PIC-UI: error: module attribute 'cir.pic_level' is 1 : ui64 here but 2 : ui64 in earlier inputs, and there is no rule for merging it
// RUN: sed -E 's/cir\.pie_level = 2 : i64/cir.pie_level = "bad"/' %t/pie2.cir > %t/pie_bad.cir
// RUN: not cir-link %t/pie_bad.cir %t/pie1.cir -o %t/pie_err1.cir 2>&1 \
// RUN:     | FileCheck %s --check-prefix=ERR-PIE-BAD
// ERR-PIE-BAD: error: module attribute 'cir.pie_level' is 1 : i64 here but "bad" in earlier inputs, and there is no rule for merging it
// RUN: sed -E 's/omp\.is_target_device = false/omp.is_target_device = "bad"/' %t/omp50.cir > %t/omp_bad.cir
// RUN: not cir-link %t/noomp.cir %t/omp_bad.cir -o %t/omp_err3.cir 2>&1 \
// RUN:     | FileCheck %s --check-prefix=ERR-OMP-BAD
// ERR-OMP-BAD: error: module attribute 'omp.is_target_device' is "bad" here but (absent) in earlier inputs, and there is no rule for merging it

//--- a.c
int fn_a(int x) { return x + 1; }

//--- b.c
int fn_b(int x) { return x + 2; }

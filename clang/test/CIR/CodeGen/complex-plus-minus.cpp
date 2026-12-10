// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -Wno-unused-value -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s -check-prefix=CIR
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -Wno-unused-value -fclangir -emit-llvm %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s -check-prefix=LLVM
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -Wno-unused-value -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s -check-prefix=OGCG

void foo() {
  int _Complex a;
  int _Complex b;
  int _Complex c = a + b;
}

// CIR: %[[A_ADDR:.*]] = cir.alloca !cir.complex<!s32i>, !cir.ptr<!cir.complex<!s32i>>, ["a"]
// CIR: %[[B_ADDR:.*]] = cir.alloca !cir.complex<!s32i>, !cir.ptr<!cir.complex<!s32i>>, ["b"]
// CIR: %[[TMP_A:.*]] = cir.load{{.*}} %[[A_ADDR]] : !cir.ptr<!cir.complex<!s32i>>, !cir.complex<!s32i>
// CIR: %[[TMP_B:.*]] = cir.load{{.*}} %[[B_ADDR]] : !cir.ptr<!cir.complex<!s32i>>, !cir.complex<!s32i>
// CIR: %[[#A_REAL:]] = cir.complex.real %[[TMP_A]] : !cir.complex<!s32i> -> !s32i
// CIR-NEXT: %[[#A_IMAG:]] = cir.complex.imag %[[TMP_A]] : !cir.complex<!s32i> -> !s32i
// CIR-NEXT: %[[#B_REAL:]] = cir.complex.real %[[TMP_B]] : !cir.complex<!s32i> -> !s32i
// CIR-NEXT: %[[#B_IMAG:]] = cir.complex.imag %[[TMP_B]] : !cir.complex<!s32i> -> !s32i
// CIR-NEXT: %[[#RES_REAL:]] = cir.binop(add, %[[#A_REAL]], %[[#B_REAL]]) : !s32i
// CIR-NEXT: %[[#RES_IMAG:]] = cir.binop(add, %[[#A_IMAG]], %[[#B_IMAG]]) : !s32i
// CIR-NEXT: %{{.*}} = cir.complex.create %[[#RES_REAL]], %[[#RES_IMAG]] : !s32i -> !cir.complex<!s32i>

// LLVM: %[[A_ADDR:.*]] = alloca { i32, i32 }, i64 1, align 4
// LLVM: %[[B_ADDR:.*]] = alloca { i32, i32 }, i64 1, align 4
// LLVM: getelementptr inbounds nuw { i32, i32 }, ptr %[[A_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_A_RE:.*]] = load i32, ptr {{.*}}, align 4
// LLVM: %[[TMP_A_IM:.*]] = load i32, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_A:.*]] = insertvalue { i32, i32 } {{.*}}, i32 %[[TMP_A_IM]], 1
// LLVM: getelementptr inbounds nuw { i32, i32 }, ptr %[[B_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_B_RE:.*]] = load i32, ptr {{.*}}, align 4
// LLVM: %[[TMP_B_IM:.*]] = load i32, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_B:.*]] = insertvalue { i32, i32 } {{.*}}, i32 %[[TMP_B_IM]], 1
// LLVM: %[[A_REAL:.*]] = extractvalue { i32, i32 } %[[TMP_A]], 0
// LLVM: %[[A_IMAG:.*]] = extractvalue { i32, i32 } %[[TMP_A]], 1
// LLVM: %[[B_REAL:.*]] = extractvalue { i32, i32 } %[[TMP_B]], 0
// LLVM: %[[B_IMAG:.*]] = extractvalue { i32, i32 } %[[TMP_B]], 1
// LLVM: %[[ADD_REAL:.*]] = add i32 %[[A_REAL]], %[[B_REAL]]
// LLVM: %[[ADD_IMAG:.*]] = add i32 %[[A_IMAG]], %[[B_IMAG]]
// LLVM: %[[RESULT:.*]] = insertvalue { i32, i32 } undef, i32 %[[ADD_REAL]], 0
// LLVM: %[[RESULT_2:.*]] = insertvalue { i32, i32 } %[[RESULT]], i32 %[[ADD_IMAG]], 1

// OGCG: %[[A_ADDR:.*]] = alloca { i32, i32 }, align 4
// OGCG: %[[B_ADDR:.*]] = alloca { i32, i32 }, align 4
// OGCG: %[[RESULT:.*]] = alloca { i32, i32 }, align 4
// OGCG: %[[A_REAL_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[A_ADDR]], i32 0, i32 0
// OGCG: %[[A_REAL:.*]] = load i32, ptr %[[A_REAL_PTR]], align 4
// OGCG: %[[A_IMAG_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[A_ADDR]], i32 0, i32 1
// OGCG: %[[A_IMAG:.*]] = load i32, ptr %[[A_IMAG_PTR]], align 4
// OGCG: %[[B_REAL_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[B_ADDR]], i32 0, i32 0
// OGCG: %[[B_REAL:.*]] = load i32, ptr %[[B_REAL_PTR]], align 4
// OGCG: %[[B_IMAG_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[B_ADDR]], i32 0, i32 1
// OGCG: %[[B_IMAG:.*]] = load i32, ptr %[[B_IMAG_PTR]], align 4
// OGCG: %[[ADD_REAL:.*]] = add i32 %[[A_REAL]], %[[B_REAL]]
// OGCG: %[[ADD_IMAG:.*]] = add i32 %[[A_IMAG]], %[[B_IMAG]]
// OGCG: %[[RESULT_REAL_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[RESULT]], i32 0, i32 0
// OGCG: %[[RESULT_IMAG_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[RESULT]], i32 0, i32 1
// OGCG: store i32 %[[ADD_REAL]], ptr %[[RESULT_REAL_PTR]], align 4
// OGCG: store i32 %[[ADD_IMAG]], ptr %[[RESULT_IMAG_PTR]], align 4

void foo2() {
  float _Complex a;
  float _Complex b;
  float _Complex c = a + b;
}

// CIR: %[[A_ADDR:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["a"]
// CIR: %[[B_ADDR:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["b"]
// CIR: %[[TMP_A:.*]] = cir.load{{.*}} %[[A_ADDR]] : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[TMP_B:.*]] = cir.load{{.*}} %[[B_ADDR]] : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[#A_REAL:]] = cir.complex.real %[[TMP_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#A_IMAG:]] = cir.complex.imag %[[TMP_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#B_REAL:]] = cir.complex.real %[[TMP_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#B_IMAG:]] = cir.complex.imag %[[TMP_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#RES_REAL:]] = cir.binop(add, %[[#A_REAL]], %[[#B_REAL]]) : !cir.float
// CIR-NEXT: %[[#RES_IMAG:]] = cir.binop(add, %[[#A_IMAG]], %[[#B_IMAG]]) : !cir.float
// CIR-NEXT: %{{.*}} = cir.complex.create %[[#RES_REAL]], %[[#RES_IMAG]] : !cir.float -> !cir.complex<!cir.float>

// LLVM: %[[A_ADDR:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: %[[B_ADDR:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_A_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[TMP_A_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_A:.*]] = insertvalue { float, float } {{.*}}, float %[[TMP_A_IM]], 1
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_B_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[TMP_B_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_B:.*]] = insertvalue { float, float } {{.*}}, float %[[TMP_B_IM]], 1
// LLVM: %[[A_REAL:.*]] = extractvalue { float, float } %[[TMP_A]], 0
// LLVM: %[[A_IMAG:.*]] = extractvalue { float, float } %[[TMP_A]], 1
// LLVM: %[[B_REAL:.*]] = extractvalue { float, float } %[[TMP_B]], 0
// LLVM: %[[B_IMAG:.*]] = extractvalue { float, float } %[[TMP_B]], 1
// LLVM: %[[ADD_REAL:.*]] = fadd float %[[A_REAL]], %[[B_REAL]]
// LLVM: %[[ADD_IMAG:.*]] = fadd float %[[A_IMAG]], %[[B_IMAG]]
// LLVM: %[[RESULT:.*]] = insertvalue { float, float } undef, float %[[ADD_REAL]], 0
// LLVM: %[[RESULT_2:.*]] = insertvalue { float, float } %[[RESULT]], float %[[ADD_IMAG]], 1

// OGCG: %[[A_ADDR:.*]] = alloca { float, float }, align 4
// OGCG: %[[B_ADDR:.*]] = alloca { float, float }, align 4
// OGCG: %[[RESULT:.*]] = alloca { float, float }, align 4
// OGCG: %[[A_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 0
// OGCG: %[[A_REAL:.*]] = load float, ptr %[[A_REAL_PTR]], align 4
// OGCG: %[[A_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 1
// OGCG: %[[A_IMAG:.*]] = load float, ptr %[[A_IMAG_PTR]], align 4
// OGCG: %[[B_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 0
// OGCG: %[[B_REAL:.*]] = load float, ptr %[[B_REAL_PTR]], align 4
// OGCG: %[[B_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 1
// OGCG: %[[B_IMAG:.*]] = load float, ptr %[[B_IMAG_PTR]], align 4
// OGCG: %[[ADD_REAL:.*]] = fadd float %[[A_REAL]], %[[B_REAL]]
// OGCG: %[[ADD_IMAG:.*]] = fadd float %[[A_IMAG]], %[[B_IMAG]]
// OGCG: %[[RESULT_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[RESULT]], i32 0, i32 0
// OGCG: %[[RESULT_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[RESULT]], i32 0, i32 1
// OGCG: store float %[[ADD_REAL]], ptr %[[RESULT_REAL_PTR]], align 4
// OGCG: store float %[[ADD_IMAG]], ptr %[[RESULT_IMAG_PTR]], align 4

void foo3() {
  float _Complex a;
  float _Complex b;
  float _Complex c;
  float _Complex d = (a + b) + c;
}

// CIR: %[[A_ADDR:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["a"]
// CIR: %[[B_ADDR:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["b"]
// CIR: %[[C_ADDR:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["c"]
// CIR: %[[RESULT:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["d", init]
// CIR: %[[TMP_A:.*]] = cir.load{{.*}} %[[A_ADDR]] : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[TMP_B:.*]] = cir.load{{.*}} %[[B_ADDR]] : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[#A_REAL:]] = cir.complex.real %[[TMP_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#A_IMAG:]] = cir.complex.imag %[[TMP_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#B_REAL:]] = cir.complex.real %[[TMP_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#B_IMAG:]] = cir.complex.imag %[[TMP_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#AB_REAL:]] = cir.binop(add, %[[#A_REAL]], %[[#B_REAL]]) : !cir.float
// CIR-NEXT: %[[#AB_IMAG:]] = cir.binop(add, %[[#A_IMAG]], %[[#B_IMAG]]) : !cir.float
// CIR-NEXT: %[[ADD_A_B:.*]] = cir.complex.create %[[#AB_REAL]], %[[#AB_IMAG]] : !cir.float -> !cir.complex<!cir.float>
// CIR: %[[TMP_C:.*]] = cir.load{{.*}} %[[C_ADDR]] : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[#AB_REAL2:]] = cir.complex.real %[[ADD_A_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#AB_IMAG2:]] = cir.complex.imag %[[ADD_A_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#C_REAL:]] = cir.complex.real %[[TMP_C]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#C_IMAG:]] = cir.complex.imag %[[TMP_C]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#ABC_REAL:]] = cir.binop(add, %[[#AB_REAL2]], %[[#C_REAL]]) : !cir.float
// CIR-NEXT: %[[#ABC_IMAG:]] = cir.binop(add, %[[#AB_IMAG2]], %[[#C_IMAG]]) : !cir.float
// CIR-NEXT: %[[ADD_A_B_C:.*]] = cir.complex.create %[[#ABC_REAL]], %[[#ABC_IMAG]] : !cir.float -> !cir.complex<!cir.float>
// CIR: cir.store{{.*}} %[[ADD_A_B_C]], %[[RESULT]] : !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>

// LLVM: %[[A_ADDR:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: %[[B_ADDR:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: %[[C_ADDR:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: %[[RESULT:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_A_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[TMP_A_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_A:.*]] = insertvalue { float, float } {{.*}}, float %[[TMP_A_IM]], 1
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_B_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[TMP_B_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_B:.*]] = insertvalue { float, float } {{.*}}, float %[[TMP_B_IM]], 1
// LLVM: %[[A_REAL:.*]] = extractvalue { float, float } %[[TMP_A]], 0
// LLVM: %[[A_IMAG:.*]] = extractvalue { float, float } %[[TMP_A]], 1
// LLVM: %[[B_REAL:.*]] = extractvalue { float, float } %[[TMP_B]], 0
// LLVM: %[[B_IMAG:.*]] = extractvalue { float, float } %[[TMP_B]], 1
// LLVM: %[[ADD_REAL_A_B:.*]] = fadd float %[[A_REAL]], %[[B_REAL]]
// LLVM: %[[ADD_IMAG_A_B:.*]] = fadd float %[[A_IMAG]], %[[B_IMAG]]
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[C_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_C_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[TMP_C_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_C:.*]] = insertvalue { float, float } {{.*}}, float %[[TMP_C_IM]], 1
// LLVM: %[[C_REAL:.*]] = extractvalue { float, float } %[[TMP_C]], 0
// LLVM: %[[C_IMAG:.*]] = extractvalue { float, float } %[[TMP_C]], 1
// LLVM: %[[ADD_REAL_A_B_C:.*]] = fadd float %[[ADD_REAL_A_B]], %[[C_REAL]]
// LLVM: %[[ADD_IMAG_A_B_C:.*]] = fadd float %[[ADD_IMAG_A_B]], %[[C_IMAG]]
// LLVM: %[[A_B_C:.*]] = insertvalue { float, float } undef, float %[[ADD_REAL_A_B_C]], 0
// LLVM: %[[TMP_A_B_C:.*]] = insertvalue { float, float } %[[A_B_C]], float %[[ADD_IMAG_A_B_C]], 1
// LLVM: extractvalue { float, float } %[[TMP_A_B_C]], 0
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[RESULT]], i32 0, i32 0
// LLVM: store float {{.*}}, ptr {{.*}}, align 4
// LLVM: store float {{.*}}, ptr {{.*}}, align {{[0-9]+}}

// OGCG: %[[A_ADDR:.*]] = alloca { float, float }, align 4
// OGCG: %[[B_ADDR:.*]] = alloca { float, float }, align 4
// OGCG: %[[C_ADDR:.*]] = alloca { float, float }, align 4
// OGCG: %[[RESULT:.*]] = alloca { float, float }, align 4
// OGCG: %[[A_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 0
// OGCG: %[[A_REAL:.*]] = load float, ptr %[[A_REAL_PTR]], align 4
// OGCG: %[[A_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 1
// OGCG: %[[A_IMAG:.*]] = load float, ptr %[[A_IMAG_PTR]], align 4
// OGCG: %[[B_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 0
// OGCG: %[[B_REAL:.*]] = load float, ptr %[[B_REAL_PTR]], align 4
// OGCG: %[[B_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 1
// OGCG: %[[B_IMAG:.*]] = load float, ptr %[[B_IMAG_PTR]], align 4
// OGCG: %[[ADD_REAL_A_B:.*]] = fadd float %[[A_REAL]], %[[B_REAL]]
// OGCG: %[[ADD_IMAG_A_B:.*]] = fadd float %[[A_IMAG]], %[[B_IMAG]]
// OGCG: %[[C_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[C_ADDR]], i32 0, i32 0
// OGCG: %[[C_REAL:.*]] = load float, ptr %[[C_REAL_PTR]], align 4
// OGCG: %[[C_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[C_ADDR]], i32 0, i32 1
// OGCG: %[[C_IMAG:.*]] = load float, ptr %[[C_IMAG_PTR]], align 4
// OGCG: %[[ADD_REAL_A_B_C:.*]] = fadd float %[[ADD_REAL_A_B]], %[[C_REAL]]
// OGCG: %[[ADD_IMAG_A_B_C:.*]] = fadd float %[[ADD_IMAG_A_B]], %[[C_IMAG]]
// OGCG: %[[RESULT_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[RESULT]], i32 0, i32 0
// OGCG: %[[RESULT_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[RESULT]], i32 0, i32 1
// OGCG: store float %[[ADD_REAL_A_B_C]], ptr %[[RESULT_REAL_PTR]], align 4
// OGCG: store float %[[ADD_IMAG_A_B_C]], ptr %[[RESULT_IMAG_PTR]], align 4

void foo4() {
  int _Complex a;
  int _Complex b;
  int _Complex c = a - b;
}

// CIR: %[[A_ADDR:.*]] = cir.alloca !cir.complex<!s32i>, !cir.ptr<!cir.complex<!s32i>>, ["a"]
// CIR: %[[B_ADDR:.*]] = cir.alloca !cir.complex<!s32i>, !cir.ptr<!cir.complex<!s32i>>, ["b"]
// CIR: %[[TMP_A:.*]] = cir.load{{.*}} %[[A_ADDR]] : !cir.ptr<!cir.complex<!s32i>>, !cir.complex<!s32i>
// CIR: %[[TMP_B:.*]] = cir.load{{.*}} %[[B_ADDR]] : !cir.ptr<!cir.complex<!s32i>>, !cir.complex<!s32i>
// CIR: %[[#A_REAL:]] = cir.complex.real %[[TMP_A]] : !cir.complex<!s32i> -> !s32i
// CIR-NEXT: %[[#A_IMAG:]] = cir.complex.imag %[[TMP_A]] : !cir.complex<!s32i> -> !s32i
// CIR-NEXT: %[[#B_REAL:]] = cir.complex.real %[[TMP_B]] : !cir.complex<!s32i> -> !s32i
// CIR-NEXT: %[[#B_IMAG:]] = cir.complex.imag %[[TMP_B]] : !cir.complex<!s32i> -> !s32i
// CIR-NEXT: %[[#RES_REAL:]] = cir.binop(sub, %[[#A_REAL]], %[[#B_REAL]]) : !s32i
// CIR-NEXT: %[[#RES_IMAG:]] = cir.binop(sub, %[[#A_IMAG]], %[[#B_IMAG]]) : !s32i
// CIR-NEXT: %{{.*}} = cir.complex.create %[[#RES_REAL]], %[[#RES_IMAG]] : !s32i -> !cir.complex<!s32i>

// LLVM: %[[A_ADDR:.*]] = alloca { i32, i32 }, i64 1, align 4
// LLVM: %[[B_ADDR:.*]] = alloca { i32, i32 }, i64 1, align 4
// LLVM: %[[C_ADDR:.*]] = alloca { i32, i32 }, i64 1, align 4
// LLVM: getelementptr inbounds nuw { i32, i32 }, ptr %[[A_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_A_RE:.*]] = load i32, ptr {{.*}}, align 4
// LLVM: %[[TMP_A_IM:.*]] = load i32, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_A:.*]] = insertvalue { i32, i32 } {{.*}}, i32 %[[TMP_A_IM]], 1
// LLVM: getelementptr inbounds nuw { i32, i32 }, ptr %[[B_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_B_RE:.*]] = load i32, ptr {{.*}}, align 4
// LLVM: %[[TMP_B_IM:.*]] = load i32, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_B:.*]] = insertvalue { i32, i32 } {{.*}}, i32 %[[TMP_B_IM]], 1
// LLVM: %[[A_REAL:.*]] = extractvalue { i32, i32 } %[[TMP_A]], 0
// LLVM: %[[A_IMAG:.*]] = extractvalue { i32, i32 } %[[TMP_A]], 1
// LLVM: %[[B_REAL:.*]] = extractvalue { i32, i32 } %[[TMP_B]], 0
// LLVM: %[[B_IMAG:.*]] = extractvalue { i32, i32 } %[[TMP_B]], 1
// LLVM: %[[SUB_REAL:.*]] = sub i32 %[[A_REAL]], %[[B_REAL]]
// LLVM: %[[SUB_IMAG:.*]] = sub i32 %[[A_IMAG]], %[[B_IMAG]]
// LLVM: %[[RESULT:.*]] = insertvalue { i32, i32 } undef, i32 %[[SUB_REAL]], 0
// LLVM: %[[RESULT_2:.*]] = insertvalue { i32, i32 } %[[RESULT]], i32 %[[SUB_IMAG]], 1
// LLVM: extractvalue { i32, i32 } %[[RESULT_2]], 0
// LLVM: getelementptr inbounds nuw { i32, i32 }, ptr %[[C_ADDR]], i32 0, i32 0
// LLVM: store i32 {{.*}}, ptr {{.*}}, align 4
// LLVM: store i32 {{.*}}, ptr {{.*}}, align {{[0-9]+}}

// OGCG: %[[A_ADDR:.*]] = alloca { i32, i32 }, align 4
// OGCG: %[[B_ADDR:.*]] = alloca { i32, i32 }, align 4
// OGCG: %[[RESULT:.*]] = alloca { i32, i32 }, align 4
// OGCG: %[[A_REAL_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[A_ADDR]], i32 0, i32 0
// OGCG: %[[A_REAL:.*]] = load i32, ptr %[[A_REAL_PTR]], align 4
// OGCG: %[[A_IMAG_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[A_ADDR]], i32 0, i32 1
// OGCG: %[[A_IMAG:.*]] = load i32, ptr %[[A_IMAG_PTR]], align 4
// OGCG: %[[B_REAL_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[B_ADDR]], i32 0, i32 0
// OGCG: %[[B_REAL:.*]] = load i32, ptr %[[B_REAL_PTR]], align 4
// OGCG: %[[B_IMAG_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[B_ADDR]], i32 0, i32 1
// OGCG: %[[B_IMAG:.*]] = load i32, ptr %[[B_IMAG_PTR]], align 4
// OGCG: %[[SUB_REAL:.*]] = sub i32 %[[A_REAL]], %[[B_REAL]]
// OGCG: %[[SUB_IMAG:.*]] = sub i32 %[[A_IMAG]], %[[B_IMAG]]
// OGCG: %[[RESULT_REAL_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[RESULT]], i32 0, i32 0
// OGCG: %[[RESULT_IMAG_PTR:.*]] = getelementptr inbounds nuw { i32, i32 }, ptr %[[RESULT]], i32 0, i32 1
// OGCG: store i32 %[[SUB_REAL]], ptr %[[RESULT_REAL_PTR]], align 4
// OGCG: store i32 %[[SUB_IMAG]], ptr %[[RESULT_IMAG_PTR]], align 4

void foo5() {
  float _Complex a;
  float _Complex b;
  float _Complex c = a - b;
}

// CIR: %[[A_ADDR:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["a"]
// CIR: %[[B_ADDR:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["b"]
// CIR: %[[TMP_A:.*]] = cir.load{{.*}} %[[A_ADDR]] : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[TMP_B:.*]] = cir.load{{.*}} %[[B_ADDR]] : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[#A_REAL:]] = cir.complex.real %[[TMP_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#A_IMAG:]] = cir.complex.imag %[[TMP_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#B_REAL:]] = cir.complex.real %[[TMP_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#B_IMAG:]] = cir.complex.imag %[[TMP_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#RES_REAL:]] = cir.binop(sub, %[[#A_REAL]], %[[#B_REAL]]) : !cir.float
// CIR-NEXT: %[[#RES_IMAG:]] = cir.binop(sub, %[[#A_IMAG]], %[[#B_IMAG]]) : !cir.float
// CIR-NEXT: %{{.*}} = cir.complex.create %[[#RES_REAL]], %[[#RES_IMAG]] : !cir.float -> !cir.complex<!cir.float>

// LLVM: %[[A_ADDR:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: %[[B_ADDR:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_A_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[TMP_A_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_A:.*]] = insertvalue { float, float } {{.*}}, float %[[TMP_A_IM]], 1
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_B_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[TMP_B_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_B:.*]] = insertvalue { float, float } {{.*}}, float %[[TMP_B_IM]], 1
// LLVM: %[[A_REAL:.*]] = extractvalue { float, float } %[[TMP_A]], 0
// LLVM: %[[A_IMAG:.*]] = extractvalue { float, float } %[[TMP_A]], 1
// LLVM: %[[B_REAL:.*]] = extractvalue { float, float } %[[TMP_B]], 0
// LLVM: %[[B_IMAG:.*]] = extractvalue { float, float } %[[TMP_B]], 1
// LLVM: %[[SUB_REAL:.*]] = fsub float %[[A_REAL]], %[[B_REAL]]
// LLVM: %[[SUB_IMAG:.*]] = fsub float %[[A_IMAG]], %[[B_IMAG]]
// LLVM: %[[RESULT:.*]] = insertvalue { float, float } undef, float %[[SUB_REAL]], 0
// LLVM: %[[RESULT_2:.*]] = insertvalue { float, float } %[[RESULT]], float %[[SUB_IMAG]], 1

// OGCG: %[[A_ADDR:.*]] = alloca { float, float }, align 4
// OGCG: %[[B_ADDR:.*]] = alloca { float, float }, align 4
// OGCG: %[[RESULT:.*]] = alloca { float, float }, align 4
// OGCG: %[[A_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 0
// OGCG: %[[A_REAL:.*]] = load float, ptr %[[A_REAL_PTR]], align 4
// OGCG: %[[A_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 1
// OGCG: %[[A_IMAG:.*]] = load float, ptr %[[A_IMAG_PTR]], align 4
// OGCG: %[[B_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 0
// OGCG: %[[B_REAL:.*]] = load float, ptr %[[B_REAL_PTR]], align 4
// OGCG: %[[B_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 1
// OGCG: %[[B_IMAG:.*]] = load float, ptr %[[B_IMAG_PTR]], align 4
// OGCG: %[[SUB_REAL:.*]] = fsub float %[[A_REAL]], %[[B_REAL]]
// OGCG: %[[SUB_IMAG:.*]] = fsub float %[[A_IMAG]], %[[B_IMAG]]
// OGCG: %[[RESULT_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[RESULT]], i32 0, i32 0
// OGCG: %[[RESULT_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[RESULT]], i32 0, i32 1
// OGCG: store float %[[SUB_REAL]], ptr %[[RESULT_REAL_PTR]], align 4
// OGCG: store float %[[SUB_IMAG]], ptr %[[RESULT_IMAG_PTR]], align 4

void foo6() {
  float _Complex a;
  float _Complex b;
  float _Complex c;
  float _Complex d = (a - b) - c;
}

// CIR: %[[A_ADDR:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["a"]
// CIR: %[[B_ADDR:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["b"]
// CIR: %[[C_ADDR:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["c"]
// CIR: %[[RESULT:.*]] = cir.alloca !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>, ["d", init]
// CIR: %[[TMP_A:.*]] = cir.load{{.*}} %[[A_ADDR]] : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[TMP_B:.*]] = cir.load{{.*}} %[[B_ADDR]] : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[#A_REAL:]] = cir.complex.real %[[TMP_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#A_IMAG:]] = cir.complex.imag %[[TMP_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#B_REAL:]] = cir.complex.real %[[TMP_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#B_IMAG:]] = cir.complex.imag %[[TMP_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#AB_REAL:]] = cir.binop(sub, %[[#A_REAL]], %[[#B_REAL]]) : !cir.float
// CIR-NEXT: %[[#AB_IMAG:]] = cir.binop(sub, %[[#A_IMAG]], %[[#B_IMAG]]) : !cir.float
// CIR-NEXT: %[[SUB_A_B:.*]] = cir.complex.create %[[#AB_REAL]], %[[#AB_IMAG]] : !cir.float -> !cir.complex<!cir.float>
// CIR: %[[TMP_C:.*]] = cir.load{{.*}} %[[C_ADDR]] : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[#AB_REAL2:]] = cir.complex.real %[[SUB_A_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#AB_IMAG2:]] = cir.complex.imag %[[SUB_A_B]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#C_REAL:]] = cir.complex.real %[[TMP_C]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#C_IMAG:]] = cir.complex.imag %[[TMP_C]] : !cir.complex<!cir.float> -> !cir.float
// CIR-NEXT: %[[#ABC_REAL:]] = cir.binop(sub, %[[#AB_REAL2]], %[[#C_REAL]]) : !cir.float
// CIR-NEXT: %[[#ABC_IMAG:]] = cir.binop(sub, %[[#AB_IMAG2]], %[[#C_IMAG]]) : !cir.float
// CIR-NEXT: %[[SUB_A_B_C:.*]] = cir.complex.create %[[#ABC_REAL]], %[[#ABC_IMAG]] : !cir.float -> !cir.complex<!cir.float>
// CIR: cir.store{{.*}} %[[SUB_A_B_C]], %[[RESULT]] : !cir.complex<!cir.float>, !cir.ptr<!cir.complex<!cir.float>>

// LLVM: %[[A_ADDR:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: %[[B_ADDR:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: %[[C_ADDR:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: %[[RESULT:.*]] = alloca { float, float }, i64 1, align 4
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_A_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[TMP_A_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_A:.*]] = insertvalue { float, float } {{.*}}, float %[[TMP_A_IM]], 1
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_B_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[TMP_B_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_B:.*]] = insertvalue { float, float } {{.*}}, float %[[TMP_B_IM]], 1
// LLVM: %[[A_REAL:.*]] = extractvalue { float, float } %[[TMP_A]], 0
// LLVM: %[[A_IMAG:.*]] = extractvalue { float, float } %[[TMP_A]], 1
// LLVM: %[[B_REAL:.*]] = extractvalue { float, float } %[[TMP_B]], 0
// LLVM: %[[B_IMAG:.*]] = extractvalue { float, float } %[[TMP_B]], 1
// LLVM: %[[SUB_REAL_A_B:.*]] = fsub float %[[A_REAL]], %[[B_REAL]]
// LLVM: %[[SUB_IMAG_A_B:.*]] = fsub float %[[A_IMAG]], %[[B_IMAG]]
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[C_ADDR]], i32 0, i32 0
// LLVM: %[[TMP_C_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[TMP_C_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[TMP_C:.*]] = insertvalue { float, float } {{.*}}, float %[[TMP_C_IM]], 1
// LLVM: %[[C_REAL:.*]] = extractvalue { float, float } %[[TMP_C]], 0
// LLVM: %[[C_IMAG:.*]] = extractvalue { float, float } %[[TMP_C]], 1
// LLVM: %[[SUB_REAL_A_B_C:.*]] = fsub float %[[SUB_REAL_A_B]], %[[C_REAL]]
// LLVM: %[[SUB_IMAG_A_B_C:.*]] = fsub float %[[SUB_IMAG_A_B]], %[[C_IMAG]]
// LLVM: %[[A_B_C:.*]] = insertvalue { float, float } undef, float %[[SUB_REAL_A_B_C]], 0
// LLVM: %[[TMP_A_B_C:.*]] = insertvalue { float, float } %[[A_B_C]], float %[[SUB_IMAG_A_B_C]], 1
// LLVM: extractvalue { float, float } %[[TMP_A_B_C]], 0
// LLVM: getelementptr inbounds nuw { float, float }, ptr %[[RESULT]], i32 0, i32 0
// LLVM: store float {{.*}}, ptr {{.*}}, align 4
// LLVM: store float {{.*}}, ptr {{.*}}, align {{[0-9]+}}

// OGCG: %[[A_ADDR:.*]] = alloca { float, float }, align 4
// OGCG: %[[B_ADDR:.*]] = alloca { float, float }, align 4
// OGCG: %[[C_ADDR:.*]] = alloca { float, float }, align 4
// OGCG: %[[RESULT:.*]] = alloca { float, float }, align 4
// OGCG: %[[A_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 0
// OGCG: %[[A_REAL:.*]] = load float, ptr %[[A_REAL_PTR]], align 4
// OGCG: %[[A_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[A_ADDR]], i32 0, i32 1
// OGCG: %[[A_IMAG:.*]] = load float, ptr %[[A_IMAG_PTR]], align 4
// OGCG: %[[B_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 0
// OGCG: %[[B_REAL:.*]] = load float, ptr %[[B_REAL_PTR]], align 4
// OGCG: %[[B_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[B_ADDR]], i32 0, i32 1
// OGCG: %[[B_IMAG:.*]] = load float, ptr %[[B_IMAG_PTR]], align 4
// OGCG: %[[SUB_REAL_A_B:.*]] = fsub float %[[A_REAL]], %[[B_REAL]]
// OGCG: %[[SUB_IMAG_A_B:.*]] = fsub float %[[A_IMAG]], %[[B_IMAG]]
// OGCG: %[[C_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[C_ADDR]], i32 0, i32 0
// OGCG: %[[C_REAL:.*]] = load float, ptr %[[C_REAL_PTR]], align 4
// OGCG: %[[C_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[C_ADDR]], i32 0, i32 1
// OGCG: %[[C_IMAG:.*]] = load float, ptr %[[C_IMAG_PTR]], align 4
// OGCG: %[[SUB_REAL_A_B_C:.*]] = fsub float %[[SUB_REAL_A_B]], %[[C_REAL]]
// OGCG: %[[SUB_IMAG_A_B_C:.*]] = fsub float %[[SUB_IMAG_A_B]], %[[C_IMAG]]
// OGCG: %[[RESULT_REAL_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[RESULT]], i32 0, i32 0
// OGCG: %[[RESULT_IMAG_PTR:.*]] = getelementptr inbounds nuw { float, float }, ptr %[[RESULT]], i32 0, i32 1
// OGCG: store float %[[SUB_REAL_A_B_C]], ptr %[[RESULT_REAL_PTR]], align 4
// OGCG: store float %[[SUB_IMAG_A_B_C]], ptr %[[RESULT_IMAG_PTR]], align 4

void real_minus_complex() {
  float f;
  float _Complex a;
  float _Complex c = f - a;
}

// CIR: @_Z18real_minus_complexv
// CIR: %[[RMC_F:.*]] = cir.load{{.*}} %{{.*}} : !cir.ptr<!cir.float>, !cir.float
// CIR: %[[RMC_A:.*]] = cir.load{{.*}} %{{.*}} : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[RMC_A_REAL:.*]] = cir.complex.real %[[RMC_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR: %[[RMC_A_IMAG:.*]] = cir.complex.imag %[[RMC_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR: %[[RMC_NEW_REAL:.*]] = cir.binop(sub, %[[RMC_F]], %[[RMC_A_REAL]]) : !cir.float
// CIR: %[[RMC_NEG_IMAG:.*]] = cir.unary(minus, %[[RMC_A_IMAG]]) : !cir.float, !cir.float
// CIR: %{{.*}} = cir.complex.create %[[RMC_NEW_REAL]], %[[RMC_NEG_IMAG]] : !cir.float -> !cir.complex<!cir.float>

// LLVM: @_Z18real_minus_complexv
// LLVM: %[[RMC_F:.*]] = load float, ptr %{{.*}}, align 4
// LLVM: getelementptr inbounds nuw { float, float }, ptr %{{.*}}, i32 0, i32 0
// LLVM: %[[RMC_A_RE:.*]] = load float, ptr {{.*}}, align 4
// LLVM: %[[RMC_A_IM:.*]] = load float, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[RMC_A:.*]] = insertvalue { float, float } {{.*}}, float %[[RMC_A_IM]], 1
// LLVM: %[[RMC_A_REAL:.*]] = extractvalue { float, float } %[[RMC_A]], 0
// LLVM: %[[RMC_A_IMAG:.*]] = extractvalue { float, float } %[[RMC_A]], 1
// LLVM: %[[RMC_NEW_REAL:.*]] = fsub float %[[RMC_F]], %[[RMC_A_REAL]]
// LLVM: %[[RMC_NEG_IMAG:.*]] = fneg float %[[RMC_A_IMAG]]
// LLVM: %[[RMC_RES:.*]] = insertvalue { float, float } undef, float %[[RMC_NEW_REAL]], 0
// LLVM: %{{.*}} = insertvalue { float, float } %[[RMC_RES]], float %[[RMC_NEG_IMAG]], 1

// OGCG: @_Z18real_minus_complexv
// OGCG: %[[RMC_F:.*]] = load float, ptr %{{.*}}, align 4
// OGCG: %[[RMC_A_REAL:.*]] = load float, ptr %{{.*}}, align 4
// OGCG: %[[RMC_A_IMAG:.*]] = load float, ptr %{{.*}}, align 4
// OGCG: %[[RMC_NEW_REAL:.*]] = fsub float %[[RMC_F]], %[[RMC_A_REAL]]
// OGCG: %[[RMC_NEG_IMAG:.*]] = fneg float %[[RMC_A_IMAG]]

void real_plus_complex() {
  float f;
  float _Complex a;
  float _Complex c = f + a;
}

// CIR: @_Z17real_plus_complexv
// CIR: %[[RPC_F:.*]] = cir.load{{.*}} %{{.*}} : !cir.ptr<!cir.float>, !cir.float
// CIR: %[[RPC_A:.*]] = cir.load{{.*}} %{{.*}} : !cir.ptr<!cir.complex<!cir.float>>, !cir.complex<!cir.float>
// CIR: %[[RPC_A_REAL:.*]] = cir.complex.real %[[RPC_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR: %[[RPC_A_IMAG:.*]] = cir.complex.imag %[[RPC_A]] : !cir.complex<!cir.float> -> !cir.float
// CIR: %[[RPC_NEW_REAL:.*]] = cir.binop(add, %[[RPC_F]], %[[RPC_A_REAL]]) : !cir.float
// CIR: %{{.*}} = cir.complex.create %[[RPC_NEW_REAL]], %[[RPC_A_IMAG]] : !cir.float -> !cir.complex<!cir.float>


// RUN: %clang_cc1 -triple x86_64-apple-darwin10 -fblocks -fclangir -emit-llvm -o - %s | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple x86_64-apple-darwin10 -fblocks -emit-llvm -o - %s | FileCheck %s --check-prefix=OGCG

typedef void (^BLOCK)(void);

int main(void) {
  _Complex double c;
  BLOCK b = ^() {
    _Complex double z;
    z = z + c;
  };
  b();
}

// LLVM-LABEL: define internal void @__main_block_invoke.invoke(ptr noundef %{{.*}})
// LLVM: %[[CAPADDR:.*]] = getelementptr inbounds nuw { ptr, i32, i32, ptr, ptr, { double, double } }, ptr %{{.*}}, i32 0, i32 5
// LLVM: getelementptr inbounds nuw { double, double }, ptr %{{.*}}, i32 0, i32 0
// LLVM: %[[LOCAL_RE:.*]] = load double, ptr {{.*}}, align 8
// LLVM: %[[LOCAL_IM:.*]] = load double, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[LOCAL:.*]] = insertvalue { double, double } {{.*}}, double %[[LOCAL_IM]], 1
// LLVM: getelementptr inbounds nuw { double, double }, ptr %[[CAPADDR]], i32 0, i32 0
// LLVM: %[[CAP_RE:.*]] = load double, ptr {{.*}}, align 8
// LLVM: %[[CAP_IM:.*]] = load double, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[CAP:.*]] = insertvalue { double, double } {{.*}}, double %[[CAP_IM]], 1
// LLVM: %[[LREAL:.*]] = extractvalue { double, double } %[[LOCAL]], 0
// LLVM: %[[LIMAG:.*]] = extractvalue { double, double } %[[LOCAL]], 1
// LLVM: %[[CREAL:.*]] = extractvalue { double, double } %[[CAP]], 0
// LLVM: %[[CIMAG:.*]] = extractvalue { double, double } %[[CAP]], 1
// LLVM: %[[ADDR:.*]] = fadd double %[[LREAL]], %[[CREAL]]
// LLVM: %[[ADDI:.*]] = fadd double %[[LIMAG]], %[[CIMAG]]
// LLVM: extractvalue { double, double } %{{.*}}, 0
// LLVM: getelementptr inbounds nuw { double, double }, ptr %{{.*}}, i32 0, i32 0
// LLVM: store double {{.*}}, ptr {{.*}}, align 8
// LLVM: store double {{.*}}, ptr {{.*}}, align {{[0-9]+}}
// LLVM-LABEL: define i32 @main()
// LLVM: %[[CAPSLOT:.*]] = getelementptr inbounds nuw { ptr, i32, i32, ptr, ptr, { double, double } }, ptr %{{.*}}, i32 0, i32 5
// LLVM: getelementptr inbounds nuw { double, double }, ptr %{{.*}}, i32 0, i32 0
// LLVM: %[[CAPVAL_RE:.*]] = load double, ptr {{.*}}, align 8
// LLVM: %[[CAPVAL_IM:.*]] = load double, ptr {{.*}}, align {{[0-9]+}}
// LLVM: %[[CAPVAL:.*]] = insertvalue { double, double } {{.*}}, double %[[CAPVAL_IM]], 1
// LLVM: extractvalue { double, double } %[[CAPVAL]], 0
// LLVM: getelementptr inbounds nuw { double, double }, ptr %[[CAPSLOT]], i32 0, i32 0
// LLVM: store double {{.*}}, ptr {{.*}}, align 8
// LLVM: store double {{.*}}, ptr {{.*}}, align {{[0-9]+}}

// OGCG-LABEL: define internal void @__main_block_invoke(ptr noundef %{{.*}})
// OGCG: %[[CAPADDR:.*]] = getelementptr inbounds nuw <{ ptr, i32, i32, ptr, ptr, { double, double } }>, ptr %{{.*}}, i32 0, i32 5
// OGCG: %[[REALP:.*]] = getelementptr inbounds nuw { double, double }, ptr %[[CAPADDR]], i32 0, i32 0
// OGCG: %[[IMAGP:.*]] = getelementptr inbounds nuw { double, double }, ptr %[[CAPADDR]], i32 0, i32 1

// A C record that a call takes by value from an lvalue needs a copy for the
// callee. CIRGen marks such arguments with cir.arg_lvalues, and lowering
// copies them. The mark must survive the -emit-cir text, as it survives a fat
// object's bytecode. So must a call's static chain, which follows its
// arguments.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-cir \
// RUN:   -O1 %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: cir-link %t.cir --emit-llvm --emit-llvm-text -o %t-text.ll
// RUN: FileCheck --input-file=%t-text.ll %s --check-prefix=LLVM
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -fclangir-fat-objects -c %s -o %t.o
// RUN: cir-link %t.o --emit-llvm --emit-llvm-text -o %t-fat.ll
// RUN: FileCheck --input-file=%t-fat.ll %s --check-prefix=LLVM
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 -S -emit-llvm \
// RUN:   -Xclang -disable-llvm-passes %s -o %t-ast.ll
// RUN: FileCheck --input-file=%t-ast.ll %s --check-prefix=LLVM

struct Big { long a, b, c; };
struct Big gBig;
void take(struct Big);
void takeTwo(int, struct Big);

void fromGlobal(void) { take(gBig); }
void fromPointer(struct Big *p) { takeTwo(1, *p); }

int (*gfp)(int, struct Big, int);
int withChain(void *chain) {
  return __builtin_call_with_static_chain(gfp(1, gBig, 2), chain);
}

// CIR-LABEL: cir.func {{.*}}@fromGlobal(
// CIR: cir.call @take({{.*}}) arg_lvalues(true)
// CIR-LABEL: cir.func {{.*}}@fromPointer(
// CIR: cir.call @takeTwo({{.*}}) arg_lvalues(false, true)
// CIR-LABEL: cir.func {{.*}}@withChain(
// CIR: cir.call %{{.*}}(%{{.*}}, %{{.*}}, %{{.*}}, %{{.*}}) {cir.static_chain}
// CIR-SAME: arg_lvalues(false, true, false)

// LLVM-LABEL: define {{.*}}void @fromGlobal(
// LLVM: %[[TMP:.*]] = alloca %struct.Big
// LLVM: call void @llvm.memcpy.p0.p0.i64(ptr {{.*}}%[[TMP]], ptr {{.*}}@gBig, i64 24
// LLVM: call void @take(ptr {{.*}}%[[TMP]])
// LLVM-LABEL: define {{.*}}void @fromPointer(
// LLVM: %[[TMP2:.*]] = alloca %struct.Big
// LLVM: call void @llvm.memcpy.p0.p0.i64(ptr {{.*}}%[[TMP2]], ptr {{.*}}, i64 24
// LLVM: call void @takeTwo(i32 noundef 1, ptr {{.*}}%[[TMP2]])
// LLVM-LABEL: define {{.*}}i32 @withChain(
// LLVM: %[[TMP3:.*]] = alloca %struct.Big
// LLVM: call void @llvm.memcpy.p0.p0.i64(ptr {{.*}}%[[TMP3]], ptr {{.*}}@gBig, i64 24
// LLVM: call i32 %{{.*}}(ptr nest noundef %{{.*}}, i32 noundef 1, ptr {{.*}}%[[TMP3]], i32 noundef 2)

// CIRFlattenCFG copies the branch that continues a scope into each exit of
// the scope, whether or not the branch has a key-instruction atom. So -g0,
// line tables with atoms and debug information recorded at CIRGen give the
// same blocks, and each copy keeps the atom.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes %s -o %t.plain.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes -debug-info-kind=line-tables-only \
// RUN:     -gkey-instructions %s -o %t.lines.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -emit-llvm -disable-llvm-passes -debug-info-kind=constructor \
// RUN:     -dwarf-version=5 -gkey-instructions -fclangir-debug-info-at-cirgen \
// RUN:     %s -o %t.recorded.ll
//
// The same with exceptions: the cleanup of `Guard` runs on an unwind edge
// too.
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes \
// RUN:     %s -o %t.eh-plain.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes \
// RUN:     -debug-info-kind=line-tables-only -gkey-instructions %s \
// RUN:     -o %t.eh-lines.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -fcxx-exceptions -fexceptions -emit-llvm -disable-llvm-passes \
// RUN:     -debug-info-kind=constructor -dwarf-version=5 -gkey-instructions \
// RUN:     -fclangir-debug-info-at-cirgen %s -o %t.eh-recorded.ll
//
// With a cir.try in the module (TRY), FlattenCFG then merges the forwarding
// blocks of every function, so the blocks were the same before this change
// too; the loops are also in a try there.
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -fcxx-exceptions -fexceptions -DTRY -emit-llvm \
// RUN:     -disable-llvm-passes %s -o %t.try-plain.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -Oz -fclangir \
// RUN:     -fcxx-exceptions -fexceptions -DTRY -emit-llvm \
// RUN:     -disable-llvm-passes -debug-info-kind=line-tables-only \
// RUN:     -gkey-instructions %s -o %t.try-lines.ll
//
// The code, without debug records, debug attachments and metadata.
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.plain.ll > %t.plain.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.lines.ll > %t.lines.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.recorded.ll > %t.recorded.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.eh-plain.ll > %t.eh-plain.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.eh-lines.ll > %t.eh-lines.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.eh-recorded.ll > %t.eh-recorded.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.try-plain.ll > %t.try-plain.code
// RUN: sed -E '/^!/d; /#dbg_/d; s/,? !dbg ![0-9]+//g; s/![0-9]+/!N/g' \
// RUN:   %t.try-lines.ll > %t.try-lines.code
// RUN: diff %t.plain.code %t.lines.code
// RUN: diff %t.plain.code %t.recorded.code
// RUN: diff %t.eh-plain.code %t.eh-lines.code
// RUN: diff %t.eh-plain.code %t.eh-recorded.code
// RUN: diff %t.try-plain.code %t.try-lines.code
//
// RUN: FileCheck %s --check-prefix=CODE --input-file=%t.plain.ll
// RUN: FileCheck %s --check-prefix=ATOM --input-file=%t.lines.ll

struct Guard {
  Guard();
  ~Guard();
};
void use(int);
int pick(int);

// The body's scope ends in the branch to the step. Its exit takes that
// branch, and no block holds the branch alone.
// CODE-LABEL: define {{.*}} @_Z4stepji(
// CODE:         call void @llvm.lifetime.end.p0(ptr
// CODE-NEXT:    br label %[[STEP:[0-9]+]]
// CODE-EMPTY:
// CODE-NEXT:  {{^}}[[STEP]]:
// CODE-NEXT:    load i32, ptr
// CODE-NEXT:    sub nsw i32
// ATOM-LABEL: define {{.*}} @_Z4stepji(
// ATOM:         call void @llvm.lifetime.end.p0(ptr
// ATOM-NEXT:    br label %{{[0-9]+}}, !dbg [[BR:![0-9]+]]
unsigned A[96];
unsigned step(unsigned s, int m) {
  for (int i = m - 1; i >= 0; --i) {
    unsigned k = i * 3;
    s ^= A[k % 96];
  }
  return s;
}

// The arms of the if meet, end the body's scope and take the branch to the
// step.
// CODE-LABEL: define {{.*}} @_Z4loopPfii(
// CODE:         fmul float
// CODE:         br label %[[MERGE:[0-9]+]]
// CODE:         fsub float
// CODE:         br label %[[MERGE]]
// CODE-EMPTY:
// CODE-NEXT:  {{^}}[[MERGE]]:
// CODE-NEXT:    call void @llvm.lifetime.end.p0(ptr
// CODE-NEXT:    br label %[[LSTEP:[0-9]+]]
// CODE-EMPTY:
// CODE-NEXT:  {{^}}[[LSTEP]]:
// CODE-NEXT:    load i32, ptr
// CODE-NEXT:    add nsw i32
void loop(float *v, int n, int t) {
  for (int i = 0; i < n; ++i) {
    float x = v[i];
    if (x > t)
      v[i] = x * 2;
    else
      v[i] = x - 1;
  }
}

// A scope with a cleanup in a loop with a continue.
// CODE-LABEL: define {{.*}} @_Z12guardedSkipsi(
void guardedSkips(int n) {
  for (int i = 0; i < n; ++i) {
    Guard g;
    if (pick(i))
      continue;
    use(i);
  }
}

#ifdef TRY
void guardedTry(int n) {
  try {
    guardedSkips(n);
    for (int i = 0; i < n; ++i) {
      Guard g;
      use(pick(i));
    }
  } catch (...) {
  }
}
#endif

// The copy keeps the atom of the branch.
// ATOM: [[BR]] = !DILocation({{.*}}atomGroup: {{[0-9]+}}, atomRank: {{[0-9]+}})

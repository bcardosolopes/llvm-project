// RUN: %clang_cc1 -triple aarch64-none-linux-android28 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir %s -o %t.cir
// RUN: FileCheck --check-prefix=CIR --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android28 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -O1 -emit-llvm %s -o %t.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.ll %s

// A member read from a call's aggregate result, evaluated between two calls
// that may throw while a cleanup is pending, must read the temporary after
// the call has stored into it. The second call used to join the first call's
// synthetic try, and the load of the member, emitted between the two calls,
// was moved above that try, before the store of the call result. The
// argument was then undefined. An app shipped this in HPKE, where
// `getAEADParams(aeadId).lenKey` sized the AEAD key.

struct Params {
  unsigned short lenKey;
  unsigned short lenNonce;
  unsigned short lenTag;
};
struct Guard {
  ~Guard();
};
Params getParams(unsigned short);
int keep(const Guard &);
int expand(unsigned short, int);

int f() {
  Guard g;
  return expand(getParams(3).lenKey, keep(g));
}

// CIR-LABEL: cir.func {{.*}}@_Z1fv
// CIR:         %[[TMP:.*]] = cir.alloca !rec_Params, {{.*}} ["ref.tmp0"]
// CIR-NOT:     cir.get_member %[[TMP]]
// CIR:         %[[RES:.*]] = cir.call exception @_Z9getParamst(
// CIR:         cir.store {{.*}}%[[RES]], %[[TMP]]
// CIR:         %[[KEY_PTR:.*]] = cir.get_member %[[TMP]][0] {name = "lenKey"}
// CIR:         %[[KEY:.*]] = cir.load {{.*}}%[[KEY_PTR]]
// CIR:         cir.call exception @_Z4keepRK5Guard(
// CIR:         cir.call exception @_Z6expandti(%[[KEY]],

// LLVM-LABEL: define {{.*}}@_Z1fv(
// LLVM:         %[[RES:.*]] = invoke i48 @_Z9getParamst(i16 noundef 3)
// LLVM:         %[[KEY:.*]] = trunc i48 %[[RES]] to i16
// LLVM-NOT:     undef
// LLVM:         invoke noundef i32 @_Z6expandti(i16 noundef %[[KEY]], i32

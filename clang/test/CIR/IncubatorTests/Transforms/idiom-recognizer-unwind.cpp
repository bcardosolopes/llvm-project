// The idiom recognizer leaves a call that can unwind into a try as a call.
// The raised ops carry no exception or cleanup state, and LoweringPrepare
// turns them back into plain calls. In `in_try`, std::find owns the cleanup
// of a synthetic try that the next call to `Arr::end` shares; raising it made
// FlattenCFG assert in buildLandingPads ("expected prior representative
// cleanup for shared synthetic try"). Without exceptions the call is raised.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -fclangir-idiom-recognizer \
// RUN:   -emit-cir -mmlir --mlir-print-ir-after=cir-idiom-recognizer %s \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -fclangir-idiom-recognizer \
// RUN:   -fclangir-lib-opt -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM

namespace std {
template <class It, class T> It find(It first, It last, const T &value);
}

struct Arr {
  Arr();
  ~Arr();
  int *begin();
  int *end();
};

// CIR-LABEL: cir.func{{.*}} @_Z6in_tryi(
// CIR: cir.call exception @_ZSt4findIPiiET_S1_S1_RKT0_({{.*}}) {{.*}} cleanup {
// CIR: cir.call exception @_ZN3Arr3endEv({{.*}}) {cir.share_synthetic_cleanup}
// CIR-NOT: cir.std.find
// CIR: cir.return
// LLVM-LABEL: define {{.*}} @_Z6in_tryi(
// LLVM: invoke {{.*}} @_ZSt4findIPiiET_S1_S1_RKT0_(
int in_try(int v) {
  Arr arr;
  if (std::find(arr.begin(), arr.end(), v) == arr.end())
    return 0;
  return 1;
}

// CIR-LABEL: cir.func{{.*}} @_Z9no_unwindPiS_i(
// CIR: cir.std.find(
// LLVM-LABEL: define {{.*}} @_Z9no_unwindPiS_i(
// LLVM: call {{.*}} @_ZSt4findIPiiET_S1_S1_RKT0_(
int no_unwind(int *b, int *e, int v) { return std::find(b, e, v) == e; }

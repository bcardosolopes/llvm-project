// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefixes=ALL,FOLD,PURE
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-rewrites=pure -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefixes=ALL,NOFOLD,PURE
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-rewrites=fold -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefixes=ALL,FOLD,NOPURE
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-rewrites=nonsense -I %S/Inputs %s -o - 2>&1 \
// RUN:   | FileCheck %s --check-prefixes=ALL,NOFOLD,NOPURE,UNKNOWN

// -cir-std-containers-rewrites applies only the rewrite kinds it names, so a
// slot can turn on a kind an audit cleared without the others. A name that
// is not a kind turns nothing on.

#include "std-containers-audit.h"

void use(const std::string &);

// UNKNOWN: warning: -cir-std-containers-rewrites: unknown kind 'nonsense'

// ALL-LABEL: cir.func dso_local @_Z4foldv
// FOLD: cir.const #cir.int<3> : !u64i
// FOLD-NOT: 4sizeEv
// NOFOLD: cir.call {{.*}}4sizeEv
// ALL: cir.return
size_t fold() {
  std::string s("abc");
  return s.size();
}

// The string escapes to use(), so size() stays a call; it is a verified
// observer.
// ALL-LABEL: cir.func dso_local @_Z7observev
// PURE: 4sizeEv{{.*}}side_effect(pure)
// NOPURE-NOT: side_effect(pure)
// ALL: cir.return
size_t observe() {
  std::string s("abc");
  use(s);
  return s.size();
}

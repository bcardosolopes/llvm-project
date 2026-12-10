// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s
// One more store into the object, read back into a local: still deleted.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_RESET_EXTRA=__rep_.__l.__size_ = 0; size_t __n = __rep_.__l.__size_; (void)__n' \
// RUN:   | FileCheck %s
// A write outside the object, through a pointer it holds.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_RESET_EXTRA=*__rep_.__l.__data_ = 0' | FileCheck %s --check-prefix=KEEP
// A write to a global.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_RESET_EXTRA=__libcxx22_test_sink = 1' | FileCheck %s --check-prefix=KEEP
// A read-back of the object that escapes: to a global, and to an unknown
// callee.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_RESET_EXTRA=__libcxx22_test_escape = __rep_.__l.__data_' \
// RUN:   | FileCheck %s --check-prefix=KEEP
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_RESET_EXTRA=__libcxx22_test_use(__rep_.__s.__data_)' \
// RUN:   | FileCheck %s --check-prefix=KEEP
// A load through a pointer the object holds, which could fault.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_RESET_EXTRA=_CharT __c = *__rep_.__l.__data_; (void)__c' \
// RUN:   | FileCheck %s --check-prefix=KEEP
// A store into the object through a cast, which the check does not follow.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_RESET_EXTRA=*reinterpret_cast<long *>(&__rep_) = 0' \
// RUN:   | FileCheck %s --check-prefix=KEEP
// A volatile store into the object, and a bit-field store, which the check
// does not follow.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_RESET_EXTRA=*const_cast<volatile unsigned long *>(&__rep_.__l.__size_) = 0' \
// RUN:   | FileCheck %s --check-prefix=KEEP
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   '-DLIBCXX22_RESET_EXTRA=__rep_.__s.__size_ = 0' | FileCheck %s --check-prefix=KEEP
// A store of the address of a thread_local, whose first access in a thread
// runs its constructor.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - -DTLS_INIT \
// RUN:   '-DLIBCXX22_RESET_EXTRA=__rep_.__l.__size_ = (size_t)&__tl_noisy.v' \
// RUN:   | FileCheck %s --check-prefix=KEEP

// libc++ 22's string destructor calls __reset_internal_buffer, which ends
// with `__rep_ = __new_rep`. For a short string, that store into the object
// being destroyed is the only effect left, and no program may read the
// object after its destructor, so the destructor call is deleted. Any other
// write, a load through a pointer the object holds, a value read back from
// the object that leaves the destructor, or an access to a thread_local that
// runs its constructor keeps the call.

#ifdef TLS_INIT
struct Noisy {
  Noisy();
  int v;
};
thread_local Noisy __tl_noisy;
#endif

#include "std-containers-libcxx22.h"

// CHECK-LABEL: cir.func dso_local @_Z10dtor_shortv
// CHECK-NOT: D1Ev
// CHECK-NOT: D2Ev
// CHECK: cir.return
// KEEP-LABEL: cir.func dso_local @_Z10dtor_shortv
// KEEP-NOT: {{^ *cir\.func }}
// KEEP: cir.call {{.*}}@_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED{{[12]}}Ev
void dtor_short() {
  std::string s("short");
  (void)s.size();
}

// A long string keeps its destructor.
// CHECK-LABEL: cir.func dso_local @_Z9dtor_longv
// CHECK-NOT: {{^ *cir\.func }}
// CHECK: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED{{[12]}}Ev(
void dtor_long() {
  std::string s("this literal is longer than twenty-two characters");
  (void)s.size();
}

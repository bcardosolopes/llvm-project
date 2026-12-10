// RUN: split-file %s %t
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %t/containers.cpp -o - \
// RUN:   | FileCheck %s

// The first access to a thread_local in a thread runs its dynamic initializer.
// Before LoweringPrepare, the wrapper function of the thread_local holds only
// the cir.get_global; LoweringPrepare puts the call of the initializer in
// front of it. The std-container passes run on the wrapper as it is, so
// they must count that access as code that may write anything. Each case has
// a twin without the thread_local, which shows that the rewrite fires there.

//--- containers.cpp
#include "std-containers-audit.h"

void reg(std::string *);
void reg(std::vector<int> *);

// A fact about an escaped object does not survive the access, because the
// initializer can reach the object (ContainerDataFlow, which follows the call
// into the wrapper).

std::string *gs;
struct TS {
  TS() : v(1) { gs->append("and now longer than the inline buffer holds"); }
  int v;
};
thread_local TS ts;

// CHECK-LABEL: cir.func dso_local @_Z14size_after_tlsv
// CHECK-NOT: {{^ *cir\.func }}
// CHECK: cir.call {{.*}}@_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv
// CHECK: cir.return
int size_after_tls() {
  std::string s;
  reg(&s);
  s.clear();
  int x = ts.v;
  return int(s.size()) * 10 + x;
}

// CHECK-LABEL: cir.func dso_local @_Z16size_without_tlsv
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
int size_without_tls() {
  std::string s;
  reg(&s);
  s.clear();
  return int(s.size()) * 10;
}

// A `__thread` declaration has no initializer to run, so the fold stays.
extern __thread int et;

// CHECK-LABEL: cir.func dso_local @_Z21size_after_extern_tlsv
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
int size_after_extern_tls() {
  std::string s;
  reg(&s);
  s.clear();
  int x = et;
  return int(s.size()) * 10 + x;
}

// An `extern thread_local` is read through its wrapper, which calls the
// `_ZTH` function of the variable, an unknown call. So the fact goes.
extern thread_local int etl;

// CHECK-LABEL: cir.func dso_local @_Z30size_after_extern_thread_localv
// CHECK-NOT: {{^ *cir\.func }}
// CHECK: cir.call {{.*}}@_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv
// CHECK: cir.return
int size_after_extern_thread_local() {
  std::string s;
  reg(&s);
  s.clear();
  int x = etl;
  return int(s.size()) * 10 + x;
}

std::vector<int> *gv;
struct TV {
  TV() : v(1) { gv->push_back(-1); }
  int v;
};
thread_local TV tv;

// CHECK-LABEL: cir.func dso_local @_Z21vector_size_after_tlsv
// CHECK-NOT: {{^ *cir\.func }}
// CHECK: cir.call {{.*}}@_ZNKSt3__16vectorIiNS_9allocatorIiEEE4sizeEv
// CHECK: cir.return
int vector_size_after_tls() {
  std::vector<int> v;
  reg(&v);
  v.clear();
  int x = tv.v;
  return int(v.size()) * 10 + x;
}

// CHECK-LABEL: cir.func dso_local @_Z23vector_size_without_tlsv
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
int vector_size_without_tls() {
  std::vector<int> v;
  reg(&v);
  v.clear();
  return int(v.size()) * 10;
}

// The push-loop rewrite needs nothing in the loop but the append to write
// outside the locals of the function (writesNoOutsideObject, which asks
// isWriteFreeFunction about the wrapper). Here the initializer appends to
// the vector, so a push_back without the growth path would write past the
// reservation.

// CHECK-LABEL: cir.func dso_local @_Z13fill_with_tlsRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: {{^ *cir\.func |9push_backERKi\.spec\.}}
// CHECK: cir.call {{.*}}@_ZNSt3__16vectorIiNS_9allocatorIiEEE9push_backERKi(
// CHECK-NOT: 9push_backERKi.spec.
// CHECK: cir.return
void fill_with_tls(std::vector<int> &v, int n) {
  v.clear();
  v.reserve(n);
  for (int i = 0; i < n; ++i)
    v.push_back(i + tv.v);
}

// CHECK-LABEL: cir.func dso_local @_Z16fill_without_tlsRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: {{^ *cir\.func }}
// CHECK: cir.call {{.*}}@_ZNSt3__16vectorIiNS_9allocatorIiEEE9push_backERKi.spec.
// CHECK: cir.return
void fill_without_tls(std::vector<int> &v, int n) {
  v.clear();
  v.reserve(n);
  for (int i = 0; i < n; ++i)
    v.push_back(i);
}

// The class hierarchy pass runs in a compile only when
// -clangir-hierarchy-devirt or -clangir-hierarchy-vfe asks for it. Without
// either, the CIR pipeline is unchanged: the pass writes no counts, and with
// no option at all the module carries no table and no raised call.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-hierarchy-stats-dir=- %s -o %t.off.cir \
// RUN:   2>&1 | FileCheck %s --check-prefix=QUIET --allow-empty
// RUN: FileCheck %s --input-file=%t.off.cir --check-prefix=NOTABLE
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-class-hierarchy \
// RUN:   -mllvm -clangir-hierarchy-stats-dir=- %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=QUIET --allow-empty
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-hierarchy-devirt \
// RUN:   -mllvm -clangir-hierarchy-stats-dir=- %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=RAN
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-hierarchy-vfe \
// RUN:   -mllvm -clangir-hierarchy-stats-dir=- %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=RAN

struct Base {
  virtual int f();
  virtual ~Base();
};
struct Derived : Base {
  int f() override;
};
int call(Base *b) { return b->f(); }
int local() {
  Derived d;
  return call(&d);
}

// QUIET-NOT: cir-hierarchy-stats
// NOTABLE-NOT: cir.class_info
// NOTABLE-NOT: cir.vtable.load_virtual_fn
// NOTABLE: cir.vtable.get_virtual_fn_addr
// RAN: cir-hierarchy-stats: {"module":

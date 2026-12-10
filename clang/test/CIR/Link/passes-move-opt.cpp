// cir-link --passes runs CIR passes on the merged module, where a pass sees
// every definition in the library. cir-move-opt is the motivating case: a
// copy can only become a move if the type's move function is in the module,
// and a TU that never calls it never even declares it. Here a.cpp copies a
// Plain whose move assignment only b.cpp defines. Linked alone, a.o has no
// move function to turn the copy into; linked with b.o, it does.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir -fclangir-fat-objects \
// RUN:   -O1 -c %t/a.cpp -o %t/a.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir -fclangir-fat-objects \
// RUN:   -O1 -c %t/b.cpp -o %t/b.o
//
// RUN: cir-link %t/a.o -o %t/alone.cir \
// RUN:   --passes='builtin.module(cir-move-opt)' 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ALONE
// ALONE: a.cpp:[[#COPY:]]:{{[0-9]+}}: remark: [CIR-PASS-MISSED:cir-move-opt] no move constructor/assignment available for the copied type
// ALONE-NOT: see current operation
//
// RUN: cir-link %t/a.o %t/b.o -o %t/linked.cir --emit-bytecode=false \
// RUN:   --passes='builtin.module(cir-move-opt)' \
// RUN:   --pass-remarks-output=%t/linked.remarks 2>&1 \
// RUN:   | FileCheck %s --check-prefix=QUIET --allow-empty
// RUN: FileCheck %s --check-prefix=LINKED --input-file=%t/linked.remarks
// RUN: FileCheck %s --check-prefix=IR --input-file=%t/linked.cir
// QUIET-NOT: remark:
// Unless told otherwise, cir-link has the points-to analysis solve per
// function on a merged module, with the link-time budgets.
// RUN: FileCheck %s --check-prefix=DEFAULT-KNOBS --input-file=%t/linked.cir
// DEFAULT-KNOBS: cir.opt_knobs = {"cir-points-to-analysis" = {MaxFunctionOperations = 2000 : i64, MaxSolverWorkAbsolute = 25000 : i64, MinSolverWork = 25000 : i64, PerFunction = 1 : i64}}
// LINKED: a.cpp:[[#COPY:]]:{{[0-9]+}}: remark: [CIR-PASS:cir-move-opt] transformed copy into move
// IR-LABEL: cir.func {{.*}}@_Z8copyDeadv(
// IR: cir.call @_ZN5PlainaSEOS_(
// IR-NOT: cir.call @_ZN5PlainaSERKS_(
// IR: cir.return
//
// --opt-knobs replaces that: solving the module as one problem, the result
// is the same.
// RUN: echo '{"cir-points-to-analysis": {"PerFunction": 0, "MaxPointsToSetSize": 50}}' > %t/knobs.json
// RUN: cir-link %t/a.o %t/b.o -o %t/knobbed.cir --emit-bytecode=false \
// RUN:   --passes='builtin.module(cir-move-opt)' --opt-knobs=%t/knobs.json \
// RUN:   --pass-remarks-output=%t/knobbed.remarks
// RUN: FileCheck %s --check-prefix=LINKED --input-file=%t/knobbed.remarks
// RUN: FileCheck %s --check-prefix=KNOBS --input-file=%t/knobbed.cir
// KNOBS: cir.opt_knobs = {"cir-points-to-analysis" = {MaxPointsToSetSize = 50 : i64{{.*}}}}
//
// RUN: not cir-link %t/a.o -o %t/bad.cir --passes='builtin.module(no-such-pass)' \
// RUN:   2>&1 | FileCheck %s --check-prefix=BAD
// BAD: cir-link: --passes: {{.*}}no-such-pass

//--- a.cpp
struct Plain {
  int v = 0;
  Plain() = default;
  Plain &operator=(const Plain &o);
  Plain &operator=(Plain &&o);
};

int copyDead() {
  Plain a, b;
  a.v = 1;
  b = a;
  return b.v;
}

//--- b.cpp
struct Plain {
  int v = 0;
  Plain() = default;
  Plain &operator=(const Plain &o);
  Plain &operator=(Plain &&o);
};

Plain &Plain::operator=(const Plain &o) {
  v = o.v;
  return *this;
}
Plain &Plain::operator=(Plain &&o) {
  v = o.v;
  return *this;
}

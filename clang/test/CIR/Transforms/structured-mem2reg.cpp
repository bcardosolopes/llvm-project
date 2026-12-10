// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-cir -O1 -fcxx-exceptions -fexceptions %s -o %t.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg{remarks=true}))' -mlir-print-op-on-diagnostic=false -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --input-file=%t.out.cir
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg{remarks=true op-results=false}))' -mlir-print-op-on-diagnostic=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=NORESULTS
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-hoist-allocas,cir-flatten-cfg)' --verify-each -o /dev/null
// RUN: %clang_cc1 -triple aarch64-none-linux-android24 -fclangir -emit-cir -O1 -fcxx-exceptions -fexceptions -mllvm -clangir-structured-mem2reg %s -o - | FileCheck %s --check-prefix=DRIVER

// Locals whose loads and stores sit under the structured ops, promoted while
// the function is still structured, and the ones the pass leaves in memory.

int g(int);
void use(int);
void mayThrow(int);

// A parameter read only inside cir.if is replaced by the argument.
// CHECK-LABEL: cir.func{{.*}} @_Z8readInIfib(
// CHECK-NOT:     cir.alloca
// CHECK:         cir.if
// CHECK:           cir.call @_Z1gi(%arg0)
// CHECK:       cir.return %arg0
int readInIf(int a, bool c) {
  if (c)
    return g(a);
  return a;
}

// A value stored inside cir.if and read only there needs no value after it.
// CHECK-LABEL: cir.func{{.*}} @_Z13storeInIfDeadib(
// CHECK-NOT:     cir.alloca
// CHECK:         cir.if
// CHECK:           %[[V:.*]] = cir.call @_Z1gi(%arg0)
// CHECK:           cir.call @_Z3usei(%[[V]])
int storeInIfDead(int a, bool c) {
  int x = a;
  if (c) {
    x = g(a);
    use(x);
  }
  return a;
}

// A value stored in one branch and read after the cir.if becomes a result of
// the if. The else region the if now needs yields the value from before it.
// Without op-results, the slot stays.
// NORESULTS-DAG: remark: 'x' not promoted: exit-value at cir.if
// CHECK-LABEL: cir.func{{.*}} @_Z9storeInIfib(
// CHECK-NOT:     cir.alloca
// CHECK:         %[[X:.*]] = cir.if %arg1 -> !s32i {
// CHECK-NEXT:      %[[G:.*]] = cir.call @_Z1gi(%arg0)
// CHECK-NEXT:      cir.yield %[[G]] : !s32i
// CHECK-NEXT:    } else {
// CHECK-NEXT:      cir.yield %arg0 : !s32i
// CHECK-NEXT:    }
// CHECK-NEXT:    cir.return %[[X]] : !s32i
int storeInIf(int a, bool c) {
  int x = a;
  if (c)
    x = g(a);
  return x;
}

// A loop-invariant local read in the body of a loop, and a local of the body
// written before it is read in each iteration, are promoted. The induction
// variable is loop-carried and stays in memory.
// REMARK-DAG: remark: 'i' not promoted: loop-carried at cir.for
// CHECK-LABEL: cir.func{{.*}} @_Z10readInLoopii(
// CHECK:         cir.alloca !s32i, !cir.ptr<!s32i>, ["i", init]
// CHECK-NOT:     cir.alloca
// CHECK:         cir.for
// CHECK:           %[[T:.*]] = cir.call @_Z1gi
// CHECK:           cir.call @_Z3usei(%[[T]])
// CHECK:           cir.call @_Z3usei(%arg1)
// CHECK:       cir.return %arg1
int readInLoop(int n, int k) {
  for (int i = 0; i < n; ++i) {
    int t = g(i);
    if (t)
      use(t);
    use(k);
  }
  return k;
}

// A sum carried across iterations stays in memory.
// REMARK-DAG: remark: 's' not promoted: loop-carried at cir.while
int sumWhile(int n) {
  int s = 0;
  int i = 0;
  while (i < n) {
    s += g(i);
    ++i;
  }
  return s;
}

// A value stored in a scope and read after it becomes a result of the scope.
// NORESULTS-DAG: remark: 'r' not promoted: exit-value at cir.scope
// CHECK-LABEL: cir.func{{.*}} @_Z6scopedi(
// CHECK-NOT:     cir.alloca
// CHECK:         %[[R:.*]] = cir.scope {
// CHECK-NEXT:      %[[T:.*]] = cir.call @_Z1gi(%arg0)
// CHECK-NEXT:      cir.yield %[[T]] : !s32i
// CHECK-NEXT:    } : !s32i
// CHECK-NEXT:    cir.return %[[R]] : !s32i
int scoped(int a) {
  int r;
  {
    int t = g(a);
    r = t;
  }
  return r;
}

// A handler reads the value before the try: promoted. A handler that reads a
// value the try region changes keeps its slot.
// CHECK-LABEL: cir.func{{.*}} @_Z10tryReadOldi(
// CHECK-NOT:     cir.alloca !s32i, !cir.ptr<!s32i>, ["x"
// CHECK:         cir.try
int tryReadOld(int a) {
  int x = a + 1;
  try {
    mayThrow(a);
  } catch (...) {
    return x;
  }
  return 0;
}
// REMARK-DAG: remark: 'x' not promoted: exception at cir.try
int tryReadNew(int a) {
  int x = a;
  try {
    x = g(a);
    mayThrow(x);
  } catch (...) {
    return x;
  }
  return 0;
}

// Reads in the cases of a flat switch are promoted.
// CHECK-LABEL: cir.func{{.*}} @_Z10switchReadii(
// CHECK-NOT:     cir.alloca !s32i, !cir.ptr<!s32i>, ["x"
// CHECK:         cir.switch
int switchRead(int k, int a) {
  int x = a * 3;
  switch (k) {
  case 1:
    use(x);
    break;
  case 2:
    use(x + 1);
    [[fallthrough]];
  default:
    use(x + 2);
    break;
  }
  return a;
}

// A value stored in a case and read after the switch would need a result of
// the switch.
// REMARK-DAG: remark: 'y' not promoted: exit-value at cir.switch
int switchStore(int k, int a) {
  int y = 0;
  switch (k) {
  case 1:
    y = a;
    break;
  default:
    break;
  }
  return y;
}

// The arms of a ternary read a promoted local.
// CHECK-LABEL: cir.func{{.*}} @_Z4ternbi(
// CHECK-NOT:     cir.alloca !s32i, !cir.ptr<!s32i>, ["v"
// CHECK:         cir.ternary
int tern(bool c, int a) {
  int v = a + 7;
  int w = c ? g(v) : v;
  return w;
}

// A ternary that stores a local gets a second result for it, after the
// value of the expression.
// CHECK-LABEL: cir.func{{.*}} @_Z9ternStorebi(
// CHECK-NOT:     cir.alloca
// CHECK:         %[[T:.*]]:2 = cir.ternary(%arg0, true {
// CHECK:           cir.yield %{{.*}}, %arg1 : !s32i, !s32i
// CHECK:         }, false {
// CHECK:           cir.yield %{{.*}}, %{{.*}} : !s32i, !s32i
// CHECK:         }) : (!cir.bool) -> (!s32i, !s32i)
// CHECK:         cir.binop(add, %[[T]]#0, %[[T]]#1)
int ternStore(bool c, int a) {
  int y = 0;
  int w = c ? (y = a, 1) : 2;
  return w + y;
}

// `r` is promoted first, so the store into `y` stores the ternary's value.
// Promoting `y` then gives the ternary a new result: the store's value is
// the copy's first result.
// CHECK-LABEL: cir.func{{.*}} @_Z13rebuiltResultbbi(
// CHECK-NOT:     cir.alloca
// CHECK:         %[[T:.*]]:2 = cir.ternary(%arg0, true {
// CHECK:         }) : (!cir.bool) -> (!s32i, !s32i)
// CHECK-NEXT:    cir.call @_Z3usei(%[[T]]#1)
// CHECK-NEXT:    %[[Y:.*]] = cir.if %arg1 -> !s32i {
// CHECK-NEXT:      cir.yield %[[T]]#0 : !s32i
// CHECK-NEXT:    } else {
// CHECK-NEXT:      cir.yield %[[T]]#1 : !s32i
// CHECK-NEXT:    }
// CHECK-NEXT:    cir.return %[[Y]] : !s32i
int rebuiltResult(bool c, bool d, int a) {
  int r;
  int y = 0;
  r = c ? (y = a, 7) : g(8);
  use(y);
  if (d)
    y = r;
  return y;
}

// The variable a while condition declares is stored in the condition region
// and read in the body: a value into the body region from another region.
// REMARK-DAG: remark: 'v' not promoted: loop-carried at cir.while
int whileCond(int a) {
  while (int v = g(a))
    use(v);
  return a;
}

// A function with a goto keeps all its slots.
// REMARK-DAG: remark: not promoted: function at cir.goto
int withGoto(int a) {
  int r = a;
  if (a)
    goto done;
  r = g(a);
done:
  return r;
}

// A volatile local stays in memory.
// REMARK-DAG: remark: 'v' not promoted: use
int volatileLocal(int a) {
  volatile int v = a;
  return v;
}

// Storing a local's own value back is promoted.
// CHECK-LABEL: cir.func{{.*}} @_Z10selfAssigni(
// CHECK-NOT:     cir.alloca
// CHECK:       cir.return %arg0
int selfAssign(int a) {
  int x = a;
  x = x;
  return x;
}

// Each of these stores a parameter on one path, so the value after the op
// is a join of two parameters. Except for the if, promoting the slot needs a
// value the pass does not make. If the pass dropped the edge that skips the
// store, the join would see only the stored parameter and promote it
// wrongly.

// The edge from before a cir.if without an else: the else region yields the
// value from before the if.
// NORESULTS-DAG: remark: 'x' not promoted: exit-value at cir.if
// CHECK-LABEL: cir.func{{.*}} @_Z6ifSkipiib(
// CHECK-NOT:     cir.alloca
// CHECK:         %[[X:.*]] = cir.if %arg2 -> !s32i {
// CHECK-NEXT:      cir.yield %arg1 : !s32i
// CHECK-NEXT:    } else {
// CHECK-NEXT:      cir.yield %arg0 : !s32i
// CHECK-NEXT:    }
// CHECK-NEXT:    cir.return %[[X]] : !s32i
int ifSkip(int a, int b, bool c) {
  int x = a;
  if (c)
    x = b;
  return x;
}

// The edge past a switch with no default case.
// REMARK-DAG: remark: 'y' not promoted: exit-value at cir.switch
// CHECK-LABEL: cir.func{{.*}} @_Z6swSkipiii(
// CHECK:         cir.alloca !s32i, !cir.ptr<!s32i>, ["y", init]
int swSkip(int k, int a, int b) {
  int y = a;
  switch (k) {
  case 1:
    y = b;
    break;
  }
  return y;
}

// The fallthrough edge into a case.
// REMARK-DAG: remark: 'y' not promoted: case-entry at cir.case
// CHECK-LABEL: cir.func{{.*}} @_Z6swFalliii(
// CHECK:         cir.alloca !s32i, !cir.ptr<!s32i>, ["y", init]
int swFall(int k, int a, int b) {
  int y = a;
  switch (k) {
  case 1:
    y = b;
    [[fallthrough]];
  case 2:
    use(y);
    break;
  default:
    break;
  }
  return a;
}

// The edge from a break out of a loop.
// CHECK-LABEL: cir.func{{.*}} @_Z3brkiii(
// CHECK:         cir.alloca !s32i, !cir.ptr<!s32i>, ["x", init]
int brk(int n, int a, int b) {
  int x = a;
  for (int i = 0; i < n; ++i) {
    x = a;
    if (i == 3) {
      x = b;
      break;
    }
  }
  return x;
}

// The edge from a continue.
// CHECK-LABEL: cir.func{{.*}} @_Z4contiii(
// CHECK:         cir.alloca !s32i, !cir.ptr<!s32i>, ["x", init]
int cont(int n, int a, int b) {
  int x = a;
  int i = 0;
  while (i++ < n) {
    if (i == n) {
      x = b;
      continue;
    }
    x = a;
  }
  return x;
}

// The edge from a handler to the code after the try.
// CHECK-LABEL: cir.func{{.*}} @_Z7handleriii(
// CHECK:         cir.alloca !s32i, !cir.ptr<!s32i>, ["x", init]
int handler(int a, int b, int c) {
  int x = a;
  try {
    mayThrow(a);
    x = b;
  } catch (...) {
    x = c;
  }
  return x;
}

// By default, a type CallConvLowering may coerce stays in memory: a 128-bit
// integer and a record.
// CHECK-LABEL: cir.func{{.*}} @_Z4widenb(
// CHECK:         cir.alloca !s128i, !cir.ptr<!s128i>, ["x", init]
__int128 wide(__int128 a, bool c) {
  __int128 x = a;
  if (c)
    use(1);
  return x;
}
struct P {
  int u, v;
};
// CHECK-LABEL: cir.func{{.*}} @_Z3rec1Pb(
// CHECK:         cir.alloca !rec_P, !cir.ptr<!rec_P>, ["q", init]
int rec(P p, bool c) {
  P q = p;
  if (c)
    use(q.u);
  return q.v;
}

// `t` becomes a result of the if that feeds a branch, and the dead `&&`
// leaves a block that passes its value on: FlattenCFG must keep that block
// when it folds the branch on the constant.
// CHECK-LABEL: cir.func{{.*}} @_Z12shortCircuitib(
// CHECK-NOT:     cir.alloca !cir.bool
bool hb(int);
void shortCircuit(int a, bool c) {
  bool t = a > 1;
  if (c) {
    t = hb(a) && hb(a + 1);
    t = true;
  }
  if (t)
    use(a);
}

// The driver option runs the pass in the compile.
// DRIVER-LABEL: cir.func{{.*}} @_Z8readInIfib(
// DRIVER-NOT:     cir.alloca
// DRIVER:       cir.return %arg0

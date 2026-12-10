// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-raise -mllvm -cir-test-container-state \
// RUN:   -I %S/Inputs %s -o - | FileCheck %s --check-prefix=FACTS
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-rewrites=push-loop -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=LOOP
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-rewrites=callee -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=CALLEE

// Break and continue nested in a scope, an if or a ternary of their loop or
// switch. CIRGen wraps every loop body in a cir.scope, so these are the
// usual shapes. The container analyses route such a jump themselves: a
// break to the exit of its loop or switch, a continue to the step or
// condition of its loop. Each consumer is checked: the state analysis (FACTS
// and the folds), the loop room proof (LOOP) and caller-driven clones
// (CALLEE). Jumps out of the body of a cleanup scope are covered in
// std-containers-cleanup-jumps.cpp. Jumps out of a try, a continue in a
// switch, and goto stay unmodeled: those functions get no facts.

#include "std-containers-audit.h"

void sink(std::vector<int> &);
bool ask(int);

//===--- Container state analysis: facts and folds -----------------------===//

// The break skips the clear(): after the loop the string holds 0 or 1
// characters. Without the break's edge it would always be empty and size()
// would fold to 0.
// FACTS-LABEL: cir.func dso_local @_Z17break_skips_cleari
// FACTS: 5clearEv({{.*}}container_facts = "clear: size [1, 1], capacity >= 22, short, contents 'a', local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, 1], capacity >= 22, short, local"
// CHECK-LABEL: cir.func dso_local @_Z17break_skips_cleari
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t break_skips_clear(int n) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    s.push_back('a');
    if (ask(i))
      break;
    s.clear();
  }
  return s.size();
}

// The continue skips the clear(): the string grows from one iteration to
// the next. Without the continue's edge size() would fold to 0.
// FACTS-LABEL: cir.func dso_local @_Z20continue_skips_cleari
// FACTS: 9push_backEc({{.*}}container_facts = "push_back: size [0, inf], capacity >= 22, local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, inf], capacity >= 22, local"
// CHECK-LABEL: cir.func dso_local @_Z20continue_skips_cleari
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t continue_skips_clear(int n) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    s.push_back('a');
    if (ask(i))
      continue;
    s.clear();
  }
  return s.size();
}

// A while loop has no step: the continue goes to the condition.
// FACTS-LABEL: cir.func dso_local @_Z26while_continue_skips_cleari
// FACTS: 9push_backEc({{.*}}container_facts = "push_back: size [0, inf], capacity >= 22, local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, inf], capacity >= 22, local"
// CHECK-LABEL: cir.func dso_local @_Z26while_continue_skips_cleari
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t while_continue_skips_clear(int n) {
  std::string s;
  int i = 0;
  while (i < n) {
    ++i;
    s.push_back('a');
    if (ask(i))
      continue;
    s.clear();
  }
  return s.size();
}

// The step runs only after a continue: both branches of the body continue.
// Sent to the condition instead of the step, the continues would skip the
// append in the step, and size() would fold to 0. (The audit's round 3
// shape `step_only_via_continue`.)
// FACTS-LABEL: cir.func dso_local @_Z22step_only_via_continuei
// FACTS-NOT: size: size [0, 0]
// FACTS: 4sizeEv({{.*}}container_facts = "size: size
// CHECK-LABEL: cir.func dso_local @_Z22step_only_via_continuei
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t step_only_via_continue(int x) {
  std::string s;
  for (int i = 0; i < 2; ++i, s.append("0123456789012345678901234567890")) {
    if (i == x)
      continue;
    else
      continue;
  }
  return s.size();
}

// FACTS-LABEL: cir.func dso_local @_Z20do_break_skips_cleari
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, 1], capacity >= 22, short, local"
// CHECK-LABEL: cir.func dso_local @_Z20do_break_skips_cleari
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t do_break_skips_clear(int n) {
  std::string s;
  int i = 0;
  do {
    s.push_back('a');
    if (ask(i))
      break;
    s.clear();
  } while (++i < n);
  return s.size();
}

// The break sits in three ifs and two scopes inside the loop body.
// FACTS-LABEL: cir.func dso_local @_Z12nested_breaki
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, 1], capacity >= 22, short, local"
// CHECK-LABEL: cir.func dso_local @_Z12nested_breaki
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t nested_break(int n) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    s.push_back('a');
    {
      int k = i * 2;
      if (ask(k)) {
        int m = k + 1;
        if (ask(m)) {
          int q = m + 1;
          if (ask(q))
            break;
        }
      }
    }
    s.clear();
  }
  return s.size();
}

// The break leaves only the inner loop: the outer body's clear() runs after
// it, so the string is empty after the outer loop and size() folds to 0.
// FACTS-LABEL: cir.func dso_local @_Z11inner_breakii
// FACTS: 5clearEv({{.*}}container_facts = "clear: size [1, 1], capacity >= 22, short, contents 'a', local"
// FACTS: 5clearEv({{.*}}container_facts = "clear: size [0, 1], capacity >= 22, short, local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, 0], capacity >= 22, short, contents '', local"
// CHECK-LABEL: cir.func dso_local @_Z11inner_breakii
// CHECK: cir.const #cir.int<0> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
size_t inner_break(int n, int m) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    for (int j = 0; j < m; ++j) {
      s.push_back('a');
      if (ask(j))
        break;
      s.clear();
    }
    s.clear();
  }
  return s.size();
}

// A break in an if in a case leaves only the switch: the clear() after the
// switch runs, and size() folds to 0.
// FACTS-LABEL: cir.func dso_local @_Z20switch_break_in_loopii
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, 0], local"
// CHECK-LABEL: cir.func dso_local @_Z20switch_break_in_loopii
// CHECK: cir.const #cir.int<0> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
size_t switch_break_in_loop(int n, int x) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    switch (x) {
    case 0:
      if (ask(i))
        break;
      s.push_back('a');
      break;
    default:
      break;
    }
    s.clear();
  }
  return s.size();
}

// A break in an if in a case skips the case's clear().
// FACTS-LABEL: cir.func dso_local @_Z24switch_break_skips_clearii
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, inf], local"
// CHECK-LABEL: cir.func dso_local @_Z24switch_break_skips_clearii
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t switch_break_skips_clear(int n, int x) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    switch (x) {
    case 0:
      s.push_back('a');
      if (ask(i))
        break;
      s.clear();
      break;
    }
  }
  return s.size();
}

// A break in a statement expression in an arm of a ternary.
// FACTS-LABEL: cir.func dso_local @_Z13ternary_breaki
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, 1], capacity >= 22, short, local"
// CHECK-LABEL: cir.func dso_local @_Z13ternary_breaki
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t ternary_break(int n) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    s.push_back('a');
    int y = ask(i) ? ({
      if (ask(i + 1))
        break;
      1;
    })
                   : 2;
    if (y)
      s.clear();
    else
      s.clear();
  }
  return s.size();
}

// The continue of a do-while goes to its condition, skipping the
// push_back: the string is empty or holds one character after the loop.
// FACTS-LABEL: cir.func dso_local @_Z22do_continue_skips_pushi
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, 1], capacity >= 22, short, local"
// CHECK-LABEL: cir.func dso_local @_Z22do_continue_skips_pushi
// CHECK-NOT: cir.const #cir.int<1> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t do_continue_skips_push(int n) {
  std::string s("ab");
  int i = 0;
  do {
    s.clear();
    if (ask(i))
      continue;
    s.push_back('a');
  } while (++i < n);
  return s.size();
}

// The break in a scope of case 0 skips the clear() of case 1, which case 0
// falls into otherwise.
// CHECK-LABEL: cir.func dso_local @_Z24switch_fallthrough_breaki
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t switch_fallthrough_break(int x) {
  std::string s;
  switch (x) {
  case 0:
    s.push_back('a');
    {
      int k = x + 1;
      if (ask(k))
        break;
    }
  case 1:
    s.clear();
  }
  return s.size();
}

// A break that touches no container: both size() calls fold to 3, the one
// in the loop and the one after it.
// FACTS-LABEL: cir.func dso_local @_Z14harmless_breakPKii
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [3, 3], capacity >= 22, short, contents 'abc', local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [3, 3], capacity >= 22, short, contents 'abc', local"
// CHECK-LABEL: cir.func dso_local @_Z14harmless_breakPKii
// CHECK: cir.const #cir.int<3> : !u64i
// CHECK: cir.const #cir.int<3> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
size_t harmless_break(const int *p, int n) {
  std::string s("abc");
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    if (p[i] == 0)
      break;
    sum += s.size();
  }
  return sum + s.size();
}

// CHECK-LABEL: cir.func dso_local @_Z17harmless_continuePKii
// CHECK: cir.const #cir.int<3> : !u64i
// CHECK: cir.const #cir.int<3> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
size_t harmless_continue(const int *p, int n) {
  std::string s("abc");
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    if (p[i] == 0)
      continue;
    sum += s.size();
  }
  return sum + s.size();
}

//===--- Loop room proof -------------------------------------------------===//

// The first loop's break skips the clear(), so the second loop starts with
// 0 or 1 elements and 4 more may not fit: its push_back keeps the growth
// path. (Every push_back of the first loop runs on an empty vector: the
// straight-line rule gives it the clone in the full run.)
// LOOP-LABEL: cir.func dso_local @_Z22room_break_skips_cleari
// LOOP-NOT: .spec.
// LOOP: cir.return
// CHECK-LABEL: cir.func dso_local @_Z22room_break_skips_cleari
// CHECK: 9push_backERKi.spec.
// CHECK: 5clearEv
// CHECK: 9push_backERKi(
// CHECK: cir.return
void room_break_skips_clear(int m) {
  std::vector<int> v;
  v.reserve(4);
  for (int k = 0; k < m; ++k) {
    v.push_back(k);
    if (ask(k))
      break;
    v.clear();
  }
  for (int i = 0; i < 4; ++i)
    v.push_back(i);
  sink(v);
}

// LOOP-LABEL: cir.func dso_local @_Z25room_continue_skips_cleari
// LOOP-NOT: .spec.
// LOOP: cir.return
// CHECK-LABEL: cir.func dso_local @_Z25room_continue_skips_cleari
// CHECK-NOT: .spec.
// CHECK: cir.return
void room_continue_skips_clear(int m) {
  std::vector<int> v;
  v.reserve(4);
  for (int k = 0; k < m; ++k) {
    v.push_back(k);
    if (ask(k))
      continue;
    v.clear();
  }
  for (int i = 0; i < 4; ++i)
    v.push_back(i);
  sink(v);
}

// LOOP-LABEL: cir.func dso_local @_Z17room_nested_breaki
// LOOP-NOT: .spec.
// LOOP: cir.return
void room_nested_break(int m) {
  std::vector<int> v;
  v.reserve(4);
  for (int k = 0; k < m; ++k) {
    v.push_back(k);
    {
      int a = k + 1;
      if (ask(a)) {
        int b = a + 1;
        if (ask(b))
          break;
      }
    }
    v.clear();
  }
  for (int i = 0; i < 4; ++i)
    v.push_back(i);
  sink(v);
}

// The inner loop's break leaves only the inner loop: the append runs once
// in every iteration of the outer loop, which reserve(n) covers.
// LOOP-LABEL: cir.func dso_local @_Z16room_inner_breakii
// LOOP: 9push_backERKi.spec.
// LOOP: cir.return
void room_inner_break(int n, int m) {
  std::vector<int> v;
  v.reserve(n);
  for (int i = 0; i < n; ++i) {
    for (int j = 0; j < m; ++j)
      if (ask(j))
        break;
    v.push_back(i);
  }
  sink(v);
}

// The break in the case leaves only the switch: the append runs once in
// every iteration.
// LOOP-LABEL: cir.func dso_local @_Z17room_switch_breakii
// LOOP: 9push_backERKi.spec.
// LOOP: cir.return
void room_switch_break(int n, int x) {
  std::vector<int> v;
  v.reserve(n);
  int acc = 0;
  for (int i = 0; i < n; ++i) {
    switch (x) {
    case 0:
      if (ask(i))
        break;
      acc += 1;
      break;
    default:
      break;
    }
    v.push_back(acc);
  }
  sink(v);
}

// The append in the case does not run in every iteration.
// LOOP-LABEL: cir.func dso_local @_Z18room_switch_appendii
// LOOP-NOT: .spec.
// LOOP: cir.return
void room_switch_append(int n, int x) {
  std::vector<int> v;
  v.reserve(n);
  for (int i = 0; i < n; ++i) {
    switch (x) {
    case 0:
      if (ask(i))
        break;
      v.push_back(i);
      break;
    }
  }
  sink(v);
}

// A break of the appending loop itself: the loop analysis does not take
// the loop.
// LOOP-LABEL: cir.func dso_local @_Z14room_own_breaki
// LOOP-NOT: .spec.
// LOOP: cir.return
void room_own_break(int n) {
  std::vector<int> v;
  v.reserve(n);
  for (int i = 0; i < n; ++i) {
    if (ask(i))
      break;
    v.push_back(i);
  }
  sink(v);
}

// A break in another loop of the function no longer stops the proof.
// LOOP-LABEL: cir.func dso_local @_Z22room_other_loop_breaksPKii
// LOOP: 9push_backERKi.spec.
// LOOP: cir.return
void room_other_loop_breaks(const int *p, int n) {
  int first = 0;
  for (; first < n; ++first)
    if (p[first] == 0)
      break;
  std::vector<int> v;
  v.reserve(n);
  for (int i = 0; i < n; ++i)
    v.push_back(i + first);
  sink(v);
}

//===--- Caller-driven clones (the specializer) --------------------------===//

static size_t spec_break_skips_append(std::string &s, int n) {
  for (int i = 0; i < n; ++i) {
    if (ask(i))
      break;
    s += "0123456789012345678901234567890";
  }
  return s.size();
}
// The callee's append comes before its size() in program order, whether
// or not the break skips it: no clone.
// CALLEE-LABEL: cir.func dso_local @_Z25caller_break_skips_appendi
// CALLEE: cir.call exception @_ZL23spec_break_skips_appendRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEi(
// CALLEE: cir.return
size_t caller_break_skips_append(int n) {
  std::string s("hi");
  return spec_break_skips_append(s, n);
}

static size_t spec_continue_skips_append(std::string &s, int n) {
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    sum += s.size();
    if (ask(i))
      continue;
    s += "0123456789012345678901234567890";
  }
  return sum;
}
// The size() comes before the append in the loop body, but the next
// iteration runs it after the append: no clone.
// CALLEE-LABEL: cir.func dso_local @_Z28caller_continue_skips_appendi
// CALLEE: cir.call exception @_ZL26spec_continue_skips_appendRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEi(
// CALLEE: cir.return
size_t caller_continue_skips_append(int n) {
  std::string s("hi");
  return spec_continue_skips_append(s, n);
}

static size_t spec_nested_break(const std::string &s, int n) {
  size_t sum = s.size();
  for (int i = 0; i < n; ++i) {
    {
      int k = i + 1;
      if (ask(k)) {
        int m = k + 1;
        if (ask(m))
          break;
      }
    }
    sum += i;
  }
  return sum;
}
// A callee with a nested break and no writer is cloned; its size() folds.
// CALLEE-LABEL: cir.func internal private dso_local @_ZL17spec_nested_breakRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEi.spec.
// CALLEE: cir.const #cir.int<2> : !u64i
// CALLEE-NOT: 4sizeEv
// CALLEE: cir.return
// CALLEE-LABEL: cir.func dso_local @_Z19caller_nested_breaki
// CALLEE: cir.call exception @_ZL17spec_nested_breakRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEi.spec.
// CALLEE: cir.return
size_t caller_nested_break(int n) {
  std::string s("hi");
  return spec_nested_break(s, n);
}

static size_t spec_inner_break(std::string &s, int n, int m) {
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    for (int j = 0; j < m; ++j) {
      sum += s.size();
      if (ask(j))
        break;
    }
    s += "0123456789012345678901234567890";
  }
  return sum;
}
// The inner loop's break leaves only the inner loop; the append after it
// runs before the next iteration's size(): no clone.
// CALLEE-LABEL: cir.func dso_local @_Z18caller_inner_breakii
// CALLEE: cir.call exception @_ZL16spec_inner_breakRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEii(
// CALLEE: cir.return
size_t caller_inner_break(int n, int m) {
  std::string s("hi");
  return spec_inner_break(s, n, m);
}

static size_t spec_inner_break_read(const std::string &s, int n, int m) {
  size_t sum = 0;
  for (int i = 0; i < n; ++i)
    for (int j = 0; j < m; ++j) {
      if (ask(j))
        break;
      sum += s.size();
    }
  return sum;
}
// CALLEE-LABEL: cir.func internal private dso_local @_ZL21spec_inner_break_readRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEii.spec.
// CALLEE: cir.const #cir.int<2> : !u64i
// CALLEE-NOT: 4sizeEv
// CALLEE: cir.return
// CALLEE-LABEL: cir.func dso_local @_Z23caller_inner_break_readii
// CALLEE: cir.call exception @_ZL21spec_inner_break_readRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEii.spec.
// CALLEE: cir.return
size_t caller_inner_break_read(int n, int m) {
  std::string s("hi");
  return spec_inner_break_read(s, n, m);
}

static size_t spec_switch_break(std::string &s, int n, int x) {
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    switch (x) {
    case 0:
      if (ask(i))
        break;
      sum += s.size();
      break;
    }
    s += "0123456789012345678901234567890";
  }
  return sum;
}
// The switch's break leaves only the switch; the append after it runs
// before the next iteration's size(): no clone.
// CALLEE-LABEL: cir.func dso_local @_Z19caller_switch_breakii
// CALLEE: cir.call exception @_ZL17spec_switch_breakRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEii(
// CALLEE: cir.return
size_t caller_switch_break(int n, int x) {
  std::string s("hi");
  return spec_switch_break(s, n, x);
}

static size_t spec_harmless_break(const std::string &s, const int *p, int n) {
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    if (p[i] == 0)
      break;
    sum += s.size();
  }
  return sum;
}
// CALLEE-LABEL: cir.func internal private dso_local @_ZL19spec_harmless_breakRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEPKii.spec.
// CALLEE: cir.const #cir.int<2> : !u64i
// CALLEE-NOT: 4sizeEv
// CALLEE: cir.return
// CALLEE-LABEL: cir.func dso_local @_Z21caller_harmless_breakPKii
// CALLEE: cir.call exception @_ZL19spec_harmless_breakRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEPKii.spec.
// CALLEE: cir.return
size_t caller_harmless_break(const int *p, int n) {
  std::string s("hi");
  return spec_harmless_break(s, p, n);
}

// The break leaves the body of the cleanup scope that guards `t`: modeled
// (std-containers-cleanup-jumps.cpp), both size() calls fold to 3.
// FACTS-LABEL: cir.func dso_local @_Z21break_through_cleanupi
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [3, 3], capacity >= 22, short, contents 'abc', local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [3, 3], capacity >= 22, short, contents 'abc', local"
// CHECK-LABEL: cir.func dso_local @_Z21break_through_cleanupi
// CHECK: cir.const #cir.int<3> : !u64i
// CHECK: cir.const #cir.int<3> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
size_t break_through_cleanup(int n) {
  std::string s("abc");
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    if (ask(i))
      break;
    sum += s.size();
  }
  return sum + s.size();
}

//===--- Still refused: no facts, no rewrite ----------------------------===//

// A continue in a switch.
// FACTS-LABEL: cir.func dso_local @_Z18continue_in_switchii
// FACTS-NOT: container_facts
// FACTS: cir.return
// CHECK-LABEL: cir.func dso_local @_Z18continue_in_switchii
// CHECK-NOT: cir.const #cir.int<3> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t continue_in_switch(int n, int x) {
  std::string s("abc");
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    switch (x) {
    case 0:
      continue;
    }
    sum += s.size();
  }
  return sum + s.size();
}

// A break out of a try.
// FACTS-LABEL: cir.func dso_local @_Z16break_out_of_tryi
// FACTS-NOT: container_facts
// FACTS: cir.return
// CHECK-LABEL: cir.func dso_local @_Z16break_out_of_tryi
// CHECK-NOT: cir.const #cir.int<3> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t break_out_of_try(int n) {
  std::string s("abc");
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    try {
      if (ask(i))
        break;
    } catch (...) {
    }
    sum += s.size();
  }
  return sum + s.size();
}

// A goto.
// FACTS-LABEL: cir.func dso_local @_Z9with_gotoi
// FACTS-NOT: container_facts
// FACTS: cir.return
// CHECK-LABEL: cir.func dso_local @_Z9with_gotoi
// CHECK-NOT: cir.const #cir.int<3> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t with_goto(int n) {
  std::string s("abc");
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    if (ask(i))
      goto out;
    sum += s.size();
  }
out:
  return sum + s.size();
}

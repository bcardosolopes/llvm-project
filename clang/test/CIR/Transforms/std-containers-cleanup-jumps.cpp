// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -I %S/Inputs %s -o - | FileCheck %s --check-prefix=SHAPE
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-raise -mllvm -cir-test-container-state \
// RUN:   -I %S/Inputs %s -o - | FileCheck %s --check-prefix=FACTS
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-raise -mllvm -cir-test-container-state \
// RUN:   -I %S/Inputs %s -o - | FileCheck %s --check-prefix=NOEXC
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

// Break and continue that leave the body of a cir.cleanup.scope. With
// exceptions on, a loop body that holds an object with a destructor puts its
// jumps in such a body. CIRGen runs the normal-path destructors inline
// before the jump (SHAPE); the cleanup region runs only on unwinding. The
// container analyses route the jump straight to its target. Each consumer
// is checked: the state analysis (FACTS, and NOEXC with exceptions off,
// where no cleanup scope is made), the loop room proof (LOOP) and
// caller-driven clones (CALLEE). Jumps out of a try, a continue in a switch
// and goto stay unmodeled.

#include "std-containers-audit.h"

void sink(std::vector<int> &);
void use(std::string &);
bool ask(int);

// The break skips the clear(): after the loop the string holds 0 or 1
// characters. The destructor of `t` runs inline before the break, and the
// break sits in the body of the cleanup scope that guards `t`.
// SHAPE-LABEL: cir.func dso_local @_Z25cleanup_break_skips_cleari
// SHAPE: cir.cleanup.scope {
// SHAPE: cir.if
// SHAPE-NEXT: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// SHAPE: cir.break
// SHAPE: } cleanup {
// SHAPE: cir.return
// FACTS-LABEL: cir.func dso_local @_Z25cleanup_break_skips_cleari
// FACTS: 5clearEv({{.*}}container_facts = "clear: size [1, 1], capacity >= 22, short, contents 'a', local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, 1], capacity >= 22, short, local"
// NOEXC-LABEL: cir.func dso_local @_Z25cleanup_break_skips_cleari
// NOEXC: 4sizeEv({{.*}}container_facts = "size: size [0, 1], capacity >= 22, short, local"
// CHECK-LABEL: cir.func dso_local @_Z25cleanup_break_skips_cleari
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t cleanup_break_skips_clear(int n) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    s.push_back('a');
    if (ask(i))
      break;
    use(t);
    s.clear();
  }
  return s.size();
}

// A break that touches no tracked container: both size() calls fold.
// FACTS-LABEL: cir.func dso_local @_Z22cleanup_break_harmlessi
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [3, 3], capacity >= 22, short, contents 'abc', local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [3, 3], capacity >= 22, short, contents 'abc', local"
// CHECK-LABEL: cir.func dso_local @_Z22cleanup_break_harmlessi
// CHECK: cir.const #cir.int<3> : !u64i
// CHECK: cir.const #cir.int<3> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
size_t cleanup_break_harmless(int n) {
  std::string s("abc");
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    if (ask(i))
      break;
    use(t);
    sum += s.size();
  }
  return sum + s.size();
}

// The continue skips the clear(): the string grows from one iteration to
// the next, and size() stays a call.
// FACTS-LABEL: cir.func dso_local @_Z28cleanup_continue_skips_cleari
// FACTS: 9push_backEc({{.*}}container_facts = "push_back: size [0, inf], capacity >= 22, local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, inf], capacity >= 22, local"
// CHECK-LABEL: cir.func dso_local @_Z28cleanup_continue_skips_cleari
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t cleanup_continue_skips_clear(int n) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    s.push_back('a');
    if (ask(i))
      continue;
    use(t);
    s.clear();
  }
  return s.size();
}

// The continue leaves three cleanup scopes, a scope and an if; the
// destructors of `w`, `u` and `t` run inline before it.
// SHAPE-LABEL: cir.func dso_local @_Z23cleanup_nested_continuei
// SHAPE: cir.cleanup.scope {
// SHAPE: cir.cleanup.scope {
// SHAPE: cir.cleanup.scope {
// SHAPE: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// SHAPE-NEXT: cir.lifetime.end
// SHAPE-NEXT: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// SHAPE-NEXT: cir.lifetime.end
// SHAPE-NEXT: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// SHAPE-NEXT: cir.lifetime.end
// SHAPE-NEXT: cir.continue
// SHAPE: cir.return
// FACTS-LABEL: cir.func dso_local @_Z23cleanup_nested_continuei
// FACTS: 5clearEv({{.*}}container_facts = "clear: size [1, inf], capacity >= 22, local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, inf], capacity >= 22, local"
// CHECK-LABEL: cir.func dso_local @_Z23cleanup_nested_continuei
// CHECK-NOT: cir.const #cir.int<{{[0-9]+}}> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t cleanup_nested_continue(int n) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    s.push_back('a');
    {
      std::string u("y");
      if (ask(i)) {
        std::string w("z");
        if (ask(i + 1))
          continue;
        use(w);
      }
      use(u);
    }
    s.clear();
  }
  return s.size();
}

// The break leaves only the inner loop and its cleanup scope: the outer
// clear() runs after it, and size() folds to 0.
// FACTS-LABEL: cir.func dso_local @_Z19cleanup_inner_breakii
// FACTS: 5clearEv({{.*}}container_facts = "clear: size [0, 1], capacity >= 22, short, local"
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, 0], capacity >= 22, short, contents '', local"
// CHECK-LABEL: cir.func dso_local @_Z19cleanup_inner_breakii
// CHECK: cir.const #cir.int<0> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
size_t cleanup_inner_break(int n, int m) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    for (int j = 0; j < m; ++j) {
      std::string u("y");
      s.push_back('a');
      if (ask(j))
        break;
      use(u);
      s.clear();
    }
    use(t);
    s.clear();
  }
  return s.size();
}

// The break leaves only the switch; the clear() after it runs.
// FACTS-LABEL: cir.func dso_local @_Z20cleanup_switch_breakii
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [0, 0], local"
// CHECK-LABEL: cir.func dso_local @_Z20cleanup_switch_breakii
// CHECK: cir.const #cir.int<0> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
size_t cleanup_switch_break(int n, int x) {
  std::string s;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    switch (x) {
    case 0: {
      std::string u("y");
      if (ask(i))
        break;
      use(u);
      s.push_back('a');
      break;
    }
    }
    use(t);
    s.clear();
  }
  return s.size();
}

// The first loop's break skips the clear(): the second loop may start with
// one element, and 4 more do not fit.
// LOOP-LABEL: cir.func dso_local @_Z30room_cleanup_break_skips_cleari
// LOOP-NOT: .spec.
// LOOP: cir.return
void room_cleanup_break_skips_clear(int m) {
  std::vector<int> v;
  v.reserve(4);
  for (int k = 0; k < m; ++k) {
    std::string t("x");
    v.push_back(k);
    if (ask(k))
      break;
    use(t);
    v.clear();
  }
  for (int i = 0; i < 4; ++i)
    v.push_back(i);
  sink(v);
}

// LOOP-LABEL: cir.func dso_local @_Z33room_cleanup_continue_skips_cleari
// LOOP-NOT: .spec.
// LOOP: cir.return
void room_cleanup_continue_skips_clear(int m) {
  std::vector<int> v;
  v.reserve(4);
  for (int k = 0; k < m; ++k) {
    std::string t("x");
    v.push_back(k);
    if (ask(k))
      continue;
    use(t);
    v.clear();
  }
  for (int i = 0; i < 4; ++i)
    v.push_back(i);
  sink(v);
}

// The inner loop's break leaves only the inner loop: the append runs once
// per iteration of the outer loop.
// LOOP-LABEL: cir.func dso_local @_Z24room_cleanup_inner_breakii
// LOOP: 9push_backERKi.spec.
// LOOP: cir.return
void room_cleanup_inner_break(int n, int m) {
  std::vector<int> v;
  v.reserve(n);
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    for (int j = 0; j < m; ++j) {
      std::string u("y");
      if (ask(j))
        break;
      use(u);
    }
    use(t);
    v.push_back(i);
  }
  sink(v);
}

// LOOP-LABEL: cir.func dso_local @_Z22room_cleanup_own_breaki
// LOOP-NOT: .spec.
// LOOP: cir.return
void room_cleanup_own_break(int n) {
  std::vector<int> v;
  v.reserve(n);
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    if (ask(i))
      break;
    use(t);
    v.push_back(i);
  }
  sink(v);
}

// LOOP-LABEL: cir.func dso_local @_Z23room_cleanup_other_loopPKii
// LOOP: 9push_backERKi.spec.
// LOOP: cir.return
void room_cleanup_other_loop(const int *p, int n) {
  int first = 0;
  for (; first < n; ++first) {
    std::string t("x");
    if (p[first] == 0)
      break;
    use(t);
  }
  std::vector<int> v;
  v.reserve(n);
  for (int i = 0; i < n; ++i)
    v.push_back(i + first);
  sink(v);
}

static size_t spec_cleanup_break_skips_append(std::string &s, int n) {
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    if (ask(i))
      break;
    use(t);
    s += "0123456789012345678901234567890";
  }
  return s.size();
}
// CALLEE-LABEL: cir.func dso_local @_Z33caller_cleanup_break_skips_appendi
// CALLEE: cir.call exception @_ZL31spec_cleanup_break_skips_appendRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEi(
// CALLEE: cir.return
size_t caller_cleanup_break_skips_append(int n) {
  std::string s("hi");
  return spec_cleanup_break_skips_append(s, n);
}

static size_t spec_cleanup_continue(std::string &s, int n) {
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    sum += s.size();
    if (ask(i))
      continue;
    use(t);
    s += "0123456789012345678901234567890";
  }
  return sum;
}
// CALLEE-LABEL: cir.func dso_local @_Z23caller_cleanup_continuei
// CALLEE: cir.call exception @_ZL21spec_cleanup_continueRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEi(
// CALLEE: cir.return
size_t caller_cleanup_continue(int n) {
  std::string s("hi");
  return spec_cleanup_continue(s, n);
}

static size_t spec_cleanup_harmless(const std::string &s, int n) {
  size_t sum = s.size();
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    {
      std::string u("y");
      if (ask(i))
        break;
      use(u);
    }
    use(t);
    sum += i;
  }
  return sum;
}
// CALLEE-LABEL: cir.func internal private dso_local @_ZL21spec_cleanup_harmlessRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEi.spec.
// CALLEE: cir.const #cir.int<2> : !u64i
// CALLEE-NOT: 4sizeEv
// CALLEE: cir.return
// CALLEE-LABEL: cir.func dso_local @_Z23caller_cleanup_harmlessi
// CALLEE: cir.call exception @_ZL21spec_cleanup_harmlessRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEEi.spec.
// CALLEE: cir.return
size_t caller_cleanup_harmless(int n) {
  std::string s("hi");
  return spec_cleanup_harmless(s, n);
}

// A break out of a try.
// FACTS-LABEL: cir.func dso_local @_Z24cleanup_break_out_of_tryi
// FACTS-NOT: container_facts
// FACTS: cir.return
// CHECK-LABEL: cir.func dso_local @_Z24cleanup_break_out_of_tryi
// CHECK-NOT: cir.const #cir.int<3> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
#ifdef __EXCEPTIONS
size_t cleanup_break_out_of_try(int n) {
  std::string s("abc");
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    try {
      if (ask(i))
        break;
      use(t);
    } catch (...) {
    }
    sum += s.size();
  }
  return sum + s.size();
}
#endif

// A continue in a switch.
// FACTS-LABEL: cir.func dso_local @_Z26cleanup_continue_in_switchii
// FACTS-NOT: container_facts
// FACTS: cir.return
// CHECK-LABEL: cir.func dso_local @_Z26cleanup_continue_in_switchii
// CHECK-NOT: cir.const #cir.int<3> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t cleanup_continue_in_switch(int n, int x) {
  std::string s("abc");
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    switch (x) {
    case 0:
      continue;
    }
    use(t);
    sum += s.size();
  }
  return sum + s.size();
}

// A goto.
// FACTS-LABEL: cir.func dso_local @_Z12cleanup_gotoi
// FACTS-NOT: container_facts
// FACTS: cir.return
// CHECK-LABEL: cir.func dso_local @_Z12cleanup_gotoi
// CHECK-NOT: cir.const #cir.int<3> : !u64i
// CHECK: cir.call {{.*}}4sizeEv
// CHECK: cir.return
size_t cleanup_goto(int n) {
  std::string s("abc");
  size_t sum = 0;
  for (int i = 0; i < n; ++i) {
    std::string t("x");
    if (ask(i))
      goto out;
    use(t);
    sum += s.size();
  }
out:
  return sum + s.size();
}

// The audit's round 4 shape: a break out of two nested cleanup scopes, each
// guarding an object whose destructor writes another string. The break goes
// to the loop's exit, past both `s = ...` assignments after the scopes, so
// size() is 31 on every path and folds. An edge that stopped after a cleanup
// scope would also see `s` assigned "inner" or "outer" and fold nothing.
struct Guard {
  std::string &s;
  ~Guard() { s.push_back('g'); }
};
// FACTS-LABEL: cir.func dso_local @_Z19nested_guards_breaki
// FACTS: 4sizeEv({{.*}}container_facts = "size: size [31, 31], capacity >= 31, long,
// CHECK-LABEL: cir.func dso_local @_Z19nested_guards_breaki
// CHECK: cir.const #cir.int<31> : !u64i
// CHECK: cir.return
size_t nested_guards_break(int x) {
  std::string s;
  std::string other;
  do {
    {
      Guard g{other};
      other.push_back('a');
      {
        Guard h{other};
        other.push_back('b');
        if (x) {
          s.append("0123456789012345678901234567890");
          break;
        } else {
          s.append("0123456789012345678901234567890");
          break;
        }
      }
      s = "inner";
    }
    s = "outer";
  } while (false);
  return s.size();
}

// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=CLONE --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -ftrivial-auto-var-init=zero -I %S/Inputs %s -o - | FileCheck %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-trust-const-ref -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=TRUST

// std::string facts and transforms of the raised std-library layer: sizes
// and comparisons fold, and copies and const members of short strings call
// clones in which libc++'s __is_long() is false.
// Short strings lose their destructor call.
// Calls to verified observers are marked pure.

#include "std-containers.h"

void use(const std::string &);
void useMut(std::string &);

// CHECK-LABEL: cir.func dso_local @_Z15size_of_literalv
// CHECK: cir.const #cir.int<5> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK-NOT: D1Ev
// CHECK: cir.return
size_t size_of_literal() {
  std::string s("hello");
  return s.size();
}

// CHECK-LABEL: cir.func dso_local @_Z16empty_of_defaultv
// CHECK: cir.const #true
// CHECK-NOT: 5emptyEv
// CHECK-NOT: D1Ev
// CHECK: cir.return
bool empty_of_default() {
  std::string s;
  return s.empty();
}

// CHECK-LABEL: cir.func dso_local @_Z15compare_literalv
// CHECK: cir.const #true
// CHECK-NOT: @_ZNSt3__1eq
// CHECK-NOT: D1Ev
// CHECK: cir.return
bool compare_literal() {
  std::string s("abc");
  return s == "abc";
}

// CHECK-LABEL: cir.func dso_local @_Z11compare_twov
// CHECK: cir.const #false
// CHECK-NOT: @_ZNSt3__1eq
// CHECK-NOT: D1Ev
// CHECK: cir.return
bool compare_two() {
  std::string a("abc");
  std::string b("abd");
  return a == b;
}

// CHECK-LABEL: cir.func dso_local @_Z10dtor_shortv
// CHECK-NOT: D1Ev
// CHECK: cir.return
void dtor_short() {
  std::string s("short");
  (void)s.size();
}

// A literal longer than the inline buffer makes a long string.
// CHECK-LABEL: cir.func dso_local @_Z9dtor_longv
// CHECK: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
void dtor_long() {
  std::string s("this literal is longer than twenty-two characters");
  (void)s.size();
}

// A const reference may be const_cast: the destructor stays unless the
// callee is trusted.
// CHECK-LABEL: cir.func dso_local @_Z12dtor_escapedv
// CHECK: cir.call exception @_Z3useRKNSt3__112basic_string
// CHECK: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// TRUST-LABEL: cir.func dso_local @_Z12dtor_escapedv
// TRUST: cir.call exception @_Z3useRKNSt3__112basic_string
// TRUST: } cleanup {
// TRUST-NEXT: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// TRUST: } loc(
// TRUST-NOT: D1Ev
// TRUST: cir.return
void dtor_escaped() {
  std::string s("short");
  use(s);
}

// cir.if without an else region: the path that skips the append joins.
// CHECK-LABEL: cir.func dso_local @_Z24dtor_after_branch_appendb
// CHECK: 6appendEPKc
// CHECK: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
void dtor_after_branch_append(bool c) {
  std::string s("short");
  if (c)
    s.append("and now longer than the inline buffer holds");
  (void)s.size();
}

// CHECK-LABEL: cir.func dso_local @_Z10copy_shortv
// CHECK: cir.call {{.*}}@_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC1ERKS5_.spec.{{[0-9A-F]+}}(
// CLONE: cir.func internal private @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC2ERKS5_.spec.
// CLONE-NOT: __is_long
// CLONE-NOT: __init_external
// CLONE: cir.copy
// CLONE: cir.return
void copy_short() {
  std::string s("abc");
  std::string t(s);
  use(t);
}

// CHECK-LABEL: cir.func dso_local @_Z10data_shortv
// CHECK: cir.call {{.*}}@_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4dataEv.spec.
// CLONE: cir.func internal private @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4dataEv.spec.
// CLONE-NOT: __is_long
// CLONE: get_member {{.*}}{name = "__s"}
// CLONE: cir.return
const char *data_short() {
  std::string s("abc");
  use(s);
  std::string t("xyz");
  const char *p = t.data();
  useMut(t);
  return p;
}

// A callee defined in the module is summarized from its body: one that only
// reads keeps the facts, one that writes through a const_cast does not.
static size_t readOnly(const std::string &s) { return s.size(); }
static void writes(const std::string &s) {
  const_cast<std::string &>(s).append("now far too long for the inline buffer");
}

// CHECK-LABEL: cir.func dso_local @_Z26dtor_after_readonly_calleev
// CHECK: @_ZL8readOnlyRKNSt3__112basic_string
// CHECK: } cleanup {
// CHECK-NEXT: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// CHECK: } loc(
// CHECK-NOT: D1Ev
// CHECK: cir.return
void dtor_after_readonly_callee() {
  std::string s("short");
  (void)readOnly(s);
}

// CHECK-LABEL: cir.func dso_local @_Z25dtor_after_writing_calleev
// CHECK: @_ZL6writesRKNSt3__112basic_string
// CHECK: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
void dtor_after_writing_callee() {
  std::string s("short");
  writes(s);
}

// A reference is the object: the size through it folds.
// CHECK-LABEL: cir.func dso_local @_Z22size_through_referencev
// CHECK: cir.const #cir.int<4> : !u64i
// CHECK-NOT: 4sizeEv
// CHECK: cir.return
size_t size_through_reference() {
  std::string s("abcd");
  const std::string &r = s;
  return r.size();
}

// An alias is a definition without a body: queries that read callee bodies
// look through it to the function it stands for, but only when a call to
// the alias runs it. This default-visibility alias is not dso_local (the
// code is position independent), so another module may preempt it: the
// string escapes at the call and its destructor stays.
extern "C" size_t realLength(const std::string *s) { return s->size(); }
extern "C" size_t aliasLength(const std::string *s)
    __attribute__((alias("realLength")));

// CHECK-LABEL: cir.func dso_local @_Z16dtor_after_aliasv
// CHECK: cir.call {{.*}}@aliasLength(
// CHECK: } cleanup {
// CHECK-NEXT: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// CHECK: } loc(
// CHECK: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// CHECK: cir.return
void dtor_after_alias() {
  std::string s("ab");
  (void)aliasLength(&s);
}

// The continue edge is not modeled, and it carries the escape from the first
// iteration: storage reused by the next iteration's string may be reached
// through the captured pointer, so the unknown call may make it long.
void capture(std::string *);
void unknownWrite();

// CHECK-LABEL: cir.func dso_local @_Z23escape_through_continuei
// CHECK: cir.call {{.*}}@_Z12unknownWritev()
// CHECK: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
void escape_through_continue(int n) {
  for (int i = 0; i < n; ++i) {
    std::string s("ab");
    if (i == 0) {
      capture(&s);
      continue;
    }
    unknownWrite();
  }
}

// A mutable accessor hands out a pointer into the buffer: the contents may
// change through it from then on, so the comparison is not folded.
// CHECK-LABEL: cir.func dso_local @_Z22compare_after_writablev
// CHECK: cir.call @_ZNSt3__1eqIcNS_11char_traitsIcEENS_9allocatorIcEEEEbRKNS_12basic_stringIT_T0_T1_EEPKS6_
bool compare_after_writable() {
  std::string s("abc");
  s[0] = 'x';
  return s == "abc";
}

// A callee that writes through an iterator it took from the string is not
// read-only: the iterator record carries the pointer into the buffer.
static void upcase(std::string &s) {
  for (auto it = s.begin(); it != s.end(); ++it)
    *it = 'X';
}

// CHECK-LABEL: cir.func dso_local @_Z28compare_after_iterator_writev
// CHECK: @_ZL6upcaseRNSt3__112basic_string
// CHECK: cir.call @_ZNSt3__1eqIcNS_11char_traitsIcEENS_9allocatorIcEEEEbRKNS_12basic_stringIT_T0_T1_EEPKS6_
bool compare_after_iterator_write() {
  std::string s("abc");
  upcase(s);
  return s == "abc";
}

// Caller-driven specialization: a private function whose only use is a
// call with a string known to hold "hi" is replaced by a clone where its
// size is 2 and the comparison is true; a callee that writes the string
// first gets none.
static size_t helper(const std::string &s) { return s.size() + (s == "hi"); }
static size_t grow(std::string &s) {
  s += "more";
  return s.size();
}

// CHECK-LABEL: cir.func dso_local @_Z13caller_helperv
// CHECK: cir.call exception @_ZL6helperRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.[[H:[0-9A-F]+]](
size_t caller_helper() {
  std::string s("hi");
  return helper(s);
}

// CHECK-LABEL: cir.func dso_local @_Z11caller_growv
// CHECK: cir.call exception @_ZL4growRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
size_t caller_grow() {
  std::string s("hi");
  return grow(s);
}

// CLONE-NOT: cir.func internal private dso_local @_ZL6helperRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
// CLONE-LABEL: cir.func internal private dso_local @_ZL6helperRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// The sum folds to 3 (2 + true) where the pipeline folds arithmetic after
// this pass, and stays 2 + true where it does not.
// CLONE: cir.const #cir.int<{{2|3}}> : !u64i
// CLONE-NOT: cir.call
// CLONE: cir.return

// One string passed to two parameters: the callee writes it through the
// second, so no fact about the first holds past that write and no clone is
// made. When it only reads both, both fold.
static size_t writeOther(std::string &a, std::string &b) {
  b += "more";
  return a.size() + (a == "hi");
}
static size_t readBoth(const std::string &a, const std::string &b) {
  return a.size() + b.size();
}

// CHECK-LABEL: cir.func dso_local @_Z18caller_write_otherv
// CHECK: cir.call exception @_ZL10writeOtherRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES6_(
size_t caller_write_other() {
  std::string s("hi");
  return writeOther(s, s);
}

// CHECK-LABEL: cir.func dso_local @_Z16caller_read_bothv
// CHECK: cir.call exception @_ZL8readBothRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEES7_.spec.
size_t caller_read_both() {
  std::string s("hi");
  return readBoth(s, s);
}

// A helper with another caller stays, so a clone of it is extra code: no
// such clone is made, small or large.
static size_t smallHelper(const std::string &s) { return s.size(); }
void sink(size_t);
static size_t bigHelper(const std::string &s) {
  size_t n = s.size();
  for (size_t i = 0; i < n; ++i) {
    sink(i);
    sink(i + 1);
    sink(i * 2);
    sink(i * 3);
    sink(i ^ 5);
    sink(i | 9);
  }
  return n;
}

// CHECK-LABEL: cir.func dso_local @_Z12spec_small_av
// CHECK: @_ZL11smallHelperRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
size_t spec_small_a() {
  std::string s("ab");
  return smallHelper(s);
}
size_t spec_small_b(const std::string &t) { return smallHelper(t); }

// CHECK-LABEL: cir.func dso_local @_Z10spec_big_av
// CHECK: @_ZL9bigHelperRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
size_t spec_big_a() {
  std::string s("ab");
  return bigHelper(s);
}
size_t spec_big_b(const std::string &t) { return bigHelper(t); }

// A move hands the source's heap buffer to the destination, together with
// the pointer the mutable accessor handed out into it: after the move, the
// destination's contents are never known again.
// CHECK-LABEL: cir.func dso_local @_Z28compare_after_move_exposed_pv
// CHECK: cir.call @_ZNSt3__1eqIcNS_11char_traitsIcEENS_9allocatorIcEEEEbRKNS_12basic_stringIT_T0_T1_EEPKS6_
bool compare_after_move_exposed_p() {
  std::string a("a string longer than the inline buffer");
  char *p = &a[0];
  std::string b(std::move(a));
  b.clear();
  b.push_back('a');
  *p = 'X';
  return b == "a";
}

// CHECK-LABEL: cir.func dso_local @_Z29compare_after_move_assign_ptrv
// CHECK: cir.call @_ZNSt3__1eqIcNS_11char_traitsIcEENS_9allocatorIcEEEEbRKNS_12basic_stringIT_T0_T1_EEPKS6_
bool compare_after_move_assign_ptr() {
  std::string a("a string longer than the inline buffer");
  char *p = &a[0];
  std::string b;
  b = std::move(a);
  b.clear();
  b.push_back('a');
  *p = 'X';
  return b == "a";
}

// A source the analysis does not track may have handed out pointers into
// its buffer anywhere: after the move, the callee can write through them.
void touch();
// CHECK-LABEL: cir.func dso_local @_Z27compare_after_move_from_refRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE
// CHECK: cir.call @_ZNSt3__1eqIcNS_11char_traitsIcEENS_9allocatorIcEEEEbRKNS_12basic_stringIT_T0_T1_EEPKS6_
bool compare_after_move_from_ref(std::string &other) {
  std::string b(std::move(other));
  b.clear();
  b.push_back('a');
  touch();
  return b == "a";
}

// Without a move the contents stay known after the same calls.
// CHECK-LABEL: cir.func dso_local @_Z22compare_after_push_newv
// CHECK: cir.const #true
// CHECK-NOT: @_ZNSt3__1eq
// CHECK: cir.return
bool compare_after_push_new() {
  std::string b;
  b.clear();
  b.push_back('a');
  touch();
  return b == "a";
}

// A loop that shrinks a vector of 10^12 elements reaches its fixpoint in
// about 64 steps: differing lower bounds above 64 drop to 64 at a join
// instead of falling by one per iteration of the solver.
// CHECK-LABEL: cir.func dso_local @_Z13drain_a_lot_vv
// CHECK: 4sizeEv
// CHECK: cir.return
size_t drain_a_lot_v() {
  std::vector<int> v(1000000000000ULL);
  while (v.size() != 0)
    v.pop_back();
  return v.size();
}

// A callee that turns a pointer to the string into an integer is not
// read-only: the string's size is not folded after the call.
void sneaky(std::string &s) {
  auto x = (unsigned long)&s;
  *(int *)x = 0;
}
// CHECK-LABEL: cir.func dso_local @_Z14ptr_int_callerv
// CHECK: 4sizeEv
// CHECK: cir.return
unsigned long ptr_int_caller() {
  std::string s("ab");
  sneaky(s);
  return s.size();
}

// A call to a verified observer, whose body writes nothing, is marked pure,
// whatever string it reads.
// CHECK-LABEL: cir.func dso_local @_Z13observe_afterPKc
// CHECK: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv({{.*}}) nothrow side_effect(pure)
size_t observe_after(const char *p) {
  std::string s(p);
  use(s);
  return s.size();
}

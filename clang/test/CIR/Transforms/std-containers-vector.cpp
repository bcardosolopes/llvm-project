// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=CLONE --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -ftrivial-auto-var-init=zero -I %S/Inputs %s -o - | FileCheck %s

// std::vector capacity facts: covered and dead reserve calls go, and
// push_back with proven room calls a clone without the growth path.

#include "std-containers.h"

void sink(std::vector<int> &);
std::vector<int> make();

// CHECK-LABEL: cir.func dso_local @_Z15reserve_coveredv
// CHECK: cir.call exception @_ZNSt3__16vectorIiNS_9allocatorIiEEE7reserveEm
// CHECK-NOT: 7reserveEm
// CHECK: @_Z4sink
void reserve_covered() {
  std::vector<int> v;
  v.reserve(8);
  v.reserve(4);
  sink(v);
}

// CHECK-LABEL: cir.func dso_local @_Z24reserve_then_move_assignv
// CHECK-NOT: 7reserveEm
// CHECK: aSEOS3_
void reserve_then_move_assign() {
  std::vector<int> v;
  v.reserve(16);
  v = make();
  sink(v);
}

// CHECK-LABEL: cir.func dso_local @_Z20reserve_then_destroyv
// CHECK-NOT: 7reserveEm
// CHECK: D1Ev
void reserve_then_destroy() {
  std::vector<int> v;
  v.reserve(16);
}

// The vector already holds an element whose type has its own move
// constructor and destructor: a reserve that reallocates runs them, so a
// dead reserve stays.
struct Loud {
  Loud();
  Loud(Loud &&);
  Loud &operator=(Loud &&);
  ~Loud();
};
// CHECK-LABEL: cir.func dso_local @_Z17reserve_relocatesv
// CHECK: 7reserveEm
// CHECK: cir.return
void reserve_relocates() {
  std::vector<Loud> v;
  v.emplace_back(Loud());
  v.reserve(16);
}

// Known empty, or elements that are copied as bytes: nothing moves, so the
// dead reserve goes.
// CHECK-LABEL: cir.func dso_local @_Z18reserve_loud_emptyv
// CHECK-NOT: 7reserveEm
// CHECK: cir.return
void reserve_loud_empty() {
  std::vector<Loud> v;
  v.reserve(16);
}

// CHECK-LABEL: cir.func dso_local @_Z24reserve_trivial_nonemptyv
// CHECK-NOT: 7reserveEm
// CHECK: cir.return
void reserve_trivial_nonempty() {
  std::vector<int> v;
  v.push_back(1);
  v.reserve(16);
}

// The smaller reserve is superseded; the larger one stays.
// CHECK-LABEL: cir.func dso_local @_Z19reserve_then_largerv
// CHECK: [[C32:%.*]] = cir.const #cir.int<32>
// CHECK-NOT: 7reserveEm
// CHECK: cir.call exception @_ZNSt3__16vectorIiNS_9allocatorIiEEE7reserveEm(%{{.*}}, [[C32]])
// CHECK-NOT: 7reserveEm
// CHECK: @_Z4sink
void reserve_then_larger() {
  std::vector<int> v;
  v.reserve(4);
  v.reserve(32);
  sink(v);
}

// CHECK-LABEL: cir.func dso_local @_Z12reserve_usedv
// CHECK: cir.call exception @_ZNSt3__16vectorIiNS_9allocatorIiEEE7reserveEm
// CHECK: 9push_backERKi.spec.
void reserve_used() {
  std::vector<int> v;
  v.reserve(4);
  v.push_back(1);
  sink(v);
}

// CHECK-LABEL: cir.func dso_local @_Z20push_within_capacityv
// CHECK: 9push_backERKi.spec.[[SPEC:[0-9A-F]+]](
// CHECK: 9push_backERKi.spec.[[SPEC]](
// CHECK: 9push_backERKi.spec.[[SPEC]](
// CLONE: cir.func internal private @_ZNSt3__16vectorIiNS_9allocatorIiEEE9push_backERKi.spec.
// CLONE-NOT: __push_back_slow_path
// CLONE: cir.return
void push_within_capacity() {
  std::vector<int> v;
  v.reserve(4);
  v.push_back(1);
  v.push_back(2);
  v.push_back(3);
  sink(v);
}

// CHECK-LABEL: cir.func dso_local @_Z20push_beyond_capacityv
// CHECK: 9push_backERKi.spec.
// CHECK: cir.call exception @_ZNSt3__16vectorIiNS_9allocatorIiEEE9push_backERKi(
void push_beyond_capacity() {
  std::vector<int> v;
  v.reserve(1);
  v.push_back(1);
  v.push_back(2);
  sink(v);
}

// A loop with a break: its edges are not modeled, so nothing inside or after
// it relies on the capacity.
// CHECK-LABEL: cir.func dso_local @_Z15push_loop_breaki
// CHECK: cir.call exception @_ZNSt3__16vectorIiNS_9allocatorIiEEE9push_backERKi(
// CHECK: cir.call exception @_ZNSt3__16vectorIiNS_9allocatorIiEEE9push_backERKi(
void push_loop_break(int n) {
  std::vector<int> v;
  v.reserve(2);
  for (int i = 0; i < n; ++i) {
    v.push_back(i);
    if (i == 7)
      break;
  }
  v.push_back(9);
  sink(v);
}

// The named return value is tracked: its slot is only loaded to be returned.
// CHECK-LABEL: cir.func dso_local @_Z12make_reservei
// CHECK: 9push_backERKi.spec.
// CHECK: 9push_backERKi.spec.
// CHECK: cir.return
std::vector<int> make_reserve(int n) {
  std::vector<int> r;
  r.reserve(4);
  r.push_back(n);
  r.push_back(n);
  return r;
}

// A loop that appends once per iteration, entered with the vector at a known
// size and room for one append per iteration, calls the push_back clone
// without the growth path. The trip count comes from the structured-loop
// analysis: a constant, the reserved count itself, or the size of the
// container a range-for walks.

// CHECK-LABEL: cir.func dso_local @_Z12loop_reservei
// CHECK: 9push_backERKi.spec.
// CHECK: cir.return
std::vector<int> loop_reserve(int n) {
  std::vector<int> v;
  v.reserve(n);
  for (int i = 0; i < n; ++i)
    v.push_back(i * 2);
  return v;
}

// CHECK-LABEL: cir.func dso_local @_Z13loop_constantv
// CHECK: 9push_backERKi(
// CHECK: 9push_backERKi.spec.
// CHECK: cir.return
std::vector<int> loop_constant() {
  std::vector<int> v;
  v.push_back(7);
  v.reserve(9);
  for (int i = 0; i < 8; ++i)
    v.push_back(i * 2);
  return v;
}

// The trip count is src.size() before reserve, and reserve calls
// ::operator new, which a program may replace with code that changes `src`:
// the push_back keeps its growth path.
// CHECK-LABEL: cir.func dso_local @_Z10loop_rangeRNSt3__16vectorIiNS_9allocatorIiEEEE
// CHECK-NOT: 9push_backERKi.spec.
// CHECK: cir.return
std::vector<int> loop_range(std::vector<int> &src) {
  std::vector<int> v;
  v.reserve(src.size());
  for (int x : src)
    v.push_back(x);
  return v;
}

// One iteration too many, the source growing between size() and the loop,
// and two appends per iteration keep the growth path.
// CHECK-LABEL: cir.func dso_local @_Z13loop_one_morei
// CHECK-NOT: .spec.
// CHECK: cir.return
std::vector<int> loop_one_more(int n) {
  std::vector<int> v;
  v.reserve(n);
  for (int i = 0; i < n + 1; ++i)
    v.push_back(i * 2);
  return v;
}

// CHECK-LABEL: cir.func dso_local @_Z17loop_source_growsRNSt3__16vectorIiNS_9allocatorIiEEEE
// CHECK-NOT: .spec.
// CHECK: cir.return
std::vector<int> loop_source_grows(std::vector<int> &src) {
  std::vector<int> v;
  v.reserve(src.size());
  src.push_back(1);
  for (int x : src)
    v.push_back(x);
  return v;
}

// The source of the trip count is swapped with another local between its
// size() and the loop: the push_back keeps its growth path.
// CHECK-LABEL: cir.func dso_local @_Z15loop_local_swapv
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
std::vector<int> loop_local_swap() {
  std::vector<int> src;
  src.push_back(1);
  std::vector<int> other;
  other.push_back(1);
  other.push_back(2);
  std::vector<int> v;
  v.reserve(src.size());
  src.swap(other);
  for (int x : src)
    v.push_back(x);
  return v;
}

// CHECK-LABEL: cir.func dso_local @_Z10loop_twicev
// CHECK-NOT: .spec.
// CHECK: cir.return
std::vector<int> loop_twice() {
  std::vector<int> v;
  v.reserve(8);
  for (int i = 0; i < 8; ++i) {
    v.push_back(i * 2);
    v.push_back(i * 2);
  }
  return v;
}

// A vector that is not a tracked local (a parameter, a member): from its
// reserve to the end of the loop nothing may write it but the one append,
// and its size at the reserve must be known.

// CHECK-LABEL: cir.func dso_local @_Z15out_after_clearRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK: 9push_backERKi.spec.
// CHECK: cir.return
void out_after_clear(std::vector<int> &out, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.push_back(i * 2);
}

// CHECK-LABEL: cir.func dso_local @_Z13out_appendingRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK: 9push_backERKi.spec.
// CHECK: cir.return
void out_appending(std::vector<int> &out, int n) {
  out.reserve(out.size() + n);
  for (int i = 0; i < n; ++i)
    out.push_back(i * 2);
}

struct Holder {
  std::vector<int> v;
  void fill(int n);
};

// CHECK-LABEL: cir.func dso_local @_ZN6Holder4fillEi
// CHECK: 9push_backERKi.spec.
// CHECK: cir.return
void Holder::fill(int n) {
  v.clear();
  v.reserve(n);
  for (int i = 0; i < n; ++i)
    v.push_back(i * 2);
}

// The reserve is outside a loop that runs the appending loop again: the
// second run has no room.
// CHECK-LABEL: cir.func dso_local @_Z14out_outer_loopRNSt3__16vectorIiNS_9allocatorIiEEEEii
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void out_outer_loop(std::vector<int> &out, int n, int m) {
  out.clear();
  out.reserve(n);
  for (int j = 0; j < m; ++j)
    for (int i = 0; i < n; ++i)
      out.push_back(i);
}

// A narrowing cast of the counted value in the reserve argument: the
// capacity may be smaller than the trip count.
// CHECK-LABEL: cir.func dso_local @_Z12out_narrow_nRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void out_narrow_n(std::vector<int> &out, int n) {
  out.clear();
  out.reserve((unsigned char)n);
  for (int i = 0; i < n; ++i)
    out.push_back(i);
}

// The same through a tracked local, and through reserve(size() + n).
// CHECK-LABEL: cir.func dso_local @_Z14narrow_runtimei
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
std::vector<int> narrow_runtime(int n) {
  std::vector<int> v;
  v.reserve((unsigned char)n);
  for (int i = 0; i < n; ++i)
    v.push_back(i);
  return v;
}

// CHECK-LABEL: cir.func dso_local @_Z13narrow_appendRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void narrow_append(std::vector<int> &out, int n) {
  out.reserve((unsigned char)(out.size() + n));
  for (int i = 0; i < n; ++i)
    out.push_back(i);
}

// A count narrowed once and stored covers a loop bounded by that same
// narrowed value.
// CHECK-LABEL: cir.func dso_local @_Z12narrow_matchi
// CHECK: 9push_backERKi.spec.
// CHECK: cir.return
std::vector<int> narrow_match(int n) {
  unsigned char count = n;
  std::vector<int> v;
  v.reserve(count);
  for (int i = 0; i < count; ++i)
    v.push_back(i);
  return v;
}

// The reserve argument and the counted value change the signedness of the
// same number in different ways: for n = -1 the capacity is 255 and the loop
// runs 2^32 - 1 times.
// CHECK-LABEL: cir.func dso_local @_Z15out_sign_changeRNSt3__16vectorIiNS_9allocatorIiEEEEa
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void out_sign_change(std::vector<int> &out, signed char n) {
  out.clear();
  out.reserve((unsigned char)n);
  for (unsigned i = 0; i < (unsigned)n; ++i)
    out.push_back(i);
}

// A loop in a catch handler runs after the try body, which may append to
// the vector before it throws.
// CHECK-LABEL: cir.func dso_local @_Z12out_in_catchRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void out_in_catch(std::vector<int> &out, int n) {
  out.clear();
  out.reserve(n);
  try {
    out.push_back(1);
    sink(out);
  } catch (...) {
    for (int i = 0; i < n; ++i)
      out.push_back(i);
  }
}

// reserve(size() + n) with a 64-bit n may wrap to a small request. With a
// 32-bit unsigned n the add cannot wrap.
// CHECK-LABEL: cir.func dso_local @_Z16out_append_wrapsRNSt3__16vectorIiNS_9allocatorIiEEEEm
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void out_append_wraps(std::vector<int> &out, unsigned long n) {
  out.reserve(out.size() + n);
  for (unsigned long i = 0; i < n; ++i)
    out.push_back(i);
}

// CHECK-LABEL: cir.func dso_local @_Z19out_append_unsignedRNSt3__16vectorIiNS_9allocatorIiEEEEj
// CHECK: 9push_backERKi.spec.
// CHECK: cir.return
void out_append_unsigned(std::vector<int> &out, unsigned n) {
  out.reserve(out.size() + n);
  for (unsigned i = 0; i < n; ++i)
    out.push_back(i);
}

// A clear outside the outer loop does not make the vector empty at each
// reserve inside it; clearing and reserving on each outer iteration does.
// CHECK-LABEL: cir.func dso_local @_Z13clear_outsideRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void clear_outside(std::vector<int> &out, int n) {
  out.clear();
  for (int j = 0; j < 2; ++j) {
    out.reserve(n);
    for (int i = 0; i < n; ++i)
      out.push_back(i);
    out.push_back(0);
  }
}

// CHECK-LABEL: cir.func dso_local @_Z16clear_each_outerRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK: 9push_backERKi.spec.
// CHECK: cir.return
void clear_each_outer(std::vector<int> &out, int n) {
  for (int j = 0; j < 2; ++j) {
    out.clear();
    out.reserve(n);
    for (int i = 0; i < n; ++i)
      out.push_back(i);
    out.push_back(0);
  }
}

// Its size at the reserve is unknown, or a call in the loop may write it.
void opaque();

// CHECK-LABEL: cir.func dso_local @_Z16out_unknown_sizeRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: .spec.
// CHECK: cir.return
void out_unknown_size(std::vector<int> &out, int n) {
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.push_back(i * 2);
}

// CHECK-LABEL: cir.func dso_local @_Z16out_call_in_loopRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: .spec.
// CHECK: cir.return
void out_call_in_loop(std::vector<int> &out, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i) {
    opaque();
    out.push_back(i * 2);
  }
}

// The element is constructed as a plain copy of bytes: a trivially copyable
// element type, through push_back or a one-argument emplace_back. An element
// with a user-provided copy constructor keeps the growth path, because the
// constructor could reach the vector.
struct Point {
  int x, y;
};
struct Tracked {
  Tracked(const Tracked &);
  int v;
};

// CHECK-LABEL: cir.func dso_local @_Z10out_pointsRNSt3__16vectorI5PointNS_9allocatorIS1_EEEEi
// CHECK: 9push_backERKS1_.spec.
// CHECK: cir.return
void out_points(std::vector<Point> &out, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.push_back(Point{i, -i});
}

// CHECK-LABEL: cir.func dso_local @_Z11out_emplaceRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK: 12emplace_backEOi.spec.
// CHECK: cir.return
void out_emplace(std::vector<int> &out, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.emplace_back(i * 2);
}

// A trivially copyable element whose constructor template beats the copy
// constructor for a non-const lvalue: emplace_back of one runs program code,
// which may reach the vector. Any constructor template blocks the rule, so a
// const lvalue, which would get the trivial copy, keeps the growth path too.
int observeAndShrink();
struct Fwd {
  int x;
  Fwd() = default;
  template <class U> Fwd(U &) : x(observeAndShrink()) {}
};

// CHECK-LABEL: cir.func dso_local @_Z14out_fwd_lvalue
// CHECK-NOT: .spec.
// CHECK: cir.return
void out_fwd_lvalue(std::vector<Fwd> &out, Fwd &f, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.emplace_back(f);
}

// CHECK-LABEL: cir.func dso_local @_Z13out_fwd_const
// CHECK-NOT: .spec.
// CHECK: cir.return
void out_fwd_const(std::vector<Fwd> &out, const Fwd &f, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.push_back(f);
}

// CHECK-LABEL: cir.func dso_local @_Z11out_trackedRNSt3__16vectorI7TrackedNS_9allocatorIS1_EEEERKS1_i
// CHECK-NOT: .spec.
// CHECK: cir.return
void out_tracked(std::vector<Tracked> &out, const Tracked &t, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.push_back(t);
}

// A trivially copyable element with a forwarding constructor template: for
// an rvalue it wins over the copy constructor, as the class has no move
// constructor, and runs code that could reach the vector. The append keeps
// its growth path.
struct Forwarding {
  Forwarding(const Forwarding &) = default;
  Forwarding &operator=(const Forwarding &) = default;
  template <class U> Forwarding(U &&);
  int v;
};

// CHECK-LABEL: cir.func dso_local @_Z14out_forwardingRNSt3__16vectorI10ForwardingNS_9allocatorIS1_EEEEPS1_i
// CHECK-NOT: .spec.
// CHECK: cir.return
void out_forwarding(std::vector<Forwarding> &out, Forwarding *src, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.emplace_back(std::move(src[i]));
}

// A converting constructor from another type is no candidate against the
// trivial copy constructor, so the append still has no growth path.
struct Celsius {
  Celsius(int d) : deg(d) {}
  int deg;
};

// CHECK-LABEL: cir.func dso_local @_Z14out_convertingRNSt3__16vectorI7CelsiusNS_9allocatorIS1_EEEERKS1_i
// CHECK: 9push_backERKS1_.spec.
// CHECK: cir.return
void out_converting(std::vector<Celsius> &out, const Celsius &c, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.push_back(c);
}

// Library elements. Moving a unique_ptr with the default deleter or a
// string runs no code that could reach the vector. Copying a string calls
// ::operator new, so it counts only under the labeled assumption that no
// replacement of it reaches a container; so do a loop-local temporary
// string.

// CHECK-LABEL: cir.func dso_local @_Z10out_uniqueRNSt3__16vectorINS_10unique_ptrIiNS_14default_deleteIiEEEENS_9allocatorIS4_EEEEPS4_i
// CHECK: 12emplace_backEOS4_.spec.
// CHECK: cir.return
void out_unique(std::vector<std::unique_ptr<int>> &out,
                std::unique_ptr<int> *src, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.emplace_back(std::move(src[i]));
}

// CHECK-LABEL: cir.func dso_local @_Z16out_string_movesRNSt3__16vectorINS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEENS4_IS6_EEEEPS6_i
// CHECK: 12emplace_backEOS6_.spec.
// CHECK: cir.return
void out_string_moves(std::vector<std::string> &out, std::string *src, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.emplace_back(std::move(src[i]));
}

// CHECK-LABEL: cir.func dso_local @_Z17out_string_copiesRNSt3__16vectorINS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEENS4_IS6_EEEEPS6_i
// CHECK-NOT: .spec.
// CHECK: cir.return
void out_string_copies(std::vector<std::string> &out, std::string *src, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.push_back(src[i]);
}

// CHECK-LABEL: cir.func dso_local @_Z16out_temp_stringsRNSt3__16vectorINS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEENS4_IS6_EEEEPPKci
// CHECK-NOT: .spec.
// CHECK: cir.return
void out_temp_strings(std::vector<std::string> &out, const char **src, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i)
    out.emplace_back(std::string(src[i]));
}

// A narrowing cast in the reserve argument: the capacity is 44, not 300, so
// the loop's push_back keeps its growth path.
// CHECK-LABEL: cir.func dso_local @_Z14narrow_reservev
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void narrow_reserve() {
  std::vector<int> v;
  v.reserve((unsigned char)300);
  for (int i = 0; i < 280; ++i)
    v.push_back(i);
  sink(v);
}

// Moving out of the parameter between the reserve and the push_back empties
// it: the push_back keeps its growth path.
// CHECK-LABEL: cir.func dso_local @_Z15move_from_paramRNSt3__16vectorIiNS_9allocatorIiEEEE
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void move_from_param(std::vector<int> &out) {
  out.reserve(8);
  std::vector<int> tmp;
  tmp = std::move(out);
  out.push_back(1);
  sink(tmp);
}

// The other append in the loop copies an element with a user copy
// constructor, which may reach `out`: no rewrite of `out`'s push_back.
struct Noisy {
  Noisy();
  Noisy(const Noisy &);
  ~Noisy();
};
// CHECK-LABEL: cir.func dso_local @_Z17loop_other_appendRNSt3__16vectorIiNS_9allocatorIiEEEERK5Noisyi
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void loop_other_append(std::vector<int> &out, const Noisy &n, int k) {
  out.clear();
  out.reserve(k);
  std::vector<Noisy> local;
  for (int i = 0; i < k; ++i) {
    local.push_back(n);
    out.push_back(i);
  }
}

// An escaped vector's reserve stays when a call that only reads may observe
// its capacity through a pointer it holds.
std::vector<int> *gHeld;
unsigned long peekCapacity();
void use(unsigned long);
// CHECK-LABEL: cir.func dso_local @_Z20escaped_reserve_readv
// CHECK: 7reserveEm
// CHECK: cir.return
void escaped_reserve_read() {
  std::vector<int> v;
  gHeld = &v;
  v.reserve(10);
  use(peekCapacity());
}

// A self move-assignment leaves the vector unspecified: its size is not
// folded.
// CHECK-LABEL: cir.func dso_local @_Z9self_movev
// CHECK: 4sizeEv
// CHECK: cir.return
unsigned long self_move() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  v = std::move(v);
  return v.size();
}

// A string built in the loop may call ::operator new, which a program may
// replace with code that reaches `out`: no rewrite of `out`'s push_back.
// CHECK-LABEL: cir.func dso_local @_Z16loop_string_tempRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: 9push_back{{.*}}.spec.
// CHECK: cir.return
void loop_string_temp(std::vector<int> &out, int k) {
  out.clear();
  out.reserve(k);
  for (int i = 0; i < k; ++i) {
    std::string s;
    s.push_back('a');
    out.push_back(i);
  }
}

// An acquire load in the loop, or in a callee, orders with another thread,
// which may then legally change the vector between iterations: no rewrite.
extern int ready;
// CHECK-LABEL: cir.func dso_local @_Z15out_atomic_waitRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: 9push_backERKi.spec.
// CHECK: cir.return
void out_atomic_wait(std::vector<int> &out, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i) {
    while (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) {
    }
    out.push_back(i);
  }
}

static int poll() { return __atomic_load_n(&ready, __ATOMIC_ACQUIRE); }

// CHECK-LABEL: cir.func dso_local @_Z15out_atomic_callRNSt3__16vectorIiNS_9allocatorIiEEEEi
// CHECK-NOT: 9push_backERKi.spec.
// CHECK: cir.return
void out_atomic_call(std::vector<int> &out, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i) {
    (void)poll();
    out.push_back(i);
  }
}

// Two equal reserves: the first is dead and the second covered by the
// capacity the first gives, but deleting both would leave no capacity for
// the push_back without its growth path. One stays.
// CHECK-LABEL: cir.func dso_local @_Z14double_reservev
// CHECK: 7reserveEm
// CHECK: cir.return
unsigned long double_reserve() {
  std::vector<int> v;
  v.reserve(10);
  v.reserve(10);
  v.push_back(1);
  return v.size();
}

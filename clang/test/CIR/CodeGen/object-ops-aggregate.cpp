// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -mllvm -cir-object-ops -mllvm -cir-object-lifetime-check=off -emit-cir -clangir-disable-passes %s -o - | FileCheck %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -mllvm -cir-object-ops -mllvm -cir-object-lifetime-check=off -emit-llvm %s -o %t.on.ll
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -emit-llvm %s -o %t.off.ll
// RUN: diff %t.on.ll %t.off.ll
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -mllvm -cir-object-ops -mllvm -cir-object-lifetime-check=error -mllvm -cir-object-lifetime-check-each -mllvm -cir-object-lifetime-check-debug -emit-llvm %s -o /dev/null 2>&1 | FileCheck --check-prefix=OPS %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android29 -fclangir -fcxx-exceptions -fexceptions -O2 -mllvm -cir-object-lifetime-check=report -mllvm -cir-object-lifetime-check-debug -emit-llvm %s -o /dev/null 2>&1 | FileCheck --check-prefix=CALLS %s

// An object that no constructor builds but that is built member by member,
// an aggregate initialization or the captures of a lambda, is a cir.obj.init
// of kind aggregate. Its body holds the member constructions, which are
// cir.obj.init operations of their own, and the cleanups that destroy the
// members already built when a later one throws. The verifier proves those
// objects where the operations are. With calls only, it gives up on them as
// member-wise initializations, and so it does after the operations are
// expanded; the violations are the same at both points.

struct Str {
  Str(const char *);
  Str(const Str &);
  ~Str();
  int size() const;
};
struct Pair {
  Str a;
  Str b;
  int n;
};
Str make();
void use(const Pair &);
int consume(Pair);

int aggregateLocal() {
  Pair p{Str("x"), make(), 3};
  use(p);
  return p.n;
}

// CHECK-LABEL: cir.func {{.*}} @_Z14aggregateLocalv()
// CHECK: %[[P:.*]] = cir.alloca !rec_Pair, !cir.ptr<!rec_Pair>, ["p", init]
// CHECK: cir.obj.init %[[P]] : !cir.ptr<!rec_Pair> class(custom) kind(aggregate) {
// CHECK:   cir.obj.init {{.*}} : !cir.ptr<!rec_Str> class(custom) kind(other) ctor(@_ZN3StrC1EPKc)
// CHECK:   cir.obj.destroy {{.*}} : !cir.ptr<!rec_Str> class(custom) dtor(@_ZN3StrD1Ev) eh
// CHECK:   cir.yield
// CHECK: }
// CHECK: cir.obj.destroy %[[P]] : !cir.ptr<!rec_Pair> class(custom) dtor(@_ZN4PairD1Ev)

Pair aggregateReturn(const Str &s) { return {s, Str("y"), 1}; }

// CHECK-LABEL: cir.func {{.*}} @_Z15aggregateReturnRK3Str(
// CHECK: %[[R:.*]] = cir.alloca !rec_Pair, !cir.ptr<!rec_Pair>, ["__retval"
// CHECK: cir.obj.init %[[R]] : !cir.ptr<!rec_Pair> class(custom) kind(aggregate) {
// CHECK:   cir.obj.init {{.*}} kind(copy)
// CHECK:   cir.obj.init {{.*}} kind(other)

int lambdaCapture(const Str &s) {
  auto f = [s, t = make()]() { return s.size() + t.size(); };
  return f();
}

// CHECK-LABEL: cir.func {{.*}} @_Z13lambdaCaptureRK3Str(
// CHECK: %[[F:.*]] = cir.alloca {{.*}} ["f", init]
// CHECK: cir.obj.init %[[F]] : {{.*}} class(custom) kind(aggregate) {
// CHECK:   cir.obj.init {{.*}} kind(copy)

int aggregateTemp(const Str &s) { return consume(Pair{s, s, 2}); }

// CHECK-LABEL: cir.func {{.*}} @_Z13aggregateTempRK3Str(
// CHECK: cir.obj.init {{.*}} : !cir.ptr<!rec_Pair> class(custom) kind(aggregate) {

// A temporary built member by member, whose first member is a trivially
// copyable record (a cir.copy into the member) and has no lifetime marker.
struct Id {
  long a, b;
};
struct Meta {
  Meta(Meta &&);
  ~Meta();
};
struct Event {
  Id id;
  Meta meta;
};
struct Var {
  Var(Event &&);
  ~Var();
};
void submit(Var);
void onPeer(Id id, Meta meta) { submit(Event{id, static_cast<Meta &&>(meta)}); }

// CHECK-LABEL: cir.func {{.*}} @_Z6onPeer2Id4Meta(
// CHECK: %[[T:.*]] = cir.alloca !rec_Event, !cir.ptr<!rec_Event>, ["ref.tmp0"]
// CHECK: cir.obj.init %[[T]] : !cir.ptr<!rec_Event> class(custom) kind(aggregate) {
// CHECK:   cir.copy
// CHECK:   cir.obj.init {{.*}} : !cir.ptr<!rec_Meta> class(custom) kind(move)

// OPS-DAG: object-lifetime[cirgen] _Z6onPeer2Id4Meta 'ref.tmp0': proved
// OPS-DAG: object-lifetime[cir-expand-object-ops] _Z6onPeer2Id4Meta 'ref.tmp0': unproved: member-wise initialization
// OPS-DAG: object-lifetime[cirgen] _Z14aggregateLocalv 'p': proved
// OPS-DAG: object-lifetime[cirgen] _Z13lambdaCaptureRK3Str 'f': proved

// CALLS: object-lifetime[cirgen] _Z6onPeer2Id4Meta 'ref.tmp0': unproved: member-wise initialization

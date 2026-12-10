// cir-refcount-opt reads what it knows about a callee from the
// `cir.refcounted_member` attribute CIRGen puts on each function, not from the
// clang AST, so it also runs where the AST is gone: on the module cir-link
// merges from fat objects. It eliminates the same pairs there as in a TU
// compile.
//
// shared_ptr sits in an inline namespace, as libc++'s does (std::__1), and one
// instantiation takes a type from an anonymous namespace, whose members'
// names end in .__uniq.<n> under -funique-internal-linkage-names.
//
// RUN: rm -rf %t && split-file %s %t
//
// A TU compile. Its remarks carry no location, so the count is read off the
// statistics:
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:   -fclangir-refcount-opt -funique-internal-linkage-names -O1 -S \
// RUN:   -emit-cir %t/a.cpp -o /dev/null -mllvm -stats 2>&1 \
// RUN:   | FileCheck %s --check-prefix=STATS
//
// At link time, on the fat object's CIR (no refcount-opt in its compile; the
// attribute is there because fat objects are on):
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -funique-internal-linkage-names -O1 \
// RUN:   -c %t/a.cpp -o %t/a.o
// RUN: cir-link %t/a.o -o %t/linked.cir --emit-bytecode=false \
// RUN:   --passes='builtin.module(cir-refcount-opt)' \
// RUN:   --pass-remarks-output=%t/linked.remarks -stats 2>&1 \
// RUN:   | FileCheck %s --check-prefix=STATS
// RUN: FileCheck %s --check-prefix=REMARKS --input-file=%t/linked.remarks
// RUN: FileCheck %s --check-prefix=IR --input-file=%t/linked.cir
//
// STATS: 2 cir-refcount-opt {{.*}}- Number of refcount pairs eliminated
//
// REMARKS-DAG: a.cpp:31:{{[0-9]+}}: remark: [CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair
// REMARKS-DAG: a.cpp:38:{{[0-9]+}}: remark: [CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair
//
// The copy constructor call is gone from both functions.
// IR-LABEL: cir.func {{.*}}@_Z7readObjRKNSt3__110shared_ptrI3ObjEE(
// IR-NOT: cir.call @_ZNSt3__110shared_ptrI3ObjEC1ERKS2_(
// IR: cir.return
// IR-LABEL: cir.func {{.*}}@_ZL9readLocalRKNSt3__110shared_ptrIN12_GLOBAL__N_15LocalEEE{{.*}}(
// IR-NOT: cir.call @_ZNSt3__110shared_ptrIN12_GLOBAL__N_15LocalEEC1ERKS3_
// IR: cir.return

//--- a.cpp
namespace std {
inline namespace __1 {
template <typename T> class [[gsl::Owner(T)]] shared_ptr {
  T *ptr;
  long *count;

public:
  explicit shared_ptr(T *p) : ptr(p), count(new long(1)) {}
  shared_ptr(const shared_ptr &o) : ptr(o.ptr), count(o.count) { ++*count; }
  ~shared_ptr() {
    if (--*count == 0)
      delete ptr;
  }
  T *operator->() const { return ptr; }
  T *get() const { return ptr; }
};
} // namespace __1
} // namespace std

struct Obj {
  int v;
};

namespace {
struct Local {
  int v;
};
} // namespace

int readObj(const std::shared_ptr<Obj> &p) {
  std::shared_ptr<Obj> copy = p;
  return copy->v;
}

// shared_ptr<Local>'s members have internal linkage, as does readLocal, so
// under -funique-internal-linkage-names their names end in .__uniq.<n>.
static int readLocal(const std::shared_ptr<Local> &p) {
  std::shared_ptr<Local> copy = p;
  return copy.get()->v;
}

int entryLocal(int v) {
  std::shared_ptr<Local> p(new Local{v});
  return readLocal(p);
}

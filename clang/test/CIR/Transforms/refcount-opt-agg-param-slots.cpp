// cir-refcount-opt's aggregate phase inlines the constructor of `h`. The
// inlined body begins with the slots of `this`, `tag` and `o`, each stored
// once and then loaded. Forwarding one slot erases its store and loads, and
// those are later entries in the list of inlined operations that the phase
// walks. The walk must skip them: before it did, AddressSanitizer reported a
// heap use-after-free in `forwardParamSlots` on this test.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt-agg \
// RUN:   -fclangir-emit-pass-remarks -clangir-verify-diagnostics \
// RUN:   -clangir-verify-diagnostics-only-expected -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

namespace std {
struct _Cnt {
  int strong;
};
template <typename T> struct __attribute__((trivial_abi)) shared_ptr {
  T *_p = nullptr;
  _Cnt *_c = nullptr;
  shared_ptr() = default;
  shared_ptr(const shared_ptr &o) noexcept : _p(o._p), _c(o._c) {
    if (_c)
      ++_c->strong;
  }
  ~shared_ptr() noexcept {
    if (_c && --_c->strong == 0) {
      delete _p;
      delete _c;
    }
  }
};
} // namespace std

struct Obj {
  int v;
};

struct Holder {
  Holder(int tag, const std::shared_ptr<Obj> &o) : _tag(tag), _o(o) {}
  int _tag;
  std::shared_ptr<Obj> _o;
};

int discard(int tag, const std::shared_ptr<Obj> &src) {
  Holder h(tag, src); // expected-remark {{[CIR-PASS:cir-refcount-opt] aggregate: local aggregate 'h': 1 shared_ptr member copies borrow; 1 member destructors erased; owned copies made at 0 upgrade points}}
  return h._tag;
}

// The constructor is inlined with its parameter slots forwarded, the member
// copy is a bitwise borrow of `src`, and the destructor is gone.
// CHECK-LABEL: cir.func {{.*}}@_Z7discardiRKSt10shared_ptrI3ObjE
// CHECK: %[[H:.*]] = cir.alloca !rec_Holder
// CHECK-NOT: cir.alloca
// CHECK-NOT: cir.call
// CHECK: cir.store {{.*}}%arg0
// CHECK: %[[O:.*]] = cir.get_member %[[H]][1] {name = "_o"}
// CHECK: %[[V:.*]] = cir.load %arg1
// CHECK: cir.store %[[V]], %[[O]]
// CHECK-NOT: cir.call
// CHECK: cir.return

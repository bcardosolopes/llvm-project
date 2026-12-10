// cir-refcount-opt removes a copy only when nothing between it and its
// destructor can change or observe the source. A write to the source in a
// switch case that ends in break or continue is between them, as is the code
// a skipped case leads to.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

namespace webrtc {
template <class T> class scoped_refptr {
public:
  scoped_refptr(T *p) : ptr_(p) {
    if (ptr_)
      ptr_->AddRef();
  }
  scoped_refptr(const scoped_refptr &r) : ptr_(r.ptr_) {
    if (ptr_)
      ptr_->AddRef();
  }
  ~scoped_refptr() {
    if (ptr_)
      ptr_->Release();
  }
  scoped_refptr &operator=(decltype(nullptr)) {
    if (ptr_)
      ptr_->Release();
    ptr_ = nullptr;
    return *this;
  }
  T *operator->() const { return ptr_; }

private:
  T *ptr_;
};
} // namespace webrtc

struct Obj {
  void AddRef() const { ++rc; }
  void Release() const {
    if (--rc == 0)
      delete this;
  }
  mutable int rc = 0;
  int v = 7;
};

using webrtc::scoped_refptr;
scoped_refptr<Obj> make();
int g;

// The source is reset in a case that ends in break.
// CHECK-LABEL: cir.func {{.*}}@_Z11resetInCasei(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int resetInCase(int k) {
  scoped_refptr<Obj> src = make();
  int seen;
  {
    scoped_refptr<Obj> c = src;
    switch (k) {
    case 0:
      src = nullptr;
      break;
    default:
      break;
    }
    seen = c->v;
  }
  return seen;
}

// The source is reset in a case that ends in continue.
// CHECK-LABEL: cir.func {{.*}}@_Z13resetContinuei(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int resetContinue(int n) {
  scoped_refptr<Obj> src = make();
  int s = 0;
  for (int i = 0; i < n; ++i) {
    scoped_refptr<Obj> c = src;
    switch (i) {
    case 0:
      src = nullptr;
      s += c->v;
      continue;
    default:
      break;
    }
    g = s;
  }
  return s;
}

// Positive control: nothing in the switch touches the source.
// CHECK-LABEL: cir.func {{.*}}@_Z9untouchedi(
// CHECK-NOT: @_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int untouched(int k) {
  scoped_refptr<Obj> src = make();
  int seen = 0;
  {
    scoped_refptr<Obj> c = src;
    switch (k) {
    case 0:
      g = 1;
      break;
    }
    seen = c->v;
  }
  return seen;
}

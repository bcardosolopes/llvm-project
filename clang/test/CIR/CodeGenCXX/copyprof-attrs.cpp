// REQUIRES: x86-registered-target
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm -disable-llvm-passes -fcopyprof -fcopyprof-static-size-threshold=16 %s -o - | FileCheck %s --check-prefix=T16
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm -disable-llvm-passes -fcopyprof -fcopyprof-static-size-threshold=8 %s -o - | FileCheck %s --check-prefix=T8

// CIRGen parity with classical CodeGen for CopyProf special-member
// attributes: C++ special members at or above the static size threshold get
// copyprof-* function attributes carrying the object size; smaller objects
// and move constructors do not.

struct Small {
  long a;
  Small() : a(0) {}
  Small(const Small &other) : a(other.a) {}
  Small &operator=(const Small &other) {
    a = other.a;
    return *this;
  }
  ~Small() {}
};
static_assert(sizeof(Small) == 8);

struct Large {
  long a[2];
  Large() : a{0, 0} {}
  Large(const Large &other) {
    a[0] = other.a[0];
    a[1] = other.a[1];
  }
  Large &operator=(const Large &other) {
    a[0] = other.a[0];
    a[1] = other.a[1];
    return *this;
  }
  ~Large() {}
};
static_assert(sizeof(Large) == 16);

struct Movable {
  long a[2];
  Movable() : a{0, 0} {}
  Movable(Movable &&other) {
    a[0] = other.a[0];
    a[1] = other.a[1];
  }
  ~Movable() {}
};
static_assert(sizeof(Movable) == 16);

void test() {
  Small s1;
  Small s2(s1);
  s1 = s2;

  Large l1;
  Large l2(l1);
  l1 = l2;

  Movable m1;
  Movable m2(static_cast<Movable &&>(m1));
}

// Threshold 16: `Small` must not be annotated but `Large` must be. The move
// constructor must not be annotated even though it is above the threshold,
// while the plain `Movable` constructor and destructor must be. CIR emits all
// constructors before destructors, and members sharing the same attribute set
// reuse the same capture below.

// T16: define {{.*}} @_ZN5SmallC1Ev({{.*}}#[[SMALL:[0-9]+]]
// T16: define {{.*}} @_ZN5SmallC1ERKS_({{.*}}#[[SMALL]]
// T16: define {{.*}} @_ZN5SmallaSERKS_({{.*}}#[[SMALL]]
// T16: define {{.*}} @_ZN5LargeC1Ev({{.*}}#[[LARGE_CTOR:[0-9]+]]
// T16: define {{.*}} @_ZN5LargeC1ERKS_({{.*}}#[[LARGE_COPY_CTOR:[0-9]+]]
// T16: define {{.*}} @_ZN5LargeaSERKS_({{.*}}#[[LARGE_ASSIGN:[0-9]+]]
// T16: define {{.*}} @_ZN7MovableC1Ev({{.*}}#[[LARGE_CTOR]]
// T16: define {{.*}} @_ZN7MovableC1EOS_({{.*}}#[[SMALL]]
// T16: define {{.*}} @_ZN7MovableD1Ev({{.*}}#[[LARGE_DTOR:[0-9]+]]
// T16: define {{.*}} @_ZN5LargeD1Ev({{.*}}#[[LARGE_DTOR]]
// T16: define {{.*}} @_ZN5SmallD1Ev({{.*}}#[[SMALL]]

// T16: attributes #[[SMALL]] =
// T16-NOT: "copyprof-
// T16: attributes #[[LARGE_CTOR]] = {{{.*}}"copyprof-ctor"="16"{{.*}}}
// T16: attributes #[[LARGE_COPY_CTOR]] = {{{.*}}"copyprof-copy-ctor"="16"{{.*}}}
// T16: attributes #[[LARGE_ASSIGN]] = {{{.*}}"copyprof-copy-assign-op"="16"{{.*}}}
// T16: attributes #[[LARGE_DTOR]] = {{{.*}}"copyprof-dtor"="16"{{.*}}}

// Threshold 8: both `Small` and `Large` must be annotated.

// T8: define {{.*}} @_ZN5SmallC1Ev({{.*}}#[[SMALL_CTOR:[0-9]+]]
// T8: define {{.*}} @_ZN5SmallC1ERKS_({{.*}}#[[SMALL_COPY_CTOR:[0-9]+]]
// T8: define {{.*}} @_ZN5SmallaSERKS_({{.*}}#[[SMALL_ASSIGN:[0-9]+]]
// T8: define {{.*}} @_ZN5SmallD1Ev({{.*}}#[[SMALL_DTOR:[0-9]+]]

// T8: attributes #[[SMALL_CTOR]] = {{{.*}}"copyprof-ctor"="8"{{.*}}}
// T8: attributes #[[SMALL_COPY_CTOR]] = {{{.*}}"copyprof-copy-ctor"="8"{{.*}}}
// T8: attributes #[[SMALL_ASSIGN]] = {{{.*}}"copyprof-copy-assign-op"="8"{{.*}}}
// T8: attributes #[[SMALL_DTOR]] = {{{.*}}"copyprof-dtor"="8"{{.*}}

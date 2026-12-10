// The points-to analysis models a copy or move special member as a
// member-wise copy into the object it builds. One that reads a pointer from
// its source and keeps it anywhere else, such as a pointer the source holds
// to itself, is an ordinary call instead, so that pointer escapes. Copying
// the pointer into the new object is the member-wise copy and keeps nothing.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-dead-moved-from-dtor \
// RUN:   -Rpass-missed=cir-dead-moved-from-dtor -emit-cir %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --implicit-check-not="may keep the address"

struct S;
S *held;
struct S {
  S *self = nullptr;
  S() {}
  S(const S &o) : self(nullptr) { held = o.self; }
};
struct T {
  T *self = nullptr;
  T() {}
  T(const T &o) : self(o.self) {}
};

// CHECK: remark: a constructor or assignment of 'S' may keep the address
void keepsHeld(const S &a) { S b(a); }
void copiesHeld(const T &a) { T b(a); }

// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-raise -mllvm -cir-test-container-state \
// RUN:   -I %S/Inputs %s -o - | FileCheck %s

// A member can hand out a position in the buffer (rbegin, and the iterator
// insert(iterator, c) returns) or take over a buffer that something else
// points into (a move with an allocator). After one, the string's contents
// stay unknown, even after members that would set them. Members that do
// neither (insert at an index, assignment of a character) keep them.

#include "std-containers.h"

// CHECK-LABEL: cir.func {{.*}}@_Z12after_rbeginv
// CHECK: 4sizeEv({{.*}}container_facts = "size: size [2, 2], capacity >= 2, local"
unsigned long after_rbegin() {
  std::string s("hello");
  s.rbegin();
  s.clear();
  s.append("ab");
  return s.size();
}

// CHECK-LABEL: cir.func {{.*}}@_Z25after_move_with_allocatorv
// CHECK: 4sizeEv({{.*}}container_facts = "size: size [2, 2], capacity >= 2, local"
unsigned long after_move_with_allocator() {
  std::string src("0123456789012345678901234");
  std::string d(static_cast<std::string &&>(src), std::allocator<char>());
  d.clear();
  d.append("ab");
  return d.size();
}

// The position comes from outside, so only insert's result exposes the
// buffer.
// CHECK-LABEL: cir.func {{.*}}@_Z15after_insert_at
// CHECK: 4sizeEv({{.*}}container_facts = "size: size [2, 2], capacity >= 5, local"
unsigned long after_insert_at(std::string::iterator p) {
  std::string s("hello");
  s.insert(p, 'x');
  s.clear();
  s.append("ab");
  return s.size();
}

// CHECK-LABEL: cir.func {{.*}}@_Z18after_insert_indexv
// CHECK: 4sizeEv({{.*}}contents 'ab'
unsigned long after_insert_index() {
  std::string s("hello");
  s.insert(0, "x");
  s.clear();
  s.append("ab");
  return s.size();
}

// CHECK-LABEL: cir.func {{.*}}@_Z17after_assign_charv
// CHECK: 4sizeEv({{.*}}contents 'ab'
unsigned long after_assign_char() {
  std::string s("hello");
  s = 'c';
  s.clear();
  s.append("ab");
  return s.size();
}

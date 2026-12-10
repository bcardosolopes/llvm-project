// Audit hypothesis B: isCopy() accepts ANY copy special member, so a type whose
// copy assignment has an observable side effect its move assignment does not
// share is miscompiled — the program prints "move" where the source says
// "copy". The pass has no notion of copy/move equivalence.
//
// This is an execution test: the divergence is behavioural, not structural, so
// only running the program catches it. The pass now rewrites a copy only when
// the copy and the move are proven equivalent, which Logger's are not.

// REQUIRES: x86-registered-target
// REQUIRES: system-linux
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
// RUN:   -emit-llvm %s -o %t.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.ll -lstdc++ -o %t.exe
// RUN: %t.exe | FileCheck %s

// CHECK: copy
// CHECK-NOT: move

extern "C" int puts(const char *);

struct Logger {
  int id = 0;
  Logger() = default;
  Logger &operator=(const Logger &o);
  Logger &operator=(Logger &&o);
};
Logger &Logger::operator=(const Logger &o) {
  id = o.id;
  puts("copy");
  return *this;
}
Logger &Logger::operator=(Logger &&o) {
  id = o.id;
  puts("move");
  return *this;
}

int main() {
  Logger a, b;
  a.id = 7;
  b = a; // the source says: print "copy"
  return b.id == 7 ? 0 : 1;
}

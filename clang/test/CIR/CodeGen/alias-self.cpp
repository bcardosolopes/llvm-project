// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-cir -verify %s -o /dev/null
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-llvm -verify %s -o /dev/null
// RUN: %clang_cc1 -triple aarch64-linux-android29 -emit-llvm -verify %s -o /dev/null

// An alias to itself is reported where it is emitted, as classic CodeGen
// reports it. After that error no other alias is checked, in either.

extern "C" void self() __attribute__((alias("self"))); // expected-error {{alias definition is part of a cycle}}
extern "C" void to_self() __attribute__((alias("self")));
extern "C" void undefined() __attribute__((alias("nonexistent")));

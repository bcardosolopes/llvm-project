// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O2 \
// RUN:   -disable-llvm-passes -fclangir -fclangir-debug-info-at-cirgen \
// RUN:   -fclangir-mem2reg -debug-info-kind=limited -emit-llvm %s -o - \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O2 \
// RUN:   -disable-llvm-passes -debug-info-kind=limited -emit-llvm %s -o - \
// RUN:   | FileCheck %s

// A linkage name is the symbol of the function or variable it describes.
// Lambdas in a function that is not inline are numbered (`$_N`) in the
// order a mangler meets them. CIRGen describes the debug information with
// classic CodeGen's builder, which mangles with a context of its own: its
// numbers must not reach the linkage names, or the `operator()` of one
// lambda is described with the name of another's. A constructor or a
// destructor is declared by its unified name (C4, D4), which takes the same
// numbers.

int sink(long);
template <class T> int seen = 0;
template <class F> int call(F f) { return f(1); }
template <class F> int call2(F f) { return f('c'); }
template <class F> __attribute__((noinline)) int keepA(F f) { return f(); }
template <class F> __attribute__((noinline)) int keepB(F f) { return f(); }
template <class F> struct Holder {
  F f;
  Holder(F f) : f(f) {}
  ~Holder() { sink(0); }
};

int build(int x) {
  auto s1 = [x]() {
    static int count = 0;
    return sink(x + ++count);
  };
  auto s2 = [x]() { return sink(x + 1); };
  auto g1 = [&](auto y) { return sink(y + x); };
  auto g2 = [&](auto y) { return sink(y * x); };
  ++seen<decltype(s2)>;
  Holder<decltype(s1)> holder(s1);
  return keepA(s1) + keepB(s2) + call(g1) + call2(g2) + g1(3L) +
         g2(short(4));
}

// CHECK-DAG: @"_Z4seenIZ5buildiE3$_[[S2:[0-9]+]]E" = {{.*}}, !dbg ![[SEENX:[0-9]+]]
// CHECK-DAG: @"_ZZZ5buildiENK3$_[[S1:[0-9]+]]clEvE5count" = internal global
// CHECK-DAG: define {{.*}}@"_Z5keepAIZ5buildiE3$_[[S1]]EiT_"(
// CHECK-DAG: define {{.*}}@"_Z5keepBIZ5buildiE3$_[[S2]]EiT_"(
// CHECK-DAG: define {{.*}}@"_ZZ5buildiENK3$_[[S1]]clEv"(
// CHECK-DAG: define {{.*}}@"_ZZ5buildiENK3$_[[S2]]clEv"(
// CHECK-DAG: define {{.*}}@"_Z4callIZ5buildiE3$_[[G1:[0-9]+]]EiT_"(
// CHECK-DAG: define {{.*}}@"_Z5call2IZ5buildiE3$_[[G2:[0-9]+]]EiT_"(
// CHECK-DAG: define {{.*}}@"_ZZ5buildiENK3$_[[G1]]clIiEEDaT_"(
// CHECK-DAG: define {{.*}}@"_ZZ5buildiENK3$_[[G1]]clIlEEDaT_"(
// CHECK-DAG: define {{.*}}@"_ZZ5buildiENK3$_[[G2]]clIcEEDaT_"(
// CHECK-DAG: define {{.*}}@"_ZZ5buildiENK3$_[[G2]]clIsEEDaT_"(
// CHECK-DAG: define {{.*}}@"_ZN6HolderIZ5buildiE3$_[[S1]]EC2ES0_"(
// CHECK-DAG: define {{.*}}@"_ZN6HolderIZ5buildiE3$_[[S1]]ED2Ev"(

// CHECK-DAG: ![[SEENX]] = !DIGlobalVariableExpression(var: ![[SEEN:[0-9]+]],
// CHECK-DAG: ![[SEEN]] = distinct !DIGlobalVariable(name: "seen", linkageName: "_Z4seenIZ5buildiE3$_[[S2]]E"
// CHECK-DAG: !DISubprogram(name: "keepA<{{.*}}>", linkageName: "_Z5keepAIZ5buildiE3$_[[S1]]EiT_"
// CHECK-DAG: !DISubprogram(name: "keepB<{{.*}}>", linkageName: "_Z5keepBIZ5buildiE3$_[[S2]]EiT_"
// CHECK-DAG: !DISubprogram(name: "call<{{.*}}>", linkageName: "_Z4callIZ5buildiE3$_[[G1]]EiT_"
// CHECK-DAG: !DISubprogram(name: "call2<{{.*}}>", linkageName: "_Z5call2IZ5buildiE3$_[[G2]]EiT_"
// CHECK-DAG: !DISubprogram(name: "operator()", linkageName: "_ZZ5buildiENK3$_[[S1]]clEv"
// CHECK-DAG: !DISubprogram(name: "operator()", linkageName: "_ZZ5buildiENK3$_[[S2]]clEv"
// CHECK-DAG: !DISubprogram(name: "operator()<int>", linkageName: "_ZZ5buildiENK3$_[[G1]]clIiEEDaT_"
// CHECK-DAG: !DISubprogram(name: "operator()<long>", linkageName: "_ZZ5buildiENK3$_[[G1]]clIlEEDaT_"
// CHECK-DAG: !DISubprogram(name: "operator()<char>", linkageName: "_ZZ5buildiENK3$_[[G2]]clIcEEDaT_"
// CHECK-DAG: !DISubprogram(name: "operator()<short>", linkageName: "_ZZ5buildiENK3$_[[G2]]clIsEEDaT_"
// CHECK-DAG: !DISubprogram(name: "Holder", linkageName: "_ZN6HolderIZ5buildiE3$_[[S1]]EC2ES0_"
// CHECK-DAG: !DISubprogram(name: "Holder", linkageName: "_ZN6HolderIZ5buildiE3$_[[S1]]EC4ES0_"
// CHECK-DAG: !DISubprogram(name: "~Holder", linkageName: "_ZN6HolderIZ5buildiE3$_[[S1]]ED2Ev"
// CHECK-DAG: !DISubprogram(name: "~Holder", linkageName: "_ZN6HolderIZ5buildiE3$_[[S1]]ED4Ev"

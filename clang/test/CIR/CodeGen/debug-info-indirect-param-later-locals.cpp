// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -fclangir \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm.cir.ll
// RUN: FileCheck --input-file=%t.arm.cir.ll %s
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm.ogcg.ll
// RUN: FileCheck --input-file=%t.arm.ogcg.ll %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -fclangir \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm64.cir.ll
// RUN: FileCheck --input-file=%t.arm64.cir.ll %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.arm64.ogcg.ll
// RUN: FileCheck --input-file=%t.arm64.ogcg.ll %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-android -fclangir \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.x64.cir.ll
// RUN: FileCheck --input-file=%t.x64.cir.ll %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-android \
// RUN:   -emit-llvm -debug-info-kind=limited %s -o %t.x64.ogcg.ll
// RUN: FileCheck --input-file=%t.x64.ogcg.ll %s
// RUN: FileCheck --input-file=%t.arm.cir.ll %s --check-prefix=SIG
// RUN: FileCheck --input-file=%t.arm.ogcg.ll %s --check-prefix=SIG
// RUN: FileCheck --input-file=%t.arm64.cir.ll %s --check-prefix=SIG
// RUN: FileCheck --input-file=%t.arm64.ogcg.ll %s --check-prefix=SIG
// RUN: FileCheck --input-file=%t.x64.cir.ll %s --check-prefix=SIG
// RUN: FileCheck --input-file=%t.x64.ogcg.ll %s --check-prefix=SIG

// A record parameter passed indirectly has a debug variable that holds a
// pointer to it. The repair of the debug types after translation must not
// take that pointer as the type of the record: the locals of the record
// type in later functions keep the record, and pointers to them keep one
// level of pointer, as classic CodeGen describes them.
//
// The signature of a function that takes the record by value has the
// record, and reference parameters and returns stay references (SIG).
//
// The indirect parameter itself is not checked here: ClangIR describes it
// as a pointer to the record, where classic CodeGen describes the record
// with a DW_OP_deref location. Nor is a reference return in a function
// before any reference parameter: ClangIR describes it as a pointer.

// A class with a non-trivial copy constructor and destructor is passed
// indirectly on every target.
struct NT {
  int a;
  NT(int v) : a(v) {}
  NT(const NT &o) : a(o.a) {}
  ~NT() {}
};

int before(int x) {
  NT n0(x);
  NT *q = &n0;
  return n0.a + q->a;
}

int byval(NT n) { return n.a; }

int after(int x) {
  NT n1(x);
  NT *p = &n1;
  return n1.a + p->a;
}

// A plain record of 24 bytes is passed indirectly on aarch64.
struct B {
  long long a, b, c;
};

long long beforeB(long long x) {
  B b0 = {x, x, x};
  B *q = &b0;
  return b0.a + q->b;
}

long long byvalB(B b) { return b.a; }

long long afterB(long long x) {
  B b1 = {x, x, x};
  B *p = &b1;
  return b1.a + p->c;
}

int g;
int &pick(int &a) { return a; }
int &get2() { return g; }
void take(int &a, const int &b, int &&c, NT &d, const NT &e) {}

// CHECK-DAG: ![[BEFORE:[0-9]+]] = distinct !DISubprogram(name: "before",
// CHECK-DAG: !DILocalVariable(name: "n0", scope: ![[BEFORE]],{{.*}} type: ![[NT:[0-9]+]])
// CHECK-DAG: ![[NT]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "NT",
// CHECK-DAG: ![[PNT:[0-9]+]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[NT]], size: {{32|64}})
// CHECK-DAG: !DILocalVariable(name: "q", scope: ![[BEFORE]],{{.*}} type: ![[PNT]])
// CHECK-DAG: ![[AFTER:[0-9]+]] = distinct !DISubprogram(name: "after",
// CHECK-DAG: !DILocalVariable(name: "n1", scope: ![[AFTER]],{{.*}} type: ![[NT]])
// CHECK-DAG: !DILocalVariable(name: "p", scope: ![[AFTER]],{{.*}} type: ![[PNT]])

// CHECK-DAG: ![[BEFOREB:[0-9]+]] = distinct !DISubprogram(name: "beforeB",
// CHECK-DAG: !DILocalVariable(name: "b0", scope: ![[BEFOREB]],{{.*}} type: ![[B:[0-9]+]])
// CHECK-DAG: ![[B]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "B",
// CHECK-DAG: ![[PB:[0-9]+]] = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: ![[B]], size: {{32|64}})
// CHECK-DAG: !DILocalVariable(name: "q", scope: ![[BEFOREB]],{{.*}} type: ![[PB]])
// CHECK-DAG: ![[AFTERB:[0-9]+]] = distinct !DISubprogram(name: "afterB",
// CHECK-DAG: !DILocalVariable(name: "b1", scope: ![[AFTERB]],{{.*}} type: ![[B]])
// CHECK-DAG: !DILocalVariable(name: "p", scope: ![[AFTERB]],{{.*}} type: ![[PB]])

// SIG-DAG: ![[INT:[0-9]+]] = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
// SIG-DAG: ![[RINT:[0-9]+]] = !DIDerivedType(tag: DW_TAG_reference_type, baseType: ![[INT]], size: {{32|64}})
// SIG-DAG: ![[CINT:[0-9]+]] = !DIDerivedType(tag: DW_TAG_const_type, baseType: ![[INT]])
// SIG-DAG: ![[RCINT:[0-9]+]] = !DIDerivedType(tag: DW_TAG_reference_type, baseType: ![[CINT]], size: {{32|64}})
// SIG-DAG: ![[RRINT:[0-9]+]] = !DIDerivedType(tag: DW_TAG_rvalue_reference_type, baseType: ![[INT]], size: {{32|64}})
// SIG-DAG: distinct !DISubprogram(name: "byval",{{.*}} type: ![[BYVALT:[0-9]+]]
// SIG-DAG: ![[BYVALT]] = !DISubroutineType({{.*}}types: ![[BYVALTS:[0-9]+]])
// SIG-DAG: ![[BYVALTS]] = !{![[INT]], ![[BYVALNT:[0-9]+]]}
// SIG-DAG: ![[BYVALNT]] = distinct !DICompositeType(tag: DW_TAG_structure_type, name: "NT",
// SIG-DAG: distinct !DISubprogram(name: "pick",{{.*}} type: ![[PICKT:[0-9]+]]
// SIG-DAG: ![[PICKT]] = !DISubroutineType({{.*}}types: ![[PICKTS:[0-9]+]])
// SIG-DAG: ![[PICKTS]] = !{![[RINT]], ![[RINT]]}
// SIG-DAG: distinct !DISubprogram(name: "get2",{{.*}} type: ![[GET2T:[0-9]+]]
// SIG-DAG: ![[GET2T]] = !DISubroutineType({{.*}}types: ![[GET2TS:[0-9]+]])
// SIG-DAG: ![[GET2TS]] = !{![[RINT]]}
// SIG-DAG: distinct !DISubprogram(name: "take",{{.*}} type: ![[TAKET:[0-9]+]]
// SIG-DAG: ![[TAKET]] = !DISubroutineType({{.*}}types: ![[TAKETS:[0-9]+]])
// SIG-DAG: ![[TAKETS]] = !{null, ![[RINT]], ![[RCINT]], ![[RRINT]], ![[RNT:[0-9]+]], ![[RCNT:[0-9]+]]}
// SIG-DAG: ![[RNT]] = !DIDerivedType(tag: DW_TAG_reference_type, baseType: ![[TNT:[0-9]+]], size: {{32|64}})
// SIG-DAG: ![[RCNT]] = !DIDerivedType(tag: DW_TAG_reference_type, baseType: ![[CNT:[0-9]+]], size: {{32|64}})
// SIG-DAG: ![[CNT]] = !DIDerivedType(tag: DW_TAG_const_type, baseType: ![[TNT]])

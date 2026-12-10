// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir -fclangir-move-opt -fclangir-force-instantiation -Rpass=cir-move-opt -Rpass-missed=cir-move-opt -emit-cir %s -o %t.cir 2>&1 | FileCheck --check-prefix=REMARK %s
// RUN: FileCheck --input-file=%t.cir %s
//
// cir-move-opt turns a copy into a move only when the copy and the move
// special member are proven to behave the same: both trivial, a vetted
// standard library type (std::basic_string over std::allocator), or bodies
// that are the same code up to such pairs. A copy whose special members do
// something else is left alone.

typedef __typeof__(sizeof(int)) size_t;
extern "C" int puts(const char *);
extern "C" void *memcpy(void *, const void *, size_t);

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};
template <class C, class Tr = char_traits<C>, class A = allocator<C>>
class basic_string {
  C *p;
  size_t n;

public:
  basic_string() {}
  basic_string(const basic_string &o) : p(new C[o.n]), n(o.n) {
    memcpy(p, o.p, n);
  }
  basic_string(basic_string &&o) : p(o.p), n(o.n) {
    o.p = nullptr;
    o.n = 0;
  }
  basic_string &operator=(const basic_string &o);
  basic_string &operator=(basic_string &&o);
};
typedef basic_string<char> string;

template <class T, class A = allocator<T>> class vector {
  T *b, *e;

public:
  vector() {}
  vector(const vector &o) : b(new T[o.e - o.b]), e(b + (o.e - o.b)) {}
  vector(vector &&o) : b(o.b), e(o.e) { o.b = o.e = nullptr; }
};

template <class T> class optional {
  T v;
  bool has;

public:
  optional() {}
  optional(const optional &o) : v(o.v), has(o.has) {}
  optional(optional &&o) : v(static_cast<T &&>(o.v)), has(o.has) {}
};

// A reference-counted handle. Its move gives the destination what the
// source owned, so the object would die with the destination instead of
// with the source: never accepted.
template <class T> class shared_ptr {
  T *p;
  long *count;

public:
  shared_ptr() {}
  shared_ptr(const shared_ptr &o) : p(o.p), count(o.count) { ++*count; }
  shared_ptr(shared_ptr &&o) : p(o.p), count(o.count) {
    o.p = nullptr;
    o.count = nullptr;
  }
};
} // namespace __1
} // namespace std

namespace Eigen {
template <class S, int R, int C, int O, int MR, int MC> class Matrix {
  S m[R * C];

public:
  Matrix() {}
  Matrix(const Matrix &o) { copyFrom(o); }
  Matrix(Matrix &&o) { swapWith(o); }
  // Defined, so the passes see that they keep no address of the source.
  void copyFrom(const Matrix &o) {
    for (int i = 0; i < R * C; ++i)
      m[i] = o.m[i];
  }
  void swapWith(Matrix &o) {
    for (int i = 0; i < R * C; ++i) {
      S t = m[i];
      m[i] = o.m[i];
      o.m[i] = t;
    }
  }
};
} // namespace Eigen

template <class T> struct MyAlloc {};

// Copy and move print different things: not equivalent.
struct Logger {
  int id = 0;
  Logger() = default;
  Logger(const Logger &o) : id(o.id) { puts("copy"); }
  Logger(Logger &&o) : id(o.id) { puts("move"); }
};

// User-written, but the move does exactly what the copy does.
struct SameBody {
  int a;
  SameBody() {}
  SameBody(const SameBody &o) : a(o.a) {}
  SameBody(SameBody &&o) : a(o.a) {}
};

// Memberwise special members over a vetted string.
struct HasString {
  std::string s;
  int x;
};

// Memberwise special members over a member that is not equivalent.
struct HasLogger {
  Logger l;
  int x;
};

// Use each move once so that the translation unit defines it: an implicitly
// declared or template member is defined only when it is used.
void useMoves(HasString &h, HasLogger &l, std::string &s,
              std::basic_string<char, std::char_traits<char>, MyAlloc<char>> &o) {
  HasString h2(static_cast<HasString &&>(h));
  HasLogger l2(static_cast<HasLogger &&>(l));
  std::string s2(static_cast<std::string &&>(s));
  std::basic_string<char, std::char_traits<char>, MyAlloc<char>> o2(
      static_cast<std::basic_string<char, std::char_traits<char>,
                                    MyAlloc<char>> &&>(o));
}

void useMoreMoves(std::vector<int> &vi, std::vector<Logger> &vl,
                  std::optional<int> &oi, std::shared_ptr<int> &sp,
                  Eigen::Matrix<float, 3, 1, 0, 3, 1> &m) {
  std::vector<int> vi2(static_cast<std::vector<int> &&>(vi));
  std::vector<Logger> vl2(static_cast<std::vector<Logger> &&>(vl));
  std::optional<int> oi2(static_cast<std::optional<int> &&>(oi));
  std::shared_ptr<int> sp2(static_cast<std::shared_ptr<int> &&>(sp));
  Eigen::Matrix<float, 3, 1, 0, 3, 1> m2(
      static_cast<Eigen::Matrix<float, 3, 1, 0, 3, 1> &&>(m));
}

void sinkVI(std::vector<int>);
void sinkVL(std::vector<Logger>);
void sinkOI(std::optional<int>);
void sinkSP(std::shared_ptr<int>);
void sinkM(Eigen::Matrix<float, 3, 1, 0, 3, 1>);
void sinkS(SameBody);
void sinkH(HasString);
void sinkL(Logger);
void sinkHL(HasLogger);
void sinkStr(std::string);
void sinkAlloc(std::basic_string<char, std::char_traits<char>, MyAlloc<char>>);

// REMARK-DAG: remark: the copy and the move special member are not proven to behave the same
// CHECK-LABEL: @_Z10testLoggerv
// CHECK: cir.call @_ZN6LoggerC1ERKS_
void testLogger() { Logger a; sinkL(a); }

// REMARK-DAG: remark: transformed copy into move
// CHECK-LABEL: @_Z12testSameBodyv
// CHECK: cir.call @_ZN8SameBodyC1EOS_
void testSameBody() { SameBody a; sinkS(a); }

// REMARK-DAG: remark: transformed copy into move
// CHECK-LABEL: @_Z10testStringv
// CHECK: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC1EOS5_
void testString() { std::string a; sinkStr(a); }

// REMARK-DAG: remark: transformed copy into move
// CHECK-LABEL: @_Z13testHasStringv
// CHECK: cir.call @_ZN9HasStringC1EOS_
void testHasString() { HasString a; sinkH(a); }

// REMARK-DAG: remark: the copy and the move special member are not proven to behave the same
// CHECK-LABEL: @_Z13testHasLoggerv
// CHECK: cir.call @_ZN9HasLoggerC1ERKS_
void testHasLogger() { HasLogger a; sinkHL(a); }

// A string over another allocator is not vetted, and its copy and move bodies
// differ.
// REMARK-DAG: remark: the copy and the move special member are not proven to behave the same
// CHECK-LABEL: @_Z14testOtherAllocv
// CHECK: cir.call @_ZNSt3__112basic_stringIc{{.*}}MyAlloc{{.*}}C1ERKS{{.*}}
void testOtherAlloc() { std::basic_string<char, std::char_traits<char>, MyAlloc<char>> a; sinkAlloc(a); }

// A vector over std::allocator of a value type is accepted by name.
// REMARK-DAG: remark: transformed copy into move
// CHECK-LABEL: @_Z10testVecIntv
// CHECK: cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEC1EOS3_
void testVecInt() { std::vector<int> a; sinkVI(a); }

// Its elements' copy constructors print: not accepted.
// REMARK-DAG: remark: the copy and the move special member are not proven to behave the same
// CHECK-LABEL: @_Z13testVecLoggerv
// CHECK: cir.call @_ZNSt3__16vectorI6LoggerNS_9allocatorIS1_EEEC1ERKS4_
void testVecLogger() { std::vector<Logger> a; sinkVL(a); }

// REMARK-DAG: remark: transformed copy into move
// CHECK-LABEL: @_Z10testOptIntv
// CHECK: cir.call @_ZNSt3__18optionalIiEC1EOS1_
void testOptInt() { std::optional<int> a; sinkOI(a); }

// REMARK-DAG: remark: the copy and the move special member are not proven to behave the same
// CHECK-LABEL: @_Z10testSharedv
// CHECK: cir.call @_ZNSt3__110shared_ptrIiEC1ERKS1_
void testShared() { std::shared_ptr<int> a; sinkSP(a); }

// REMARK-DAG: remark: transformed copy into move
// CHECK-LABEL: @_Z9testEigenv
// CHECK: cir.call @_ZN5Eigen6MatrixIfLi3ELi1ELi0ELi3ELi1EEC1EOS1_
void testEigen() { Eigen::Matrix<float, 3, 1, 0, 3, 1> a; sinkM(a); }

// Sibling raw pointer or view paired with an owning container: bodies match
// memberwise (moving the string, copying the pointer/view), so mutating the
// moved string would alias the sibling pointer/view. Must stay a copy.
struct ViewSlice { const char *p; size_t n; };
struct HasStringAndPtr { std::string s; char *p; };
struct HasStringAndView { std::string s; ViewSlice v; };
struct HasStringAndVecPtr { std::string s; std::vector<char *> ps; };
struct IdenticalPtrWrap {
  char *p;
  IdenticalPtrWrap() : p(nullptr) {}
  IdenticalPtrWrap(const IdenticalPtrWrap &o) : p(o.p) {}
  IdenticalPtrWrap(IdenticalPtrWrap &&o) : p(o.p) {}
};
void sinkSPtr(HasStringAndPtr);
void sinkSView(HasStringAndView);
void sinkSVecPtr(HasStringAndVecPtr);
void sinkIdentPtr(IdenticalPtrWrap);
void anchorSib(HasStringAndPtr &&a, HasStringAndView &&b,
               HasStringAndVecPtr &&c, IdenticalPtrWrap &&d) {
  HasStringAndPtr a2(static_cast<HasStringAndPtr &&>(a)); (void)a2;
  HasStringAndView b2(static_cast<HasStringAndView &&>(b)); (void)b2;
  HasStringAndVecPtr c2(static_cast<HasStringAndVecPtr &&>(c)); (void)c2;
  IdenticalPtrWrap d2(static_cast<IdenticalPtrWrap &&>(d)); (void)d2;
}

// REMARK-DAG: remark: the copy and the move special member are not proven to behave the same
// CHECK-LABEL: @_Z19testHasStringAndPtrv
// CHECK: cir.call @_ZN15HasStringAndPtrC1ERKS_
void testHasStringAndPtr() { HasStringAndPtr a; sinkSPtr(a); }

// REMARK-DAG: remark: the copy and the move special member are not proven to behave the same
// CHECK-LABEL: @_Z20testHasStringAndViewv
// CHECK: cir.call @_ZN16HasStringAndViewC1ERKS_
void testHasStringAndView() { HasStringAndView a; sinkSView(a); }

// REMARK-DAG: remark: the copy and the move special member are not proven to behave the same
// CHECK-LABEL: @_Z22testHasStringAndVecPtrv
// CHECK: cir.call @_ZN18HasStringAndVecPtrC1ERKS_
void testHasStringAndVecPtr() { HasStringAndVecPtr a; sinkSVecPtr(a); }

// Identical copy and move bodies with a pointer member (no moved subobject):
// still safe to turn into a move.
// REMARK-DAG: remark: transformed copy into move
// CHECK-LABEL: @_Z20testIdenticalPtrWrapv
// CHECK: cir.call @_ZN16IdenticalPtrWrapC1EOS_
void testIdenticalPtrWrap() { IdenticalPtrWrap a; sinkIdentPtr(a); }

// REQUIRES: benchmark
// RUN: true
// Microbenchmark: Dead moved-from destructor elimination.
//
// Usage (run from build directory):
//   # Compile without optimization:
//   ./bin/clang++ -fclangir -S -emit-llvm -O0 -o /tmp/bench-without.ll \
//       ../clang/test/CIR/IncubatorTests/Benchmarks/dead-moved-from-dtor-bench.cpp
//   # Compile with dead-moved-from-dtor elimination:
//   ./bin/clang++ -fclangir -fclangir-dead-moved-from-dtor -S -emit-llvm -O0 \
//       -o /tmp/bench-with.ll \
//       ../clang/test/CIR/IncubatorTests/Benchmarks/dead-moved-from-dtor-bench.cpp
//   # Compare:
//   diff /tmp/bench-without.ll /tmp/bench-with.ll
//   grep -c '_ZN.*D1Ev\|_ZN.*D2Ev' /tmp/bench-without.ll /tmp/bench-with.ll
//
// This file uses opaque types to simulate std::unique_ptr, std::string,
// std::vector, and std::shared_ptr without requiring the C++ standard library
// headers (which are not available in lit test environments). The move
// semantics and destructor patterns are identical.

namespace std {
template<typename T> struct remove_reference       { typedef T type; };
template<typename T> struct remove_reference<T &>  { typedef T type; };
template<typename T> struct remove_reference<T &&> { typedef T type; };
template<typename T>
typename remove_reference<T>::type &&move(T &&t) noexcept;
}

// =====================================================================
// Type definitions simulating standard library types
// =====================================================================

// Simulates std::unique_ptr<int>
struct UniquePtr {
  UniquePtr();
  UniquePtr(UniquePtr &&);
  ~UniquePtr();
  int *ptr;
};

// Simulates std::string (with SSO buffer)
struct String {
  String();
  String(const char *);
  String(String &&);
  String(const String &);
  ~String();
  char *data;
  unsigned long size;
  unsigned long capacity;
};

// Simulates std::vector<int>
struct Vector {
  Vector();
  Vector(Vector &&);
  ~Vector();
  int *data;
  unsigned long size;
  unsigned long capacity;
};

// Simulates std::shared_ptr<int>
struct SharedPtr {
  SharedPtr();
  SharedPtr(SharedPtr &&);
  SharedPtr(const SharedPtr &);
  ~SharedPtr();
  int *ptr;
  void *control_block;
};

// Sinks
void consume_unique(UniquePtr p);
void consume_string(String s);
void consume_vector(Vector v);
void consume_shared(SharedPtr p);

void use_unique(UniquePtr &p);
void use_string(String &s);
void use_vector(Vector &v);

// =====================================================================
// Benchmark A: unique_ptr move-and-destroy
// After std::move(p), p is null. Destructor of null unique_ptr is a no-op.
// Expected: 1 dtor eliminated per move.
// =====================================================================
void bench_unique_ptr_move() {
  UniquePtr p;
  consume_unique(std::move(p));
  // p's destructor here is dead -- it's null after move
}

// =====================================================================
// Benchmark B: string move-and-destroy
// After std::move(s), s is empty. Destructor is a no-op.
// Expected: 1 dtor eliminated.
// =====================================================================
void bench_string_move() {
  String s("hello world, this is a long string to avoid SSO");
  consume_string(std::move(s));
  // s's destructor is dead -- it's empty after move
}

// =====================================================================
// Benchmark C: vector move-and-destroy
// After std::move(v), v is empty. Destructor is a no-op.
// Expected: 1 dtor eliminated.
// =====================================================================
void bench_vector_move() {
  Vector v;
  consume_vector(std::move(v));
  // v's destructor is dead
}

// =====================================================================
// Benchmark D: shared_ptr move-and-destroy
// After std::move(sp), sp is null. No refcount decrement needed.
// Expected: 1 dtor eliminated.
// =====================================================================
void bench_shared_ptr_move() {
  SharedPtr sp;
  consume_shared(std::move(sp));
  // sp's destructor is dead -- no refcount manipulation
}

// =====================================================================
// Benchmark E: Multiple moves in sequence (realistic pattern)
// Simulates building a collection via push_back(std::move(...))
// Expected: 3 dtors eliminated.
// =====================================================================
struct StringVec {
  StringVec();
  ~StringVec();
  void push_back(String &&s);
};

StringVec bench_multi_move() {
  StringVec result;
  String s1("first");
  String s2("second");
  String s3("third");
  result.push_back(std::move(s1)); // s1 dtor dead
  result.push_back(std::move(s2)); // s2 dtor dead
  result.push_back(std::move(s3)); // s3 dtor dead
  return result;
}

// =====================================================================
// Benchmark F: Chained ownership transfer
// a -> b -> c -> consume. All source dtors dead.
// Expected: 3 dtors eliminated.
// =====================================================================
void bench_chained_ownership() {
  UniquePtr a;
  UniquePtr b(std::move(a));  // a's dtor dead
  UniquePtr c(std::move(b));  // b's dtor dead
  consume_unique(std::move(c)); // c's dtor dead
}

// =====================================================================
// Benchmark G: Move in loop body (per-iteration optimization)
// Expected: 1 dtor eliminated per iteration (pattern fires each iteration).
// =====================================================================
void bench_loop_move(int n) {
  for (int i = 0; i < n; ++i) {
    String s("iteration data");
    consume_string(std::move(s));
  }
}

// =====================================================================
// Benchmark H: Move to local then use (only source dtor eliminated)
// Expected: 1 dtor eliminated (source a), destination b kept.
// =====================================================================
void bench_move_to_local() {
  Vector a;
  Vector b(std::move(a)); // a's dtor dead
  use_vector(b);
  // b's dtor remains -- b is still alive and in use
}

// =====================================================================
// Negative: Conditional move (must NOT optimize)
// =====================================================================
void bench_conditional_move(bool cond) {
  UniquePtr p;
  if (cond)
    consume_unique(std::move(p));
  // p's dtor must stay -- move may not have happened
}

// =====================================================================
// Negative: Use after move (must NOT optimize)
// =====================================================================
void bench_use_after_move() {
  Vector v;
  consume_vector(std::move(v));
  use_vector(v); // v is used after move
  // v's dtor must stay
}

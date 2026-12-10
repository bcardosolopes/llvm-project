// REQUIRES: benchmark
// RUN: true
// Timing benchmark for dead moved-from destructor elimination.
// Compile as a standalone executable and run to measure runtime impact.
//
// Usage:
//   # Baseline (standard codegen):
//   clang++ -O2 -o bench_baseline dead-moved-from-dtor-timing.cpp
//   ./bench_baseline
//
//   # With CIR and dead-moved-from-dtor elimination:
//   clang++ -fclangir -fclangir-dead-moved-from-dtor -O2 -o bench_opt \
//       dead-moved-from-dtor-timing.cpp
//   ./bench_opt

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// A simple RAII type that simulates std::unique_ptr behavior.
// Its destructor checks a null pointer and conditionally frees.
struct OwnedPtr {
  int *ptr;

  OwnedPtr() : ptr(new int(42)) {}
  OwnedPtr(OwnedPtr &&other) noexcept : ptr(other.ptr) { other.ptr = nullptr; }
  OwnedPtr &operator=(OwnedPtr &&other) noexcept {
    if (this != &other) {
      delete ptr;
      ptr = other.ptr;
      other.ptr = nullptr;
    }
    return *this;
  }
  ~OwnedPtr() {
    // This is the code that gets eliminated after a move.
    // Without the optimization, LLVM still emits this even though
    // ptr is guaranteed null.
    delete ptr;
  }

  OwnedPtr(const OwnedPtr &) = delete;
  OwnedPtr &operator=(const OwnedPtr &) = delete;
};

// A type simulating std::string with heap allocation.
struct OwnedString {
  char *data;
  size_t len;

  OwnedString(const char *s) : len(strlen(s)) {
    data = new char[len + 1];
    memcpy(data, s, len + 1);
  }
  OwnedString(OwnedString &&other) noexcept
      : data(other.data), len(other.len) {
    other.data = nullptr;
    other.len = 0;
  }
  ~OwnedString() { delete[] data; }

  OwnedString(const OwnedString &) = delete;
  OwnedString &operator=(const OwnedString &) = delete;
};

// Sink functions that prevent the compiler from optimizing away the objects.
void __attribute__((noinline)) consume_ptr(OwnedPtr p) {
  *(p.ptr) += 1;
}

void __attribute__((noinline)) consume_str(OwnedString s) {
  s.data[0] = 'x';
}

static const int ITERATIONS = 10'000'000;

void bench_ptr_move() {
  auto start = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < ITERATIONS; ++i) {
    OwnedPtr p;
    consume_ptr(static_cast<OwnedPtr &&>(p));
    // p's destructor is dead here -- ptr is null after move.
    // Without the opt: branch + null check + potential free.
    // With the opt: nothing.
  }
  auto end = std::chrono::high_resolution_clock::now();
  auto ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
  printf("bench_ptr_move:    %lld ms (%d iterations)\n", (long long)ms,
         ITERATIONS);
}

void bench_str_move() {
  auto start = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < ITERATIONS; ++i) {
    OwnedString s("hello world benchmark string data");
    consume_str(static_cast<OwnedString &&>(s));
    // s's destructor is dead here.
  }
  auto end = std::chrono::high_resolution_clock::now();
  auto ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
  printf("bench_str_move:    %lld ms (%d iterations)\n", (long long)ms,
         ITERATIONS);
}

void bench_chained_move() {
  auto start = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < ITERATIONS; ++i) {
    OwnedPtr a;
    OwnedPtr b(static_cast<OwnedPtr &&>(a));
    consume_ptr(static_cast<OwnedPtr &&>(b));
    // Both a and b's destructors are dead.
  }
  auto end = std::chrono::high_resolution_clock::now();
  auto ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
  printf("bench_chained_move: %lld ms (%d iterations)\n", (long long)ms,
         ITERATIONS);
}

int main() {
  printf("Dead Moved-From Destructor Elimination Timing Benchmark\n");
  printf("========================================================\n");
  printf("Iterations: %d\n\n", ITERATIONS);

  bench_ptr_move();
  bench_str_move();
  bench_chained_move();

  return 0;
}

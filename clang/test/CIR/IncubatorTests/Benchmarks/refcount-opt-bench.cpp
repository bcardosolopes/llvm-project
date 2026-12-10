// REQUIRES: benchmark
// RUN: true
//===- refcount-opt-bench.cpp - Microbenchmarks for refcount-opt ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Microbenchmarks demonstrating the refcount-opt pass across different smart
// pointer types. Each benchmark measures the overhead of redundant atomic
// refcount increment/decrement pairs that the pass eliminates.
//
// Build without optimization:
//   clang++ -std=c++17 -O2 -o bench-noopt refcount-opt-bench.cpp
//
// Build with CIR refcount optimization:
//   clang++ -std=c++17 -O2 -fclangir -fclangir-refcount-opt \
//           -o bench-opt refcount-opt-bench.cpp
//
// Run both and compare.
//
//===----------------------------------------------------------------------===//

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>

// Prevent the compiler from optimizing away the result.
template <typename T>
__attribute__((noinline)) void doNotOptimize(T &val) {
  asm volatile("" : "+r,m"(val) : : "memory");
}

static constexpr int kIterations = 10'000'000;

//===----------------------------------------------------------------------===//
// 1. std::shared_ptr pass-by-value
//===----------------------------------------------------------------------===//
struct Widget {
  int value = 0;
};

__attribute__((noinline)) void processSharedPtr(std::shared_ptr<Widget> ptr) {
  ptr->value++;
}

void benchSharedPtr() {
  auto ptr = std::make_shared<Widget>();
  auto start = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < kIterations; ++i)
    processSharedPtr(ptr);
  auto end = std::chrono::high_resolution_clock::now();
  auto ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
  printf("shared_ptr pass-by-value:       %ld ns (%ld ns/iter)\n", ns,
         ns / kIterations);
}

//===----------------------------------------------------------------------===//
// 2. IntrusiveRefCntPtr pass-by-value (LLVM-style)
//===----------------------------------------------------------------------===//
class ThreadSafeRefCountedBase {
  mutable std::atomic<int> RefCount{0};

public:
  void Retain() const { RefCount.fetch_add(1, std::memory_order_relaxed); }
  void Release() const {
    if (RefCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
      delete this;
  }

protected:
  virtual ~ThreadSafeRefCountedBase() = default;
};

template <typename T>
class IntrusiveRefCntPtr {
  T *Obj = nullptr;

public:
  IntrusiveRefCntPtr() = default;
  IntrusiveRefCntPtr(T *obj) : Obj(obj) {
    if (Obj)
      Obj->Retain();
  }
  IntrusiveRefCntPtr(const IntrusiveRefCntPtr &S) : Obj(S.Obj) {
    if (Obj)
      Obj->Retain();
  }
  IntrusiveRefCntPtr(IntrusiveRefCntPtr &&S) : Obj(S.Obj) { S.Obj = nullptr; }
  ~IntrusiveRefCntPtr() {
    if (Obj)
      Obj->Release();
  }
  IntrusiveRefCntPtr &operator=(IntrusiveRefCntPtr S) {
    T *tmp = S.Obj;
    S.Obj = Obj;
    Obj = tmp;
    return *this;
  }
  T &operator*() const { return *Obj; }
  T *operator->() const { return Obj; }
  T *get() const { return Obj; }
};

struct IntrusiveObj : ThreadSafeRefCountedBase {
  int value = 0;
};

__attribute__((noinline)) void
processIntrusive(IntrusiveRefCntPtr<IntrusiveObj> ptr) {
  ptr->value++;
}

void benchIntrusiveRefCntPtr() {
  IntrusiveRefCntPtr<IntrusiveObj> ptr(new IntrusiveObj());
  auto start = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < kIterations; ++i)
    processIntrusive(ptr);
  auto end = std::chrono::high_resolution_clock::now();
  auto ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
  printf("IntrusiveRefCntPtr pass-by-val: %ld ns (%ld ns/iter)\n", ns,
         ns / kIterations);
}

//===----------------------------------------------------------------------===//
// 3. scoped_refptr pass-by-value (Chromium-style)
//===----------------------------------------------------------------------===//
class RefCountedBase {
  mutable std::atomic<int> ref_count_{0};

public:
  void AddRef() const { ref_count_.fetch_add(1, std::memory_order_relaxed); }
  bool Release() const {
    if (ref_count_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      delete this;
      return true;
    }
    return false;
  }

protected:
  virtual ~RefCountedBase() = default;
};

template <class T>
class scoped_refptr {
  T *ptr_ = nullptr;

public:
  scoped_refptr() = default;
  scoped_refptr(T *p) : ptr_(p) {
    if (ptr_)
      ptr_->AddRef();
  }
  scoped_refptr(const scoped_refptr &r) : ptr_(r.ptr_) {
    if (ptr_)
      ptr_->AddRef();
  }
  scoped_refptr(scoped_refptr &&r) : ptr_(r.ptr_) { r.ptr_ = nullptr; }
  ~scoped_refptr() {
    if (ptr_)
      ptr_->Release();
  }
  scoped_refptr &operator=(const scoped_refptr &r) {
    if (ptr_ != r.ptr_) {
      if (ptr_)
        ptr_->Release();
      ptr_ = r.ptr_;
      if (ptr_)
        ptr_->AddRef();
    }
    return *this;
  }
  T &operator*() const { return *ptr_; }
  T *operator->() const { return ptr_; }
  T *get() const { return ptr_; }
};

struct ChromiumWidget : RefCountedBase {
  int value = 0;
};

__attribute__((noinline)) void
processScopedRefptr(scoped_refptr<ChromiumWidget> ptr) {
  ptr->value++;
}

void benchScopedRefptr() {
  scoped_refptr<ChromiumWidget> ptr(new ChromiumWidget());
  auto start = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < kIterations; ++i)
    processScopedRefptr(ptr);
  auto end = std::chrono::high_resolution_clock::now();
  auto ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
  printf("scoped_refptr pass-by-value:    %ld ns (%ld ns/iter)\n", ns,
         ns / kIterations);
}

//===----------------------------------------------------------------------===//
// 4. Multiple copies in scope (realistic pattern)
//===----------------------------------------------------------------------===//
__attribute__((noinline)) void
helperShared(std::shared_ptr<Widget> p) {
  p->value++;
}

__attribute__((noinline)) void
callerShared(std::shared_ptr<Widget> p) {
  helperShared(p);
  helperShared(p);
}

void benchMultipleCopies() {
  auto ptr = std::make_shared<Widget>();
  auto start = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < kIterations; ++i)
    callerShared(ptr);
  auto end = std::chrono::high_resolution_clock::now();
  auto ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
  printf("shared_ptr multi-copy chain:    %ld ns (%ld ns/iter)\n", ns,
         ns / kIterations);
}

//===----------------------------------------------------------------------===//
// 5. Raw pointer baseline (ceiling — no refcounting overhead)
//===----------------------------------------------------------------------===//
__attribute__((noinline)) void processRawPtr(Widget *ptr) { ptr->value++; }

void benchRawPointer() {
  Widget w;
  auto start = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < kIterations; ++i)
    processRawPtr(&w);
  auto end = std::chrono::high_resolution_clock::now();
  auto ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
  printf("raw pointer baseline:           %ld ns (%ld ns/iter)\n", ns,
         ns / kIterations);
}

//===----------------------------------------------------------------------===//
// 6. RefPtr pass-by-value (Mozilla/WebKit-style)
//===----------------------------------------------------------------------===//
template <class T>
class RefPtr {
  T *ptr_ = nullptr;

public:
  RefPtr() = default;
  RefPtr(T *p) : ptr_(p) {
    if (ptr_)
      ptr_->AddRef();
  }
  RefPtr(const RefPtr &r) : ptr_(r.ptr_) {
    if (ptr_)
      ptr_->AddRef();
  }
  RefPtr(RefPtr &&r) : ptr_(r.ptr_) { r.ptr_ = nullptr; }
  ~RefPtr() {
    if (ptr_)
      ptr_->Release();
  }
  RefPtr &operator=(const RefPtr &r) {
    if (ptr_ != r.ptr_) {
      if (ptr_)
        ptr_->Release();
      ptr_ = r.ptr_;
      if (ptr_)
        ptr_->AddRef();
    }
    return *this;
  }
  T &operator*() const { return *ptr_; }
  T *operator->() const { return ptr_; }
  T *get() const { return ptr_; }
};

struct MozWidget : RefCountedBase {
  int value = 0;
};

__attribute__((noinline)) void processRefPtr(RefPtr<MozWidget> ptr) {
  ptr->value++;
}

void benchRefPtr() {
  RefPtr<MozWidget> ptr(new MozWidget());
  auto start = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < kIterations; ++i)
    processRefPtr(ptr);
  auto end = std::chrono::high_resolution_clock::now();
  auto ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
  printf("RefPtr pass-by-value:           %ld ns (%ld ns/iter)\n", ns,
         ns / kIterations);
}

//===----------------------------------------------------------------------===//
// 7. Multi-caller scenario (Phase 2 cross-function cloning)
//===----------------------------------------------------------------------===//

// processWidget is called from both optimizable and non-optimizable contexts.
// With -fclangir-refcount-opt-xfunc-clone, the function is cloned into a
// "guaranteed" variant, and optimizable call sites are redirected.
__attribute__((noinline))
int processWidget(std::shared_ptr<Widget> w) { return w->value; }

void optimizable_caller(const std::shared_ptr<Widget> &w) {
  auto copy = w;
  processWidget(copy); // can optimize: w alive past call
}

void non_optimizable_caller_bench() {
  processWidget(std::make_shared<Widget>()); // temporary
}

void benchMultiCallerClone() {
  auto ptr = std::make_shared<Widget>();
  auto start = std::chrono::high_resolution_clock::now();
  for (int i = 0; i < kIterations; ++i)
    optimizable_caller(ptr);
  auto end = std::chrono::high_resolution_clock::now();
  auto ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
  printf("multi-caller clone (opt path):  %ld ns (%ld ns/iter)\n", ns,
         ns / kIterations);
}

//===----------------------------------------------------------------------===//
// Main
//===----------------------------------------------------------------------===//
int main() {
  printf("=== refcount-opt microbenchmarks (%d iterations) ===\n", kIterations);
  printf("---------------------------------------------------\n");
  benchRawPointer();
  printf("---------------------------------------------------\n");
  benchSharedPtr();
  benchIntrusiveRefCntPtr();
  benchScopedRefptr();
  benchRefPtr();
  printf("---------------------------------------------------\n");
  benchMultipleCopies();
  printf("---------------------------------------------------\n");
  benchMultiCallerClone();
  printf("---------------------------------------------------\n");
  return 0;
}

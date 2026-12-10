// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-vector-reserve-opt -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-vector-reserve-opt -emit-llvm %s -o - | FileCheck --check-prefix=NOGROUP %s
//
// The `.nocapcheck` clone must NOT inherit the original's COMDAT membership.
//
// `comdat` is an inherent attribute of `cir.func`, so `clone()` copies it, and
// the lowering keys the group on the clone's own symbol name. That gave every
// TU a group signed `<mangled>.nocapcheck` holding a LOCAL symbol, and lld
// deduplicates groups by signature alone: one TU's group wins, every other TU's
// copy is discarded, and their local call relocations point into a discarded
// section --
//
//   ld.lld: error: relocation refers to a discarded section:
//     .text._ZNSt6__ndk16vectorIjNS_9allocatorIjEEE9push_backERKj.nocapcheck
//
// -- which is what one app's link hit. A
// local symbol cannot be redirected to the prevailing copy, so it is a hard
// error; and the dedup would be wrong regardless, because the clone is
// specialized to a caller-side fact that holds in one TU and not the next.
//
// This is the only LLVM-level test for this pass -- the rest stop at CIR, which
// is why the linkage/comdat of the clone went uncovered.

namespace std {

template <typename T>
class vector {
  T *begin_;
  T *end_;
  T *cap_;

public:
  vector() : begin_(nullptr), end_(nullptr), cap_(nullptr) {}
  ~vector();

  unsigned size() const { return (unsigned)(end_ - begin_); }
  void reserve(unsigned n);

  T *__push_back_slow_path(const T &v);

  void __emplace_back_assume_capacity(const T &v) { *end_ = v; }

  void push_back(const T &v) {
    if (end_ != cap_) {
      __emplace_back_assume_capacity(v);
      ++end_;
    } else {
      end_ = __push_back_slow_path(v);
    }
  }
};

} // namespace std

void test_reserve_then_push() {
  std::vector<int> v;
  v.reserve(2);
  v.push_back(1);
  v.push_back(2);
}

// The clone is produced and is internal, and the original keeps its own comdat
// -- only the clone is changed.
// CHECK-DAG: define internal {{.*}}@_ZNSt6vectorIiE9push_backERKi.nocapcheck
// CHECK-DAG: $_ZNSt6vectorIiE9push_backERKi = comdat any

// Neither the clone's definition nor a comdat selector for it carries a group.
// NOGROUP-NOT: nocapcheck{{.*}} comdat
// NOGROUP-NOT: nocapcheck = comdat

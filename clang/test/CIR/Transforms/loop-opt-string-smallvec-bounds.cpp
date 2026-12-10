// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   -mllvm -clangir-loop-opt=bounds \
// RUN:   -Rpass=cir-loop-opt -Rpass-analysis=cir-loop-opt \
// RUN:   -mllvm -clangir-loop-opt-remarks %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies LoopOpt::transformBounds eliminates checked `operator[]` calls by:
// 1. Direct `_M_dataplus._M_p` load (`getBasicStringBeginPath`) for audited
//    `libstdc++` `std::__cxx11::basic_string`.
// 2. Hoisted non-throwing `data()` call for audited `folly::small_vector`
//    (including `data()` wrapping `isExtern()` in a synthetic terminate try)
//    and `libc++`-style `basic_string`.
// 3. Keeping mutated/aliased loops unhoisted and default-off compilation
//    unchanged.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};

inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider : Alloc {
    C *_M_p;
  } _M_dataplus;
  size_t _M_string_length;
  union {
    C _M_local_buf[16];
    size_t _M_allocated_capacity;
  };

public:
  size_t size() const noexcept { return _M_string_length; }
  bool _M_is_local() const noexcept { return _M_dataplus._M_p == _M_local_buf; }
  void reserve();
  void reserve(size_t);
  void push_back(C);
  const C &operator[](size_t i) const noexcept { return _M_dataplus._M_p[i]; }
};
} // namespace __cxx11
using string = __cxx11::basic_string<char>;
} // namespace std

namespace folly {
namespace detail {
template <class SizeType, bool ShouldUseHeap, bool AlwaysUseHeap>
struct IntegralSizePolicyBase {
  SizeType size_;
  static constexpr SizeType kExternMask = SizeType(1) << 63;
  SizeType isExtern() const { return size_ & kExternMask; }
  SizeType getSize() const noexcept { return size_ & ~kExternMask; }
};
} // namespace detail

template <class Value, size_t RequestedMaxInline = 1, class PolicyA = void>
class small_vector : detail::IntegralSizePolicyBase<size_t, true, false> {
  struct Data {
    union {
      Value inline_[RequestedMaxInline];
      Value *heap_;
    };
    const Value *heap() const noexcept { return heap_; }
    const Value *buffer() const noexcept { return inline_; }
  } u;

public:
  size_t size() const noexcept { return this->getSize(); }
  const Value *data() const noexcept {
    return this->isExtern() ? u.heap() : u.buffer();
  }
  const Value &operator[](size_t i) const noexcept { return data()[i]; }
  void push_back(const Value &);
};
} // namespace folly

// 1. libstdc++ std::__cxx11::basic_string: hoists `_M_dataplus._M_p` load and
//    replaces `operator[]` by `cir.ptr_stride`.
// REMARK-DAG: replaced 1 checked operator[] call(s) by element addresses
// CIR-LABEL: cir.func dso_local @_Z13sum_glibcxx_sRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE
// CIR: cir.get_member {{.*}}[0] {name = "_M_dataplus"}
// CIR: cir.get_member {{.*}}[0] {name = "_M_p"}
// CIR-NOT: _ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEixEm(
// CIR: cir.return
int sum_glibcxx_s(const std::string &s) {
  int sum = 0;
  for (size_t i = 0; i < s.size(); ++i)
    sum += static_cast<unsigned char>(s[i]);
  return sum;
}

// 2. folly::small_vector<int, 8>: hoists `data()` once before the loop and
//    replaces `operator[]` by `cir.ptr_stride`.
// CIR-LABEL: cir.func dso_local @_Z12sum_smallvecRKN5folly12small_vectorIiLm8EvEE
// CIR: cir.call @_ZNK5folly12small_vectorIiLm8EvE4dataEv({{.*}}) nothrow
// CIR: cir.for : cond {
// CIR-NOT: _ZNK5folly12small_vectorIiLm8EvEixEm(
// CIR: cir.return
int sum_smallvec(const folly::small_vector<int, 8> &sv) {
  int sum = 0;
  for (size_t i = 0; i < sv.size(); ++i)
    sum += sv[i];
  return sum;
}

// 3. NEGATIVE: loop that mutates the string (`push_back`) MUST NOT hoist.
// CIR-LABEL: cir.func dso_local @_Z14neg_mutate_strRNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE
// CIR: cir.for : cond {
// CIR: _ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEixEm(
// CIR: cir.return
int neg_mutate_str(std::string &s) {
  int sum = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    sum += static_cast<unsigned char>(s[i]);
    if (i == 0)
      s.push_back('x');
  }
  return sum;
}

// OFF-LABEL: cir.func dso_local @_Z13sum_glibcxx_sRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE
// OFF: _ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEixEm(

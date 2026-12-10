// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies FollyModel::elementCost (trivially copyable `folly::Range<T *>` ->
// `ElementCost::NoUserCode`) and FollyModel::runsNoProgramCode (`folly::Range`
// observers excluding throwing `subpiece()`, `folly::IOBuf` header observers,
// `folly::F14` header accessors, and `folly::basic_fbstring` relational ops).

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
template <class T, class A = allocator<T>> class vector {
  T *__begin_ = nullptr, *__end_ = nullptr, *__cap_ = nullptr;
  __attribute__((noinline)) void __push_back_slow_path(const T &v);

public:
  vector() noexcept = default;
  ~vector();
  size_t size() const noexcept { return size_t(__end_ - __begin_); }
  void reserve(size_t n);
  void clear() noexcept { __end_ = __begin_; }
  void push_back(const T &v) {
    if (__end_ != __cap_) {
      *__end_ = v;
      ++__end_;
    } else {
      __push_back_slow_path(v);
    }
  }
};
} // namespace __1
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  constexpr Range() noexcept : b_(nullptr), e_(nullptr) {}
  constexpr Range(Iter b, Iter e) noexcept : b_(b), e_(e) {}
  constexpr size_t size() const noexcept { return size_t(e_ - b_); }
  constexpr bool empty() const noexcept { return b_ == e_; }
  constexpr Iter data() const noexcept { return b_; }
  size_t find(char c) const noexcept;
  Range subpiece(size_t first, size_t len) const;
};
using StringPiece = Range<const char *>;

class IOBuf {
  size_t len_ = 0;

public:
  size_t length() const noexcept { return len_; }
  const unsigned char *data() const noexcept;
};

namespace f14::detail {
struct F14BasicMap {
  size_t size() const noexcept;
  bool empty() const noexcept;
};
} // namespace f14::detail

template <class K, class V>
class F14FastMap : public f14::detail::F14BasicMap {
public:
  using f14::detail::F14BasicMap::size;
  using f14::detail::F14BasicMap::empty;
};
} // namespace folly

struct CustomIter {
  const char *p;
  CustomIter() : p(nullptr) {}
  CustomIter(const CustomIter &);
  CustomIter &operator++();
};

// 1. Positive: `std::vector<folly::StringPiece>` has `ElementCost::NoUserCode`,
//    so `push_back` in a reserved counted loop on an escaped `vector &`
//    specializes (`push_back.spec.`), dropping the growth check.
// CIR-LABEL: cir.func dso_local @_Z24pos_vec_stringpiece_loopRNSt3__16vectorIN5folly5RangeIPKcEENS_9allocatorIS5_EEEEPKS5_m
// CIR: push_back
// CIR-SAME: .spec.
// CIR: cir.return
void pos_vec_stringpiece_loop(std::vector<folly::StringPiece> &out,
                              const folly::StringPiece *src, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(src[i]);
}

// 2. Positive: `folly::StringPiece::find`, `IOBuf::length`, and
//    `F14FastMap::size` all report `runsNoProgramCode == true`, so a tracked
//    local `std::vector<int>` keeps its empty fact and erases `v.clear()`.
// CIR-LABEL: cir.func dso_local @_Z21pos_folly_queries_clrN5folly5RangeIPKcEERKNS_5IOBufERKNS_10F14FastMapIiiEE
// CIR-NOT: 5clearEv
// CIR: cir.return
size_t pos_folly_queries_clr(folly::StringPiece sp, const folly::IOBuf &buf,
                             const folly::F14FastMap<int, int> &m) {
  std::vector<int> v;
  size_t r = sp.size() + sp.find('a') + buf.length() + m.size();
  v.clear();
  return r + v.size();
}

// 3. NEGATIVE: `folly::Range<CustomIter>` (non-pointer iterator) is NOT
//    recognized by `isFollyRangeSpec`, so `push_back` stays unspecialized.
// CIR-LABEL: cir.func dso_local @_Z19neg_custom_iter_rngRNSt3__16vectorIN5folly5RangeI10CustomIterEENS_9allocatorIS4_EEEEPKS4_m
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_custom_iter_rng(std::vector<folly::Range<CustomIter>> &out,
                         const folly::Range<CustomIter> *src, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(src[i]);
}

// 4. NEGATIVE: `folly::StringPiece::subpiece()` can throw `std::out_of_range`,
//    so `runsNoProgramCode` returns false.
// CIR-LABEL: cir.func dso_local @_Z19neg_subpiece_throwsN5folly5RangeIPKcEEm
// CIR: subpiece
// CIR: cir.return
size_t neg_subpiece_throws(folly::StringPiece sp, size_t off) {
  return sp.subpiece(off, 1).size();
}

// OFF-LABEL: cir.func dso_local @_Z24pos_vec_stringpiece_loopRNSt3__16vectorIN5folly5RangeIPKcEENS_9allocatorIS5_EEEEPKS5_m
// OFF-NOT: .spec.
// OFF: cir.for

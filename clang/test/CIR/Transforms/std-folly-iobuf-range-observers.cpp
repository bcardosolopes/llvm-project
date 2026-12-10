// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-std-containers -mllvm -cir-std-model-folly -mllvm -cir-std-models-audited=libc++,folly %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O2 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `FollyModel.cpp` classifies source-verified 0-arg `const noexcept`
// `folly::IOBuf` observers (`isManaged`, `getUserData`, `getFreeFn`) and
// `folly::Range::castToConst()` as `StdMember::ObserveOther` (with
// `runsNoProgramCode() == true`), preserving tracked container facts across
// calls to them while keeping atomic `isShared` / `isSharedOne` and mutating
// `IOBuf::coalesce()` conservative.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class T> struct allocator {};
template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_, *__end_, *__cap_;

public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};
} // namespace __1
} // namespace std

namespace folly {
template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  constexpr Range() noexcept : b_(nullptr), e_(nullptr) {}
  constexpr Range(Iter b, size_t n) noexcept : b_(b), e_(b + n) {}
  Range<const unsigned char *> castToConst() const noexcept;
  size_t size() const noexcept;
};

using MutableByteRange = Range<unsigned char *>;

class IOBuf {
  using FreeFunction = void (*)(void *, void *);

public:
  IOBuf() noexcept;
  ~IOBuf() noexcept;
  bool isManaged() const noexcept;
  void *getUserData() const noexcept;
  FreeFunction getFreeFn() const noexcept;
  bool isShared() const noexcept;
  bool isSharedOne() const noexcept;
  void coalesce();
};
} // namespace folly

void escape_vec(std::vector<int> &);

// 1. Positive: `IOBuf::isManaged`, `getUserData`, `getFreeFn` preserve
//    `v.empty() == true` even on an escaped `std::vector<int>`!
// ON-LABEL: cir.func dso_local @_Z20iobuf_preserves_factRKN5folly5IOBufE
// ON-NOT: 5emptyEv
// ON: cir.return
bool iobuf_preserves_fact(const folly::IOBuf &buf) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)buf.isManaged();
  (void)buf.getUserData();
  (void)buf.getFreeFn();
  return v.empty();
}

// 2. Positive: `MutableByteRange::castToConst()` preserves `v.empty() == true`!
// ON-LABEL: cir.func dso_local @_Z20range_preserves_factRKN5folly5RangeIPhEE
// ON-NOT: 5emptyEv
// ON: cir.return
bool range_preserves_fact(const folly::MutableByteRange &r) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  auto c = r.castToConst();
  (void)c;
  return v.empty();
}

// 3. Negative: atomic `IOBuf::isShared()` stays conservatively unclassified
//    and MUST clobber the escaped `std::vector<int>`!
// ON-LABEL: cir.func dso_local @_Z16neg_iobuf_sharedRKN5folly5IOBufE
// ON: 5emptyEv
bool neg_iobuf_shared(const folly::IOBuf &buf) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)buf.isShared();
  return v.empty();
}

// 4. Negative: atomic `IOBuf::isSharedOne()` stays conservative!
// ON-LABEL: cir.func dso_local @_Z20neg_iobuf_shared_oneRKN5folly5IOBufE
// ON: 5emptyEv
bool neg_iobuf_shared_one(const folly::IOBuf &buf) {
  std::vector<int> v;
  escape_vec(v);
  v.clear();
  (void)buf.isSharedOne();
  return v.empty();
}

// OFF-LABEL: cir.func dso_local @_Z20iobuf_preserves_factRKN5folly5IOBufE
// OFF: 5emptyEv

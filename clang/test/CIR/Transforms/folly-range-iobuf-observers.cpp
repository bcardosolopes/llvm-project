// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly \
// RUN:   -mllvm -cir-std-containers-stats %s -o %t.cir 2>%t.stats
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=STATS --input-file=%t.stats
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-stats %s -o %t.off.cir 2>%t.off.stats
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.stats

// Verifies FollyModel classification of folly::Range (scalar-element start()
// and const search/prefix/suffix/compare/subpiece observers) and folly::IOBuf
// single-node const header observers, while rejecting non-scalar element
// Ranges, custom-comparator overloads, and atomic/chain-walking IOBuf methods.

using size_t = __SIZE_TYPE__;
using uint8_t = unsigned char;

namespace folly {

template <class Iter> class Range {
  Iter b_;
  Iter e_;

public:
  using size_type = size_t;
  using value_type = decltype(*Iter{});

  constexpr Range() noexcept : b_(nullptr), e_(nullptr) {}
  constexpr Range(Iter b, Iter e) noexcept : b_(b), e_(e) {}
  constexpr Range(Iter b, size_t n) noexcept : b_(b), e_(b + n) {}

  Iter begin() const noexcept { return b_; }
  Iter start() const noexcept { return b_; }
  Iter end() const noexcept { return e_; }
  size_t size() const noexcept { return static_cast<size_t>(e_ - b_); }
  bool empty() const noexcept { return b_ == e_; }

  Range subpiece(size_t first, size_t len) const {
    return Range(b_ + first, len);
  }
  int compare(const Range &o) const;
  bool startsWith(const Range &o) const;
  bool endsWith(const Range &o) const;
  bool starts_with(const Range &o) const noexcept;
  bool ends_with(const Range &o) const noexcept;
  bool contains(const Range &o) const;
  size_t find(const Range &o) const;
  size_t rfind(char c) const;
  size_t find_first_of(const Range &o) const;
  template <class Comp> bool startsWith(const Range &o, Comp &&eq) const {
    return eq(*b_, *o.b_);
  }
};

using StringPiece = Range<const char *>;

class IOBuf {
  size_t length_ = 0;
  uint8_t *data_ = nullptr;
  size_t capacity_ = 0;
  uint8_t *buf_ = nullptr;
  IOBuf *next_ = this;
  IOBuf *prev_ = this;
  void *sharedInfo_ = nullptr;

public:
  IOBuf() noexcept = default;
  ~IOBuf() noexcept;

  size_t length() const noexcept { return length_; }
  size_t capacity() const noexcept { return capacity_; }
  const uint8_t *data() const noexcept { return data_; }
  const uint8_t *tail() const noexcept { return data_ + length_; }
  size_t headroom() const noexcept { return static_cast<size_t>(data_ - buf_); }
  size_t tailroom() const noexcept {
    return static_cast<size_t>((buf_ + capacity_) - (data_ + length_));
  }
  const uint8_t *buffer() const noexcept { return buf_; }
  const uint8_t *bufferEnd() const noexcept { return buf_ + capacity_; }
  const IOBuf *next() const noexcept { return next_; }
  const IOBuf *prev() const noexcept { return prev_; }
  bool isChained() const noexcept { return next_ != this; }
  bool isManagedOne() const noexcept { return sharedInfo_ != nullptr; }
  bool isShared() const noexcept;
  bool isSharedOne() const noexcept;
  bool empty() const noexcept;
};

} // namespace folly

struct UserElem {
  int v;
};

struct EvilComp {
  folly::IOBuf *buf;
  bool operator()(char a, char b) const;
};

// 1. Scalar folly::StringPiece observers raise as Begin / ObserveOther.
int test_string_piece(folly::StringPiece sp, folly::StringPiece pat) {
  int r = 0;
  r += *sp.start();
  r += sp.subpiece(0, 2).compare(pat);
  r += sp.startsWith(pat) ? 1 : 0;
  r += sp.endsWith(pat) ? 2 : 0;
  r += sp.starts_with(pat) ? 4 : 0;
  r += sp.ends_with(pat) ? 8 : 0;
  r += sp.contains(pat) ? 16 : 0;
  r += static_cast<int>(sp.find(pat));
  r += static_cast<int>(sp.rfind('a'));
  r += static_cast<int>(sp.find_first_of(pat));
  return r;
}

// 2. NEGATIVE: custom comparator on StringPiece::startsWith and non-scalar
//    Range<const UserElem *> observers MUST stay MutateOther.
int neg_range_custom(folly::StringPiece sp, folly::StringPiece pat,
                     folly::Range<const UserElem *> ur,
                     folly::Range<const UserElem *> up, folly::IOBuf *b) {
  int r = sp.startsWith(pat, EvilComp{b}) ? 1 : 0;
  r += ur.startsWith(up) ? 2 : 0;
  r += ur.compare(up);
  return r;
}


enum UnscopedRangeEnum { URE_A = 0, URE_B = 1 };
bool operator==(UnscopedRangeEnum a, UnscopedRangeEnum b);

// 2b. NEGATIVE (8211398f): unscoped enum `Range<const UnscopedRangeEnum *>`
//     `find`/`contains` can invoke user `operator==` via ADL (`isArithmeticType()`
//     is true for unscoped enums) -> MUST stay MutateOther!
size_t neg_range_unscoped_enum(folly::Range<const UnscopedRangeEnum *> r,
                               folly::Range<const UnscopedRangeEnum *> p) {
  return r.find(p) + (r.contains(p) ? 1 : 0);
}

// 3. IOBuf single-node const header observers raise as ObserveOther (9/9) and
//    receive write-free summaries, while isShared/isSharedOne/empty stay
//    MutateOther (3/3).
size_t test_iobuf_pure() {
  folly::IOBuf b;
  size_t s = b.headroom() + b.tailroom();
  s += (b.tail() == b.data()) ? 1 : 0;
  s += (b.buffer() == b.bufferEnd()) ? 2 : 0;
  s += (b.next() == b.prev()) ? 4 : 0;
  s += b.isChained() ? 8 : 0;
  s += b.isManagedOne() ? 16 : 0;
  return s + b.length() + b.capacity();
}

// 4. NEGATIVE: IOBuf::isShared / isSharedOne / empty stay MutateOther.
bool neg_iobuf_atomic(const folly::IOBuf &b) {
  return b.isShared() || b.isSharedOne() || b.empty();
}

// CIR-LABEL: cir.func dso_local @_Z17test_string_pieceN5folly5RangeIPKcEES3_
// CIR: cir.return
// STATS: "raised.folly.iobuf.mutate_other":3
// STATS: "raised.folly.iobuf.observe_other":9
// STATS: "raised.folly.range.begin":1
// STATS: "raised.folly.range.compare_view":1
// STATS: "raised.folly.range.ctor_cstr_len":2
// STATS: "raised.folly.range.mutate_other":5
// STATS: "raised.folly.range.observe_other":9
// OFF-NOT: folly.iobuf
// OFF-NOT: folly.range

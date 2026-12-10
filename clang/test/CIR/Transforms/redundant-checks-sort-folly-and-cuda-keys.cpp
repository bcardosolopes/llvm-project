// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `-cir-libcxx-redundant-checks` elides libc++'s hardened sort
// strict-weak-ordering guard when sorting by `folly::StringPiece`,
// `folly::fbstring`, `folly::Range<const int *>`, `cuda::std::string_view`,
// `cuda::std::pair`, and `cuda::std::tie`, while keeping traps for
// `folly::Range<const double *>` (NaN), custom `char_traits`, and non-folly /
// custom `operator<`.

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(cond, msg)                         \
  ((cond) ? (void)0 : __builtin_verbose_trap("sort", msg))

namespace std {
inline namespace __1 {
using size_t = __SIZE_TYPE__;
template <class T> struct char_traits {};
template <> struct char_traits<char> {};
template <class T> struct allocator {};
template <class C, class Tr = char_traits<C>> class basic_string_view {
  const C *p_;
  size_t n_;

public:
  friend bool operator<(basic_string_view, basic_string_view);
};
template <class... Ts> struct tuple {
  template <class... Us> friend bool operator<(const tuple &, const tuple &);
};
template <class... Ts> tuple<const Ts &...> tie(const Ts &...);

template <class RandIt, class Comp>
__attribute__((noinline)) void __introsort(RandIt first, RandIt last,
                                           Comp __comp) {
  while (first < last && __comp(*first, *last)) {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        first < last,
        "does your comparator satisfy the strict-weak ordering requirement");
    ++first;
  }
}
} // namespace __1
} // namespace std

namespace cuda {
namespace std {
inline namespace __4 {
template <class T> struct char_traits {};
template <> struct char_traits<char> {};
template <class C, class Tr = char_traits<C>> class basic_string_view {
  const C *p_;
  ::std::size_t n_;

public:
  friend bool operator<(basic_string_view, basic_string_view);
};
using string_view = basic_string_view<char>;
template <class A, class B> struct pair {
  A first;
  B second;
  friend bool operator<(const pair &, const pair &);
};
template <class... Ts> struct tuple {
  template <class... Us> friend bool operator<(const tuple &, const tuple &);
};
template <class... Ts> tuple<const Ts &...> tie(const Ts &...);
} // namespace __4
} // namespace std
} // namespace cuda

namespace folly {
template <class Iter> class Range {
  Iter b_, e_;

public:
  friend bool operator<(const Range &, const Range &);
};
using StringPiece = Range<const char *>;

template <class E> class fbstring_core {};
template <class E, class Tr = std::char_traits<E>,
          class Alloc = std::allocator<E>, class Storage = fbstring_core<E>>
class basic_fbstring {
  E *p_;

public:
  friend bool operator<(const basic_fbstring &, const basic_fbstring &);
};
using fbstring = basic_fbstring<char>;

struct CustomKey {
  int v;
};
bool operator<(const CustomKey &, const CustomKey &);
} // namespace folly

struct BadTraits {};
struct EvilStorage {};

struct RowSP { folly::StringPiece k; };
struct RowFB { folly::fbstring k; int id; };
struct RowIntR { folly::Range<const int *> k; };
struct RowCudaSV { cuda::std::string_view k; };
struct RowCudaTie { int a; int b; };
struct RowDblR { folly::Range<const double *> k; };
struct RowBadTr { folly::basic_fbstring<char, BadTraits> k; };
struct RowEvilStor {
  folly::basic_fbstring<char, std::char_traits<char>, std::allocator<char>,
                        EvilStorage>
      k;
};
struct RowIntTraits {
  std::basic_string_view<int, std::char_traits<int>> k;
};
struct RowCustom { folly::CustomKey k; };

// 1-5. Positives: traps elided!
// ON-LABEL: cir.func {{.*}}__introsort{{.*}}5RowSP
// ON-NOT: cir.call_llvm_intrinsic "trap"
// ON: cir.return
void sort_sp(RowSP *a, RowSP *b) {
  std::__introsort(a, b, [](const RowSP &x, const RowSP &y) {
    return x.k < y.k;
  });
}

// ON-LABEL: cir.func {{.*}}__introsort{{.*}}5RowFB
// ON-NOT: cir.call_llvm_intrinsic "trap"
// ON: cir.return
void sort_fb_tie(RowFB *a, RowFB *b) {
  std::__introsort(a, b, [](const RowFB &x, const RowFB &y) {
    return std::tie(x.k, x.id) < std::tie(y.k, y.id);
  });
}

// ON-LABEL: cir.func {{.*}}__introsort{{.*}}7RowIntR
// ON-NOT: cir.call_llvm_intrinsic "trap"
// ON: cir.return
void sort_int_range(RowIntR *a, RowIntR *b) {
  std::__introsort(a, b, [](const RowIntR &x, const RowIntR &y) {
    return x.k < y.k;
  });
}

// ON-LABEL: cir.func {{.*}}__introsort{{.*}}9RowCudaSV
// ON-NOT: cir.call_llvm_intrinsic "trap"
// ON: cir.return
void sort_cuda_sv(RowCudaSV *a, RowCudaSV *b) {
  std::__introsort(a, b, [](const RowCudaSV &x, const RowCudaSV &y) {
    return x.k < y.k;
  });
}

// ON-LABEL: cir.func {{.*}}__introsort{{.*}}10RowCudaTie
// ON-NOT: cir.call_llvm_intrinsic "trap"
// ON: cir.return
void sort_cuda_tie(RowCudaTie *a, RowCudaTie *b) {
  std::__introsort(a, b, [](const RowCudaTie &x, const RowCudaTie &y) {
    return cuda::std::tie(x.a, x.b) < cuda::std::tie(y.a, y.b);
  });
}

// 6-8. Negatives: traps MUST stay!
// ON-LABEL: cir.func {{.*}}__introsort{{.*}}7RowDblR
// ON: cir.call_llvm_intrinsic "trap"
void sort_dbl_range_neg(RowDblR *a, RowDblR *b) {
  std::__introsort(a, b, [](const RowDblR &x, const RowDblR &y) {
    return x.k < y.k;
  });
}

// ON-LABEL: cir.func {{.*}}__introsort{{.*}}8RowBadTr
// ON: cir.call_llvm_intrinsic "trap"
void sort_bad_traits_neg(RowBadTr *a, RowBadTr *b) {
  std::__introsort(a, b, [](const RowBadTr &x, const RowBadTr &y) {
    return x.k < y.k;
  });
}

// ON-LABEL: cir.func {{.*}}__introsort{{.*}}11RowEvilStor
// ON: cir.call_llvm_intrinsic "trap"
void sort_evil_storage_neg(RowEvilStor *a, RowEvilStor *b) {
  std::__introsort(a, b, [](const RowEvilStor &x, const RowEvilStor &y) {
    return x.k < y.k;
  });
}

// ON-LABEL: cir.func {{.*}}__introsort{{.*}}12RowIntTraits
// ON: cir.call_llvm_intrinsic "trap"
void sort_int_traits_neg(RowIntTraits *a, RowIntTraits *b) {
  std::__introsort(a, b, [](const RowIntTraits &x, const RowIntTraits &y) {
    return x.k < y.k;
  });
}

// ON-LABEL: cir.func {{.*}}__introsort{{.*}}9RowCustom
// ON: cir.call_llvm_intrinsic "trap"
void sort_custom_neg(RowCustom *a, RowCustom *b) {
  std::__introsort(a, b, [](const RowCustom &x, const RowCustom &y) {
    return x.k < y.k;
  });
}

// OFF: cir.call_llvm_intrinsic "trap"

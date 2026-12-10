// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `FollyModel` classifies `folly::basic_fbstring<char>` const search
// (`find`, `rfind`, `find_first_of`, `find_last_of`, `find_first_not_of`,
// `find_last_not_of`) and `compare` overloads without wiping `ContainerDataFlow`
// facts, enabling `StdContainerOpt` folding while keeping runtime-pointer
// `compare(p)` / `find(p)` and throwing `compare(pos, n, ...)` intact.

using size_t = __SIZE_TYPE__;

namespace std {
template <class C> struct char_traits {};
template <class T> struct allocator {};
} // namespace std

namespace folly {
template <class Char> class fbstring_core {
  char data_[24];
};
template <class E, class T = std::char_traits<E>, class A = std::allocator<E>,
          class Storage = fbstring_core<E>>
class basic_fbstring {
  Storage store_;

public:
  using size_type = size_t;
  static constexpr size_type npos = static_cast<size_type>(-1);
  basic_fbstring() noexcept;
  basic_fbstring(const E *s);
  ~basic_fbstring();
  size_type size() const noexcept;
  size_type find(const basic_fbstring &s, size_type pos = 0) const;
  size_type find(const E *s, size_type pos, size_type n) const;
  size_type find(const E *s, size_type pos = 0) const;
  size_type find(E c, size_type pos = 0) const;
  size_type rfind(E c, size_type pos = npos) const;
  size_type find_first_of(const E *s, size_type pos = 0) const;
  size_type find_last_not_of(E c, size_type pos = npos) const;
  int compare(const basic_fbstring &str) const;
  int compare(const E *s) const;
  int compare(size_type pos1, size_type n1, const E *s) const;
};
using fbstring = basic_fbstring<char>;
} // namespace folly

// 1. Search and compare calls fold on known `folly::fbstring` contents AND
//    preserve `size()` afterwards (previously wiped by `MutateOther`)!
// CIR-LABEL: cir.func dso_local @_Z25pos_fbstring_search_foldsv
// CIR-NOT: 4findE
// CIR-NOT: 5rfindE
// CIR-NOT: 13find_first_ofE
// CIR-NOT: 16find_last_not_ofE
// CIR-NOT: 7compareE
// CIR-NOT: 4sizeEv
// CIR: cir.const #cir.int<2> : !u64i
// CIR: cir.const #cir.int<3> : !u64i
// CIR: cir.const #cir.int<1> : !u64i
// CIR: cir.const #cir.int<4> : !u64i
// CIR: cir.const #cir.int<5> : !u64i
// CIR: cir.return
size_t pos_fbstring_search_folds() {
  folly::fbstring s("hello");
  folly::fbstring needle("ll");
  size_t a = s.find(needle);        // 2
  size_t b = s.rfind('l');          // 3
  size_t c = s.find_first_of("oe"); // 1
  size_t d = s.find_last_not_of('x'); // 4
  int eq = (s.compare("hello") == 0) + (s.compare(needle) > 0);
  return a + b + c + d + static_cast<size_t>(eq) + s.size(); // 5
}

// 2. NEGATIVES: runtime pointer `find(p)` / `compare(p)` (may be null ->
//    throws `std::logic_error`) and `compare(99, 1, "x")` (`out_of_range`)
//    stay as calls, while `size()` after them still folds to 5!
// CIR-LABEL: cir.func dso_local @_Z23neg_fbstring_null_throwPKc
// CIR: 4findEPKcm
// CIR: 7compareEPKc
// CIR: 7compareEmmPKc
// CIR-NOT: 4sizeEv
// CIR: cir.const #cir.int<5> : !u64i
// CIR: cir.return
size_t neg_fbstring_null_throw(const char *p) {
  folly::fbstring s("hello");
  size_t r1 = s.find(p);
  int c1 = s.compare(p);
  int c2 = s.compare(99, 1, "x");
  return r1 + static_cast<size_t>(c1 + c2) + s.size();
}

// OFF-LABEL: cir.func dso_local @_Z25pos_fbstring_search_foldsv
// OFF: 4findE
// OFF: 7compareE
// OFF: 4sizeEv

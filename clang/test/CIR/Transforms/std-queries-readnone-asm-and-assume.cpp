// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %s -o %t.on.cir
// RUN: FileCheck --input-file=%t.on.cir --check-prefix=ON %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir --check-prefix=OFF %s
//
// Verifies `StdQueries` models pure non-volatile scalar `cir.asm` carrying
// `cir.asm_readnone` and `cir.assume_aligned` / `cir.assume_sep_storage` /
// `cir.assume_dereferenceable` as non-synchronizing and write-free in both
// `isWriteFreeFunction` and `isReadOnlyNoCaptureOperand`, while keeping
// volatile asm, memory-clobbering asm, pointer-operand asm, and stores
// through an assumed-aligned pointer conservative.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct __long {
    size_t __cap_, __size_;
    C *__data_;
  };
  struct __short {
    unsigned char __size_;
    C __data_[23];
  };
  union {
    __long __l;
    __short __s;
  };

public:
  basic_string() noexcept;
  basic_string(const C *s);
  basic_string &operator=(const C *s);
  ~basic_string();
  const C *data() const noexcept;
  C *data() noexcept;
  size_t size() const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

extern void escape(const std::string &);

// Pure non-volatile scalar inline asm (`cir.asm_readnone`): write-free.
static unsigned long bsr_pure_asm(unsigned long x) {
  unsigned long out;
  __asm__("bsrq %1, %0" : "=r"(out) : "r"(x));
  return out;
}

// Read-only helper using `__builtin_assume_aligned` + pure scalar asm.
static unsigned long hash_with_pure_asm(const std::string &s) {
  const char *p =
      static_cast<const char *>(__builtin_assume_aligned(s.data(), 1));
  unsigned long x = static_cast<unsigned long>(static_cast<unsigned char>(p[0]));
  unsigned long out;
  __asm__("bsrq %1, %0" : "=r"(out) : "r"(x));
  return out;
}

// Negative 1: volatile inline asm (`side_effects`) must NOT be write-free.
static unsigned long bsr_volatile_asm(unsigned long x) {
  unsigned long out;
  __asm__ volatile("bsrq %1, %0" : "=r"(out) : "r"(x));
  return out;
}

// Negative 2: memory-clobbering inline asm (no `cir.asm_readnone`) must NOT
// be write-free.
static unsigned long bsr_mem_clobber_asm(unsigned long x) {
  unsigned long out;
  __asm__("bsrq %1, %0" : "=r"(out) : "r"(x) : "memory");
  return out;
}

// Negative 3: pointer-operand inline asm (`+r`(ptr)) must NOT be write-free.
static const char *asm_with_ptr_operand(const std::string &s) {
  const char *p = s.data();
  __asm__("" : "+r"(p));
  return p;
}

// Negative 4: writing through `__builtin_assume_aligned(s.data(), 1)` must
// STILL invalidate read-only tracking on `s`!
static void mutate_through_assume_aligned(std::string &s) {
  char *p = static_cast<char *>(__builtin_assume_aligned(s.data(), 1));
  p[0] = 'Z';
}

// 1. Positive (`isWriteFreeFunction` + `synchronizes`): escaped `s.size()`
//    folds to 5 across `bsr_pure_asm(x)`.
// ON-LABEL: cir.func dso_local @_Z27fold_escaped_after_pure_asmm(
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<5> : !u64i
// ON: cir.return
// OFF-LABEL: cir.func dso_local @_Z27fold_escaped_after_pure_asmm(
// OFF: cir.call @_ZNKSt3__112basic_string
size_t fold_escaped_after_pure_asm(unsigned long x) {
  std::string s;
  escape(s);
  s = "hello";
  unsigned long r = bsr_pure_asm(x);
  return s.size() + r;
}

// 2. Positive (`isReadOnlyNoCaptureOperand`): unescaped `s.size()` folds to 5
//    across `hash_with_pure_asm(s)` (uses `__builtin_assume_aligned` + pure asm).
// ON-LABEL: cir.func dso_local @_Z28fold_readonly_after_pure_asmv()
// ON-NOT: 4sizeEv
// ON: cir.const #cir.int<5> : !u64i
// ON: cir.return
size_t fold_readonly_after_pure_asm() {
  std::string s("hello");
  unsigned long r = hash_with_pure_asm(s);
  return s.size() + r;
}

// 3. Negative: volatile asm invalidates escaped `s.size()`.
// ON-LABEL: cir.func dso_local @_Z23keep_after_volatile_asmm(
// ON: cir.call @_ZNKSt3__112basic_string
// ON: cir.return
size_t keep_after_volatile_asm(unsigned long x) {
  std::string s;
  escape(s);
  s = "hello";
  unsigned long r = bsr_volatile_asm(x);
  return s.size() + r;
}

// 4. Negative: memory-clobbering asm invalidates escaped `s.size()`.
// ON-LABEL: cir.func dso_local @_Z26keep_after_mem_clobber_asmm(
// ON: cir.call @_ZNKSt3__112basic_string
// ON: cir.return
size_t keep_after_mem_clobber_asm(unsigned long x) {
  std::string s;
  escape(s);
  s = "hello";
  unsigned long r = bsr_mem_clobber_asm(x);
  return s.size() + r;
}

// 5. Negative: pointer-operand asm invalidates unescaped `s.size()`.
// ON-LABEL: cir.func dso_local @_Z18keep_after_ptr_asmPPKc(
// ON: cir.call @_ZNKSt3__112basic_string
// ON: cir.return
size_t keep_after_ptr_asm(const char **out) {
  std::string s("hello");
  *out = asm_with_ptr_operand(s);
  return s.size();
}

// 6. Negative: writing through `__builtin_assume_aligned` invalidates `s`.
// ON-LABEL: cir.func dso_local @_Z25keep_after_aligned_mutatev()
// ON: cir.call @_ZNKSt3__112basic_string
// ON: cir.return
size_t keep_after_aligned_mutate() {
  std::string s("hello");
  mutate_through_assume_aligned(s);
  return s.size();
}

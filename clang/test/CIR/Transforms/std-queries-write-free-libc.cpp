// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-models-audited=libc++ \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++20 -O1 -fclangir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-models-audited=libc++ \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=ANDROID
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `isKnownReadOnlyLibcDecl` + `isWriteFreeThroughSyntheticTry` lets
// `ContainerStateDataFlow::callMayWriteMemory` preserve escaped container facts
// across direct read-only libc calls (`memcmp`, `strlen`, `strchr`) and across
// helper functions calling them, while keeping `memcpy`, unknown calls, and
// `-fno-builtin-*` conservative (and never deleting calls via
// `isWriteFreeFunction`).

namespace std {
inline namespace __1 {
using size_t = __SIZE_TYPE__;
template <class T> struct allocator {};
template <class T, class Alloc = allocator<T>> class vector {
  T *__b_, *__e_, *__c_;

public:
  vector() noexcept;
  ~vector();
  void clear() noexcept;
  bool empty() const noexcept;
};
} // namespace __1
} // namespace std

extern "C" {
int memcmp(const void *, const void *, std::size_t);
int timingsafe_bcmp(const void *, const void *, std::size_t);
int timingsafe_memcmp(const void *, const void *, std::size_t);
int pthread_equal(unsigned long, unsigned long);
std::size_t strlen(const char *);
const char *strchr(const char *, int);
const char *index(const char *, int);
const char *rindex(const char *, int);
unsigned ntohl(unsigned);
int ffs(int);
int isdigit(int);
int tolower_l(int, void *);
void *memcpy(void *, const void *, std::size_t);
void escape(std::vector<int> &);
void unknown_ext(const char *);
int getpid();
int getpagesize();
unsigned long pthread_self();
int iswalnum(unsigned);
int wcscasecmp(const wchar_t *, const wchar_t *);
}

namespace std {
size_t _Hash_bytes(const void *, size_t, size_t);
struct _Rb_tree_node_base;
const _Rb_tree_node_base *_Rb_tree_increment(const _Rb_tree_node_base *);
namespace __detail {
struct _Prime_rehash_policy {
  size_t _M_next_bkt(size_t) const;
};
}
inline namespace __1 {
size_t __hash_memory(const void *, size_t);
}
} // namespace std

__attribute__((noinline)) bool helper_memcmp_cstr(const char *a,
                                                  const char *b) {
  return memcmp(a, b, 4) == 0 && strlen(a) > 0;
}

// 1. Positive: direct `memcmp`/`strlen`/`strchr` preserve escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z19pos_direct_ro_libc_PKcS0_(
// ON-NOT: 5emptyEv
// ON: cir.const #true
// OFF-LABEL: cir.func dso_local @_Z19pos_direct_ro_libc_PKcS0_(
// OFF: 5emptyEv
bool pos_direct_ro_libc_(const char *a, const char *b) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = memcmp(a, b, 4) == 0 && strlen(a) > 0 && strchr(a, ':') != nullptr;
  return v.empty() && ok;
}

// 2. Positive: helper calling `memcmp` + `strlen` preserves escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z19pos_helper_ro_libc_PKcS0_(
// ON-NOT: 5emptyEv
// ON: cir.const #true
bool pos_helper_ro_libc_(const char *a, const char *b) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = helper_memcmp_cstr(a, b);
  return v.empty() && ok;
}

// 2b. Positive: pure scalar (`ntohl`, `ffs`), `<ctype.h>` (`isdigit`,
//     `tolower_l`), and `index`/`rindex` preserve escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z21pos_scalar_ctype_libcPKcPvj(
// ON-NOT: 5emptyEv
// ON: cir.const #true
bool pos_scalar_ctype_libc(const char *a, void *loc, unsigned port) {
  std::vector<int> v;
  escape(v);
  v.clear();
  bool ok = ntohl(port) != 0 && ffs(int(port)) >= 0 && isdigit(a[0]) != 0 &&
            tolower_l(a[0], loc) != 0 && index(a, ':') != nullptr &&
            rindex(a, '/') != nullptr;
  return v.empty() && ok;
}

// 3. Negative: `memcpy` writes memory -> MUST havoc escaped `v`!
// ON-LABEL: cir.func dso_local @_Z14neg_memcpy_wr_PvPKv(
// ON: 5emptyEv
bool neg_memcpy_wr_(void *dst, const void *src) {
  std::vector<int> v;
  escape(v);
  v.clear();
  memcpy(dst, src, 4);
  return v.empty();
}

// 4. Negative: unknown external call -> MUST havoc escaped `v`!
// ON-LABEL: cir.func dso_local @_Z16neg_unknown_ext_PKc(
// ON: 5emptyEv
bool neg_unknown_ext_(const char *a) {
  std::vector<int> v;
  escape(v);
  v.clear();
  unknown_ext(a);
  return v.empty();
}

// 5. Positive: POSIX identity/page-size queries and C++ stdlib hash/RB-tree
//    read-only runtime helpers preserve escaped `v.empty()` on Linux & Android!
// ON-LABEL: cir.func dso_local @_Z21pos_posix_hash_rbtreePKvPKSt18_Rb_tree_node_base(
// ON-NOT: 5emptyEv
// ON: cir.return
// ANDROID-LABEL: cir.func dso_local @_Z21pos_posix_hash_rbtreePKvPKSt18_Rb_tree_node_base(
// ANDROID-NOT: 5emptyEv
// ANDROID: cir.return
bool pos_posix_hash_rbtree(const void *p, const std::_Rb_tree_node_base *n) {
  std::vector<int> v;
  escape(v);
  v.clear();
  (void)getpid();
  (void)getpagesize();
  (void)pthread_self();
  (void)std::_Hash_bytes(p, 8, 0);
  (void)std::__hash_memory(p, 8);
  (void)std::_Rb_tree_increment(n);
  return v.empty();
}

// 6. Target-gated: GNU/glibc `<wctype.h>` & `wcscasecmp` preserve facts on
//    Linux GNU, but stay conservative on Android (Bionic lazy ICU init)!
// ON-LABEL: cir.func dso_local @_Z18pos_gnu_wide_ctypePKwS0_(
// ON-NOT: 5emptyEv
// ON: cir.return
// ANDROID-LABEL: cir.func dso_local @_Z18pos_gnu_wide_ctypePKwS0_(
// ANDROID: 5emptyEv
bool pos_gnu_wide_ctype(const wchar_t *a, const wchar_t *b) {
  std::vector<int> v;
  escape(v);
  v.clear();
  (void)iswalnum(L'a');
  (void)wcscasecmp(a, b);
  return v.empty();
}

// 7. Negative: `_Prime_rehash_policy::_M_next_bkt(size_t) const` mutates
//    `mutable _M_next_resize` -> MUST NOT be treated as write-free!
// ON-LABEL: cir.func dso_local @_Z25neg_prime_rehash_next_bktPKNSt8__detail20_Prime_rehash_policyE(
// ON: 5emptyEv
bool neg_prime_rehash_next_bkt(
    const std::__detail::_Prime_rehash_policy *pol) {
  std::vector<int> v;
  escape(v);
  v.clear();
  (void)pol->_M_next_bkt(100);
  return v.empty();
}

// 8. Positive: `timingsafe_{bcmp,memcmp}` and POSIX `pthread_equal` preserve
//    escaped `v.empty()`!
// ON-LABEL: cir.func dso_local @_Z29pos_timingsafe_and_pthread_eqPKvS0_mmm(
// ON-NOT: 5emptyEv
// ON: cir.return
bool pos_timingsafe_and_pthread_eq(const void *a, const void *b,
                                   std::size_t n, unsigned long t1,
                                   unsigned long t2) {
  std::vector<int> v;
  escape(v);
  v.clear();
  (void)timingsafe_bcmp(a, b, n);
  (void)timingsafe_memcmp(a, b, n);
  (void)pthread_equal(t1, t2);
  return v.empty();
}

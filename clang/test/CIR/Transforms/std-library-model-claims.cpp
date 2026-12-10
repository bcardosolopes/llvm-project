// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=ERASE
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-raise -mllvm -cir-std-keep-tags -I %S/Inputs %s \
// RUN:   -o %t.tags.cir
// RUN: FileCheck %s --check-prefix=TAGS --input-file=%t.tags.cir
// RUN: FileCheck %s --check-prefix=NOSOURCE --input-file=%t.tags.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 \
// RUN:   -fcxx-exceptions -fexceptions -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-raise -mllvm -cir-std-keep-tags \
// RUN:   -DCIR_TEST_SHORT_DRIFT -I %S/Inputs %s -o %t.drift.cir
// RUN: FileCheck %s --check-prefix=DRIFT --input-file=%t.drift.cir
// RUN: FileCheck %s --check-prefix=NOCAP --input-file=%t.drift.cir

// The libc++ model claims no more than libc++ does. Each case is a claim an
// audit found broader than the library code, or an assumption that must
// fail closed if libc++ changes it.

#include "std-containers.h"

// basic_string::erase(pos, n) throws out_of_range when pos > size(), and
// libc++ allocates the exception's message with ::operator new, which a
// program may replace. The caller's vector is reachable from such code, so a
// loop that calls erase(pos, n) gets no room proof, and its push_back keeps
// the growth check. The iterator overload cannot throw.
// ERASE-LABEL: cir.func {{.*}}@_Z11erase_indexRNSt3__16vectorIiNS_9allocatorIiEEEEmm
// ERASE-NOT: 9push_backERKi.spec.
// ERASE: cir.return
void erase_index(std::vector<int> &v, size_t n, size_t k) {
  std::string s("abcdef");
  v.clear();
  v.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    s.erase(k);
    v.push_back((int)i);
  }
}

// vector::erase move-assigns the elements after the erased one. Mover is
// trivially copyable, but it has no move assignment, so its assignment
// template takes each rvalue and may write the caller's vector: the loop
// gets no room proof. A plain element keeps it.
struct Mover {
  int x = 0;
  Mover() = default;
  Mover(const Mover &) = default;
  Mover &operator=(const Mover &) = default;
  template <class U> Mover &operator=(U &&u);
};
struct Plain {
  int x = 0;
};
// ERASE-LABEL: cir.func {{.*}}@_Z11erase_moverRNSt3__16vectorIiNS_9allocatorIiEEEEm
// ERASE-NOT: 9push_backERKi.spec.
// ERASE: cir.return
void erase_mover(std::vector<int> &v, size_t n) {
  std::vector<Mover> w(n + 2);
  v.clear();
  v.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    w.erase(w.begin());
    v.push_back((int)i);
  }
}
// ERASE-LABEL: cir.func {{.*}}@_Z11erase_plainRNSt3__16vectorIiNS_9allocatorIiEEEEm
// ERASE: 9push_backERKi.spec.
// ERASE: cir.return
void erase_plain(std::vector<int> &v, size_t n) {
  std::vector<Plain> w(n + 2);
  v.clear();
  v.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    w.erase(w.begin());
    v.push_back((int)i);
  }
}

// ERASE-LABEL: cir.func {{.*}}@_Z14erase_iteratorRNSt3__16vectorIiNS_9allocatorIiEEEEm
// ERASE: 9push_backERKi.spec.
// ERASE: cir.return
void erase_iterator(std::vector<int> &v, size_t n) {
  std::string s("abcdef");
  v.clear();
  v.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    s.erase(s.begin());
    v.push_back((int)i);
  }
}

// A vector copy only reads its source when copying an element only reads
// it: a trivially copyable element, or libc++'s own string, vector or pair
// of such elements. Counted's copy writes the source element, so a function
// that copies a vector<Counted> gets no read-only summary for it.
struct Counted {
  mutable int copies = 0;
  Counted() = default;
  Counted(const Counted &o) { ++o.copies; }
  Counted &operator=(const Counted &o) {
    ++o.copies;
    return *this;
  }
};

// TAGS-DAG: @_ZL9copy_intsRKNSt3__16vectorIiNS_9allocatorIiEEEE({{.*}}cir.std_readonly_nocapture = array<i32: 0>
// TAGS-DAG: @_ZL12copy_strings{{[^(]*}}({{.*}}cir.std_readonly_nocapture = array<i32: 0>
// TAGS-DAG: @_ZL12copy_vectors{{[^(]*}}({{.*}}cir.std_readonly_nocapture = array<i32: 0>
// NOSOURCE-NOT: @_ZL12copy_counted{{.*}}cir.std_readonly_nocapture
// NOSOURCE-NOT: @_ZL9copy_grab{{.*}}cir.std_readonly_nocapture
// NOSOURCE-NOT: @_ZL12assign_agrab{{.*}}cir.std_readonly_nocapture
// NOSOURCE-NOT: @_ZL12assign_ugrab{{.*}}cir.std_readonly_nocapture
// NOSOURCE-NOT: @_ZL10copy_pairs{{.*}}cir.std_readonly_nocapture
static __attribute__((noinline)) std::vector<int>
copy_ints(const std::vector<int> &v) {
  return v;
}
static __attribute__((noinline)) std::vector<Counted>
copy_counted(const std::vector<Counted> &v) {
  return v;
}
static __attribute__((noinline)) std::vector<std::string>
copy_strings(const std::vector<std::string> &v) {
  return v;
}
static __attribute__((noinline)) std::vector<std::vector<int>>
copy_vectors(const std::vector<std::vector<int>> &v) {
  return v;
}
// Grab is trivially copyable, but its constructor template takes a
// non-const source and keeps its address; libc++ calls it for each element
// because Grab's copy assignment is deleted, so the copy is not a memmove.
struct Grab {
  const Grab *from = nullptr;
  Grab() = default;
  Grab(const Grab &) = default;
  template <class T> Grab(T &o) : from(&o) {}
  Grab &operator=(const Grab &) = delete;
};
static __attribute__((noinline)) std::vector<Grab>
copy_grab(const std::vector<Grab> &v) {
  return v;
}
// AGrab is trivially copyable, but its copy assignment is deleted, so
// libc++ assigns each element from a non-const source, and the assignment
// operator template keeps the source's address.
struct AGrab {
  const AGrab *from = nullptr;
  AGrab() = default;
  AGrab(const AGrab &) = default;
  AGrab &operator=(const AGrab &) = delete;
  template <class T> AGrab &operator=(T &o) {
    from = &o;
    return *this;
  }
};
static __attribute__((noinline)) void
assign_agrab(std::vector<AGrab> &d, const std::vector<AGrab> &s) {
  d = s;
}
// UGrab brings its base's assignment template in with a using-declaration;
// its own copy assignment is deleted, so libc++ assigns each element from a
// non-const source and the base template keeps the source's address.
struct UGrabBase {
  const void *from = nullptr;
  template <class T> UGrabBase &operator=(T &o) {
    from = &o;
    return *this;
  }
};
struct UGrab : UGrabBase {
  UGrab() = default;
  UGrab(const UGrab &) = default;
  UGrab &operator=(const UGrab &) = delete;
  using UGrabBase::operator=;
};
static __attribute__((noinline)) void
assign_ugrab(std::vector<UGrab> &d, const std::vector<UGrab> &s) {
  d = s;
}

// Grab2's copy members are trivial and public, but pair's constructor
// template builds it from a non-const lvalue, and Grab2's own constructor
// template keeps that address.
struct Grab2 {
  const Grab2 *from = nullptr;
  Grab2() = default;
  template <class T> Grab2(T &o) : from(&o) {}
};
static __attribute__((noinline)) std::vector<std::pair<Grab2, int>>
copy_pairs(const std::vector<std::pair<Grab2, int>> &v) {
  return v;
}
std::vector<int> use_ints(const std::vector<int> &v) { return copy_ints(v); }
void use_ugrab(std::vector<UGrab> &d, const std::vector<UGrab> &s) {
  assign_ugrab(d, s);
}
std::vector<std::pair<Grab2, int>>
use_pairs(const std::vector<std::pair<Grab2, int>> &v) {
  return copy_pairs(v);
}
void use_agrab(std::vector<AGrab> &d, const std::vector<AGrab> &s) {
  assign_agrab(d, s);
}
std::vector<Grab> use_grab(const std::vector<Grab> &v) { return copy_grab(v); }
std::vector<std::string> use_strings(const std::vector<std::string> &v) {
  return copy_strings(v);
}
std::vector<std::vector<int>>
use_vectors(const std::vector<std::vector<int>> &v) {
  return copy_vectors(v);
}
std::vector<Counted> use_counted(const std::vector<Counted> &v) {
  return copy_counted(v);
}

// The short capacity is __min_cap - 1 only while __short::__data_ holds
// __min_cap characters; otherwise the string gets no short tier.
// TAGS-DAG: cir.std_records = {{{.*}}family = "basic_string", sso_cap = 22 : i64
// DRIFT: cir.std_records = {{{.*}}family = "basic_string"
// NOCAP-NOT: sso_cap

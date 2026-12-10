// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -mllvm -cir-range-prefetch -emit-cir %s -o - | FileCheck %s --check-prefixes=ON,COMMON
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -DLOOP_OPT_ABI=__2 -DLOOP_OPT_VECTOR_LAYOUT -mllvm -cir-range-prefetch -emit-cir %s -o - | FileCheck %s --check-prefixes=ON,COMMON
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -mllvm -cir-range-prefetch -mllvm -cir-range-prefetch-distance=8 -emit-cir %s -o - | FileCheck %s --check-prefixes=D8
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -emit-cir %s -o - | FileCheck %s --check-prefixes=OFF,COMMON
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -DLOOP_OPT_CXX20_ITER -mllvm -cir-range-prefetch -emit-cir %s -o - | FileCheck %s --check-prefixes=ON,COMMON,EQ
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -debug-info-kind=limited -mllvm -cir-range-prefetch -emit-cir %s -o - | FileCheck %s --check-prefixes=ON,COMMON
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -fsanitize=thread -mllvm -cir-range-prefetch -emit-cir %s -o - | FileCheck %s --check-prefixes=NOSAN
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -fsanitize=memory -mllvm -cir-range-prefetch -emit-cir %s -o - | FileCheck %s --check-prefixes=NOSAN
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -mllvm -cir-range-prefetch -mllvm -cir-range-prefetch-index-loops=false -emit-cir %s -o - | FileCheck %s --check-prefixes=NOIDX
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -mllvm -cir-range-prefetch -mllvm -cir-range-prefetch-pointers=false -emit-cir %s -o - | FileCheck %s --check-prefixes=NOPTR
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O1 -fclangir -isystem %S/Inputs -mllvm -cir-range-prefetch -mllvm -cir-range-prefetch-accessors=false -emit-cir %s -o - | FileCheck %s --check-prefixes=NOACC

// The mock libc++ containers are found through -isystem, so they are system
// headers, as the real ones are.

// ThreadSanitizer and MemorySanitizer builds get no prefetches: they would
// report the early reads as races or uses of uninitialized memory.
// NOSAN-NOT: cir.prefetch
#include <loop-opt-std.h>

void consume(int);

struct Node {
  std::vector<int> indices;
  std::vector<int> other;
  int *table;
  long key;
};

// 1. Positive: the body walks the current element's `indices` buffer in a
// nested loop. At the start of the body, the pass reads `indices.__begin_`
// of the element 4 ahead (or of the last one) and prefetches it.
// COMMON-LABEL: cir.func dso_local @_Z11pos_indices
// ON:      cir.for : cond {
// ON:      } body {
// ON-NEXT:   %[[CURP:.*]] = cir.get_member %{{.*}}[0] {name = "__i_"}
// ON-NEXT:   %[[CUR:.*]] = cir.load %[[CURP]]
// ON-NEXT:   %[[ENDP:.*]] = cir.get_member %{{.*}}[0] {name = "__i_"}
// ON-NEXT:   %[[END:.*]] = cir.load %[[ENDP]]
// ON-NEXT:   %[[D:.*]] = cir.const #cir.int<4> : !s64i
// ON-NEXT:   %[[CAND:.*]] = cir.ptr_stride %[[CUR]], %[[D]]
// ON-NEXT:   %[[M1:.*]] = cir.const #cir.int<-1> : !s64i
// ON-NEXT:   %[[LAST:.*]] = cir.ptr_stride inbounds %[[END]], %[[M1]]
// ON-NEXT:   %[[LT:.*]] = cir.cmp(lt, %[[CAND]], %[[END]])
// ON-NEXT:   %[[SEL:.*]] = cir.select if %[[LT]] then %[[CAND]] else %[[LAST]]
// ON-NEXT:   %[[GT:.*]] = cir.cmp(gt, %[[CAND]], %[[CUR]])
// ON-NEXT:   %[[AHEAD:.*]] = cir.select if %[[GT]] then %[[SEL]] else %[[LAST]]
// ON-NEXT:   %[[F:.*]] = cir.get_member %[[AHEAD]][0] {name = "indices"}
// ON:        %[[P:.*]] = cir.load align(1)
// ON-NEXT:   %[[V:.*]] = cir.cast bitcast %[[P]] : !cir.ptr<!s32i> -> !cir.ptr<!void>
// ON-NEXT:   cir.prefetch read locality(3) %[[V]] : !cir.ptr<!void>
// ON-NOT:    cir.prefetch
// OFF-NOT:   cir.prefetch
// COMMON:    cir.return
// D8-LABEL: cir.func dso_local @_Z11pos_indices
// D8:       cir.const #cir.int<8> : !s64i
// D8:       cir.prefetch
long pos_indices(const std::vector<Node> &nodes) {
  long acc = 0;
  for (const Node &nd : nodes) {
    for (int i : nd.indices)
      acc += i;
    acc ^= nd.key;
  }
  return acc;
}

// 2. Positive: a pointer member the body dereferences, and a buffer read by
// operator[].
// COMMON-LABEL: cir.func dso_local @_Z9pos_table
// ON-COUNT-2: cir.prefetch read
// ON-NOT:    cir.prefetch
// COMMON:    cir.return
long pos_table(const std::vector<Node> &nodes, unsigned long n) {
  long acc = 0;
  for (const Node &nd : nodes) {
    for (unsigned long j = 0; j < n; ++j)
      acc += nd.table[j] + nd.other[j];
  }
  return acc;
}

// 3. Negative: a short body with no nested loop.
// COMMON-LABEL: cir.func dso_local @_Z9neg_short
// COMMON-NOT: cir.prefetch
// COMMON:    cir.return
long neg_short(const std::vector<Node> &nodes) {
  long acc = 0;
  for (const Node &nd : nodes)
    acc += *nd.table;
  return acc;
}

// 4. Negative: the body reads only the size of the member, not its buffer.
// COMMON-LABEL: cir.func dso_local @_Z8neg_size
// COMMON-NOT: cir.prefetch
// COMMON:    cir.return
long neg_size(const std::vector<Node> &nodes, unsigned long n) {
  long acc = 0;
  for (const Node &nd : nodes)
    for (unsigned long j = 0; j < n; ++j)
      acc += nd.indices.size() * j;
  return acc;
}

// 5. Negative: integer elements have no members to follow.
// COMMON-LABEL: cir.func dso_local @_Z7neg_int
// COMMON-NOT: cir.prefetch
// COMMON:    cir.return
long neg_int(const std::vector<int> &v, unsigned long n) {
  long acc = 0;
  for (int x : v)
    for (unsigned long j = 0; j < n; ++j)
      acc += x * j;
  return acc;
}

// 6. Negative: the iterator escapes to a function that may move it.
template <class It> void step(It &it);
// COMMON-LABEL: cir.func dso_local @_Z10neg_escape
// COMMON-NOT: cir.prefetch
// COMMON:    cir.return
long neg_escape(std::vector<Node> &nodes) {
  long acc = 0;
  auto e = nodes.end();
  for (auto it = nodes.begin(); it != e; ++it) {
    for (int i : (*it).indices)
      acc += i;
    step(it);
  }
  return acc;
}

// 7. Negative: the begin and end iterators come from different vectors.
// COMMON-LABEL: cir.func dso_local @_Z12neg_two_vecs
// COMMON-NOT: cir.prefetch
// COMMON:    cir.return
long neg_two_vecs(std::vector<Node> &a, std::vector<Node> &b) {
  long acc = 0;
  auto e = b.end();
  for (auto it = a.begin(); it != e; ++it)
    for (int i : (*it).indices)
      acc += i;
  return acc;
}

// 8. Positive: a structured binding of a pair element whose second member,
// a vector, goes to a function by reference. `std::get<1>` selects the
// member.
#include <range-prefetch-pair.h>
bool matchList(int key, const std::vector<long> &list);
// COMMON-LABEL: cir.func dso_local @_Z11pos_binding
// ON:       cir.for : cond {
// ON:       } body {
// ON:         cir.cmp(gt
// ON-NEXT:    cir.select if
// ON-NEXT:    cir.get_member %{{.*}}[1] {name = "second"}
// ON:         cir.prefetch read
// COMMON:     cir.return
bool pos_binding(const std::vector<std::pair<int, std::vector<long>>> &v) {
  for (const auto &[key, list] : v) {
    if (key < 0)
      continue;
    if (!matchList(key, list))
      return false;
    for (long x : list)
      consume(x);
  }
  return true;
}

// 9. Positive: begin() and end() of another class that returns the
// vector's iterators, and an early return in the body.
struct NodeSet {
  std::vector<Node> nodes;
  std::__wrap_iter<const Node *> begin() const { return nodes.begin(); }
  std::__wrap_iter<const Node *> end() const { return nodes.end(); }
};
// COMMON-LABEL: cir.func dso_local @_Z15pos_other_class
// ON:         cir.prefetch read
// COMMON:     cir.return
long pos_other_class(const NodeSet &s, long limit) {
  long acc = 0;
  for (const Node &nd : s) {
    for (int i : nd.indices)
      acc += i;
    if (acc > limit)
      return acc;
  }
  return acc;
}

#ifdef LOOP_OPT_CXX20_ITER
// 10. Negative: a loop that runs while the iterators are equal. (With the
// C++20 iterator, `!=` is `!(a == b)`, so the positive cases above also
// cover that form.)
// EQ-LABEL: cir.func dso_local @_Z9neg_equal
// EQ-NOT: cir.prefetch
// EQ:     cir.return
long neg_equal(std::vector<Node> &nodes) {
  long acc = 0;
  for (auto it = nodes.begin(), e = nodes.end(); it == e; ++it)
    for (int i : (*it).indices)
      acc += i;
  return acc;
}
#endif

// 11. Negative: begin() and end() of a class that do more than return the
// iterators of one vector member: here begin() may be past end(), and the
// body reads only the first element and breaks.
struct Inverted {
  std::vector<Node> nodes;
  std::__wrap_iter<const Node *> begin() const {
    auto it = nodes.begin();
    ++it;
    return it;
  }
  std::__wrap_iter<const Node *> end() const { return nodes.begin(); }
};
// COMMON-LABEL: cir.func dso_local @_Z12neg_invertedRK8Inverted
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_inverted(const Inverted &s) {
  long acc = 0;
  for (const Node &nd : s) {
    for (int i : nd.indices)
      acc += i;
    break;
  }
  return acc;
}

// 12. Negative: begin() and end() return iterators of two different vector
// members.
struct TwoVectors {
  std::vector<Node> a, b;
  std::__wrap_iter<const Node *> begin() const { return a.begin(); }
  std::__wrap_iter<const Node *> end() const { return b.end(); }
};
// COMMON-LABEL: cir.func dso_local @_Z15neg_two_membersRK10TwoVectors
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_two_members(const TwoVectors &s) {
  long acc = 0;
  for (const Node &nd : s) {
    for (int i : nd.indices)
      acc += i;
    break;
  }
  return acc;
}

// 13. Positive: a packed record. The member is read with alignment 1.
#pragma pack(push, 1)
struct Packed {
  char c;
  int *p;
};
#pragma pack(pop)
// COMMON-LABEL: cir.func dso_local @_Z10pos_packed
// ON:         cir.get_member %{{.*}}[1] {name = "p"}
// ON-NEXT:    cir.load align(1)
// ON-NEXT:    cir.cast bitcast
// ON-NEXT:    cir.prefetch read
// COMMON:     cir.return
long pos_packed(const std::vector<Packed> &v) {
  long acc = 0;
  for (const Packed &e : v)
    for (int j = 0; j < 4; ++j)
      acc += e.p[j];
  return acc;
}

// 14. Negatives that each isolate one check: both iterators are set in the
// for-init, as a range-for sets them, so only the named check refuses.
template <class It> void stepIt(It &it);
template <class It> void touchEnd(It &it);
std::__wrap_iter<Node *> otherEnd();
// The begin iterator escapes to a function.
// COMMON-LABEL: cir.func dso_local @_Z17neg_begin_escapes
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_begin_escapes(std::vector<Node> &v) {
  long acc = 0;
  for (auto it = v.begin(), e = v.end(); it != e; ++it) {
    for (int i : (*it).indices)
      acc += i;
    stepIt(it);
  }
  return acc;
}
// The end iterator escapes to a function.
// COMMON-LABEL: cir.func dso_local @_Z15neg_end_escapes
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_end_escapes(std::vector<Node> &v) {
  long acc = 0;
  for (auto it = v.begin(), e = v.end(); it != e; ++it) {
    for (int i : (*it).indices)
      acc += i;
    touchEnd(e);
  }
  return acc;
}
// begin() and end() of two vectors.
// COMMON-LABEL: cir.func dso_local @_Z12neg_two_ends
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_two_ends(std::vector<Node> &a, std::vector<Node> &b) {
  long acc = 0;
  for (auto it = a.begin(), e = b.end(); it != e; ++it)
    for (int i : (*it).indices)
      acc += i;
  return acc;
}
// The end iterator does not come from end() of the vector.
// COMMON-LABEL: cir.func dso_local @_Z13neg_other_end
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_other_end(std::vector<Node> &a) {
  long acc = 0;
  for (auto it = a.begin(), e = otherEnd(); it != e; ++it)
    for (int i : (*it).indices)
      acc += i;
  return acc;
}
// The iterator is incremented in the body, not in the step.
// COMMON-LABEL: cir.func dso_local @_Z18neg_body_increment
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_body_increment(std::vector<Node> &a) {
  long acc = 0;
  for (auto it = a.begin(), e = a.end(); it != e;) {
    for (int i : (*it).indices)
      acc += i;
    ++it;
  }
  return acc;
}
// The end iterator is set before the statement that holds the loop.
// COMMON-LABEL: cir.func dso_local @_Z15neg_end_outside
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_end_outside(std::vector<Node> &a) {
  long acc = 0;
  auto e = a.end();
  for (auto it = a.begin(); it != e; ++it)
    for (int i : (*it).indices)
      acc += i;
  return acc;
}

// 15. Positive (index loop): `v[i]` with `i` stepped by one. Right after the
// access, where the vector is alive, the pass reads its size and, when
// `i + 4` is below it, prefetches the buffer of element `i + 4`.
// COMMON-LABEL: cir.func dso_local @_Z14pos_index_loop
// ON:      cir.for : cond {
// ON:      } body {
// ON:        cir.call @_ZNKSt{{.*}}6vectorI4Node{{.*}}ixEm(%{{[0-9]+}}, %[[I:[0-9]+]])
// ON:        %[[B:.*]] = cir.load align(1) %{{.*}} : !cir.ptr<!cir.ptr<!rec_Node>>, !cir.ptr<!rec_Node>
// ON:        %[[END:.*]] = cir.load align(1) %{{.*}} : !cir.ptr<!cir.ptr<!rec_Node>>, !cir.ptr<!rec_Node>
// ON-NEXT:   %[[N:.*]] = cir.ptr_diff %[[END]], %[[B]]
// ON-NEXT:   %[[NU:.*]] = cir.cast integral %[[N]] : !s64i -> !u64i
// ON-NEXT:   %[[D:.*]] = cir.const #cir.int<4> : !u64i
// ON-NEXT:   %[[J:.*]] = cir.binop(add, %[[I]], %[[D]]) : !u64i
// ON-NEXT:   %[[LT:.*]] = cir.cmp(lt, %[[J]], %[[NU]])
// ON-NEXT:   cir.if %[[LT]] {
// ON-NEXT:     %[[A:.*]] = cir.ptr_stride inbounds %[[B]], %[[J]]
// ON-NEXT:     cir.get_member %[[A]][0] {name = "indices"}
// ON:          cir.prefetch read
// ON:        }
// NOIDX-LABEL: cir.func dso_local @_Z14pos_index_loop
// NOIDX-NOT: cir.prefetch
// NOIDX:     cir.return
long pos_index_loop(const std::vector<Node> &nodes) {
  long acc = 0;
  for (unsigned long i = 0; i < nodes.size(); ++i)
    for (int x : nodes[i].indices)
      acc += x;
  return acc;
}

// 16. Positive (index loop): a pointer member passed to a function, as in a
// loop over records that each point to a node.
struct NodeRef {
  const Node *node;
  int kind;
};
bool skipNode(const Node &n);
bool computeRef(const NodeRef &r);
// COMMON-LABEL: cir.func dso_local @_Z13pos_index_ptr
// ON:        cir.if
// ON:          cir.get_member %{{.*}}[0] {name = "node"}
// ON:          cir.prefetch read
// COMMON:    cir.return
long pos_index_ptr(const std::vector<NodeRef> &refs) {
  const unsigned long n = refs.size();
  long acc = 0;
  for (unsigned long i = 0; i < n; ++i) {
    const NodeRef &r = refs[i];
    if (r.kind == 3)
      continue;
    if (!skipNode(*r.node))
      acc += computeRef(r);
  }
  return acc;
}

// 17. Negative (index loop): the step is not one.
// COMMON-LABEL: cir.func dso_local @_Z14neg_index_step
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_index_step(const std::vector<Node> &nodes) {
  long acc = 0;
  for (unsigned long i = 0; i < nodes.size(); i += 2)
    for (int x : nodes[i].indices)
      acc += x;
  return acc;
}

// 18. Negative (index loop): the vector is not the same object in every
// iteration.
// COMMON-LABEL: cir.func dso_local @_Z15neg_index_other
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_index_other(const std::vector<Node> &a, const std::vector<Node> &b) {
  long acc = 0;
  const std::vector<Node> *v = &a;
  for (unsigned long i = 0; i < a.size(); ++i) {
    for (int x : (*v)[i].indices)
      acc += x;
    v = (i & 1) ? &a : &b;
  }
  return acc;
}

#include <range-prefetch-smart.h>

struct Obj {
  long x;
  long pad[7];
};
long sinkL(long);

// 19. Positive: pointer elements that the body dereferences. The pass
// prefetches the object that element `cur + 4` points to.
// COMMON-LABEL: cir.func dso_local @_Z13pos_ptr_elems
// ON:         cir.cmp(gt
// ON-NEXT:    %[[AHEAD:.*]] = cir.select if
// ON-NEXT:    %[[P:.*]] = cir.load align(1) %[[AHEAD]] : !cir.ptr<!cir.ptr<!rec_Obj>>, !cir.ptr<!rec_Obj>
// ON-NEXT:    %[[V:.*]] = cir.cast bitcast %[[P]]
// ON-NEXT:    cir.prefetch read locality(3) %[[V]]
// NOPTR-LABEL: cir.func dso_local @_Z13pos_ptr_elems
// NOPTR-NOT: cir.prefetch
// NOPTR:     cir.return
long pos_ptr_elems(const std::vector<Obj *> &v) {
  long acc = 0;
  for (Obj *p : v)
    acc += sinkL(p->x);
  return acc;
}

// 20. Positive: `std::unique_ptr` elements read through `operator->`. The
// pass reads the raw pointer member of element `cur + 4`.
// COMMON-LABEL: cir.func dso_local @_Z16pos_unique_elems
// ON:         cir.cmp(gt
// ON-NEXT:    %[[AHEAD:.*]] = cir.select if
// ON-NEXT:    %[[M:.*]] = cir.get_member %[[AHEAD]][0] {name = "__ptr_"}
// ON-NEXT:    %[[F:.*]] = cir.get_member %[[M]][0] {name = "__first_"}
// ON-NEXT:    %[[P:.*]] = cir.load align(1) %[[F]]
// ON-NEXT:    %[[V:.*]] = cir.cast bitcast %[[P]]
// ON-NEXT:    cir.prefetch read locality(3) %[[V]]
long pos_unique_elems(const std::vector<std::unique_ptr<Obj>> &v) {
  long acc = 0;
  for (const auto &p : v)
    acc += sinkL(p->x);
  return acc;
}

// 21. Positive (index loop): a `std::shared_ptr` member read through
// `operator->`.
struct Holder {
  long id;
  std::shared_ptr<Obj> obj;
};
// COMMON-LABEL: cir.func dso_local @_Z17pos_shared_member
// ON:         cir.if
// ON:           cir.get_member %{{.*}}[1] {name = "obj"}
// ON-NEXT:      cir.get_member %{{.*}}[0] {name = "__ptr_"}
// ON-NEXT:      cir.load align(1)
// ON-NEXT:      cir.cast bitcast
// ON-NEXT:      cir.prefetch read
long pos_shared_member(const std::vector<Holder> &v) {
  long acc = 0;
  for (unsigned long i = 0; i < v.size(); ++i)
    acc += sinkL(v[i].obj->x);
  return acc;
}

// 22. Negative: the array form of `std::unique_ptr`.
// COMMON-LABEL: cir.func dso_local @_Z17neg_unique_arrays
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_unique_arrays(const std::vector<std::unique_ptr<Obj[]>> &v) {
  long acc = 0;
  for (const auto &p : v)
    acc += sinkL(p.get()->x);
  return acc;
}

// 23. Negative: pointer elements that the body only compares.
// COMMON-LABEL: cir.func dso_local @_Z16neg_ptr_not_read
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_ptr_not_read(const std::vector<Obj *> &v, const Obj *q) {
  long acc = 0;
  for (Obj *p : v)
    acc += sinkL(p == q);
  return acc;
}

// 24. Negative: `get()` of a `std::unique_ptr` element whose result the
// body only compares.
// COMMON-LABEL: cir.func dso_local @_Z19neg_unique_not_read
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_unique_not_read(const std::vector<std::unique_ptr<Obj>> &v,
                         const Obj *q) {
  long acc = 0;
  for (const auto &p : v)
    acc += sinkL(p.get() == q);
  return acc;
}

// 25. Negative: a class with `operator->` that is not `std::unique_ptr` or
// `std::shared_ptr`.
// COMMON-LABEL: cir.func dso_local @_Z14neg_other_ptrs
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_other_ptrs(const std::vector<std::__handle<Obj>> &v) {
  long acc = 0;
  for (const auto &p : v)
    acc += sinkL(p->x);
  return acc;
}

// 26. Positive (index loop): the first access `v[i]` only tests the member;
// a later access to the same element reads through it. The prefetch goes
// after the first access.
// COMMON-LABEL: cir.func dso_local @_Z18pos_shared_checked
// ON:         cir.call @_ZNKSt{{.*}}6vectorI6Holder{{.*}}ixEm
// ON-NEXT:    cir.get_member
// ON:         cir.if
// ON:           cir.get_member %{{.*}}[1] {name = "obj"}
// ON-NEXT:      cir.get_member %{{.*}}[0] {name = "__ptr_"}
// ON-NEXT:      cir.load align(1)
// ON-NEXT:      cir.cast bitcast
// ON-NEXT:      cir.prefetch read
long pos_shared_checked(const std::vector<Holder> &v) {
  long acc = 0;
  for (unsigned long i = 0; i < v.size(); ++i)
    if (v[i].obj)
      acc += sinkL(v[i].obj->x);
  return acc;
}

// 27. Positive: the body calls a member function of the element that reads
// through the element's pointer member. The pass prefetches what that
// member of element `cur + 4` points to.
class Handle {
public:
  long field(int i) const { return obj_->pad[i]; }

private:
  Obj *obj_;
};
// COMMON-LABEL: cir.func dso_local @_Z11pos_handles
// ON:         cir.cmp(gt
// ON-NEXT:    %[[AHEAD:.*]] = cir.select if
// ON-NEXT:    %[[M:.*]] = cir.get_member %[[AHEAD]][0] {name = "obj_"}
// ON-NEXT:    %[[P:.*]] = cir.load align(1) %[[M]]
// ON-NEXT:    %[[V:.*]] = cir.cast bitcast %[[P]]
// ON-NEXT:    cir.prefetch read locality(3) %[[V]]
// NOACC-LABEL: cir.func dso_local @_Z11pos_handles
// NOACC-NOT: cir.prefetch
// NOACC:     cir.return
long pos_handles(const std::vector<Handle> &v) {
  long acc = 0;
  for (const auto &h : v)
    acc += sinkL(h.field(3));
  return acc;
}

// 28. Positive: an accessor that returns a vector member, whose buffer the
// body walks.
struct WithItems {
  std::vector<int> items_;
  const std::vector<int> &items() const { return items_; }
};
// COMMON-LABEL: cir.func dso_local @_Z12pos_accessor
// ON:         cir.cmp(gt
// ON-NEXT:    %[[AHEAD:.*]] = cir.select if
// ON-NEXT:    %[[M:.*]] = cir.get_member %[[AHEAD]][0] {name = "items_"}
// ON:         cir.prefetch read
long pos_accessor(const std::vector<WithItems> &v) {
  long acc = 0;
  for (const auto &r : v)
    for (int x : r.items())
      acc += x;
  return acc;
}

// 29. Negative: the member function only compares the pointer member.
class Tagged {
public:
  bool is(const Obj *o) const { return obj_ == o; }

private:
  Obj *obj_;
};
// COMMON-LABEL: cir.func dso_local @_Z14neg_compare_fn
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_compare_fn(const std::vector<Tagged> &v, const Obj *o) {
  long acc = 0;
  for (const auto &t : v)
    acc += sinkL(t.is(o));
  return acc;
}

// 30. Negative: an accessor that computes, rather than returns, a member
// address.
struct Offset {
  int items_[8];
  const int *at(int i) const { return items_ + i; }
};
// COMMON-LABEL: cir.func dso_local @_Z10neg_offset
// COMMON-NOT: cir.prefetch
// COMMON:     cir.return
long neg_offset(const std::vector<Offset> &v) {
  long acc = 0;
  for (const auto &r : v)
    acc += sinkL(*r.at(2));
  return acc;
}

// 31. Positive: the member function reads through the pointer member two
// calls deep, as a handle whose `getRef()` calls `getPtr()`.
class DeepHandle {
public:
  long getRef() const { return *getPtr(); }
  const long *getPtr() const { return &obj_->x; }

private:
  Obj *obj_;
};
// COMMON-LABEL: cir.func dso_local @_Z16pos_deep_handles
// ON:         cir.cmp(gt
// ON-NEXT:    %[[AHEAD:.*]] = cir.select if
// ON-NEXT:    %[[M:.*]] = cir.get_member %[[AHEAD]][0] {name = "obj_"}
// ON-NEXT:    %[[P:.*]] = cir.load align(1) %[[M]]
// ON-NEXT:    %[[V:.*]] = cir.cast bitcast %[[P]]
// ON-NEXT:    cir.prefetch read locality(3) %[[V]]
long pos_deep_handles(const std::vector<DeepHandle> &v) {
  long acc = 0;
  for (const auto &h : v)
    acc += sinkL(h.getRef());
  return acc;
}

// 32. Negative: volatile accesses. The body reads the pointer member with a
// volatile load in the first loop, and reads through it with a volatile load
// in the second, so neither member is a target.
struct VolNode {
  int *volatile p;
  int *q;
  long pad[6];
};
// COMMON-LABEL: cir.func dso_local @_Z12neg_volatile
// COMMON-NOT:   cir.prefetch
// COMMON:       cir.return
long neg_volatile(const std::vector<VolNode> &v) {
  long acc = 0;
  for (const VolNode &n : v) {
    for (int j = 0; j < 4; ++j)
      acc += n.p[j] * j;
    consume(*n.p);
  }
  for (const VolNode &n : v) {
    for (int j = 0; j < 4; ++j)
      acc += *(volatile int *)n.q * j;
    consume(0);
  }
  return acc;
}

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -mllvm -cir-map-lookup-opt \
// RUN:   -emit-cir %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=OFF
//
// Verifies `-cir-map-lookup-opt` fuses dominated `contains(k)` / `count(k)` +
// `at(k)` / `operator[](k)` double lookups on vetted `folly::f14::detail::
// F14BasicMap` specializations into a single `F14Table::find` + `atEnd()` +
// `Policy::make{,Const}Iter` + `operator->()->second`, while refusing:
// - unguarded accesses,
// - accesses after `erase()` / opaque calls / key mutations / aliased stores,
// - accesses with a different key or different map,
// - custom stateful hashers (not vetted by `FollyModel`),
// - pass-off (default off) identity.

using size_t = __SIZE_TYPE__;

namespace std {
template <typename T>
struct allocator {};
template <typename T = void>
struct equal_to {};
template <typename T>
struct hash {};
template <typename A, typename B>
struct pair {
  A first;
  B second;
};
} // namespace std

namespace folly {

template <typename T, typename Enable = void>
struct HeterogeneousAccessHash {};
template <typename T, typename Enable = void>
struct HeterogeneousAccessEqualTo {};

struct CustomStatefulHash {
  mutable int calls = 0;
  size_t operator()(int x) const {
    ++calls;
    return static_cast<size_t>(x);
  }
};

namespace f14::detail {

template <typename Pair>
struct F14ItemIter {
  Pair* ptr;
  bool atEnd() const { return ptr == nullptr; }
};

template <typename PairPtr>
struct ValueContainerIterator {
  PairPtr ptr;
  PairPtr operator->() const { return ptr; }
  auto& operator*() const { return *ptr; }
};

template <typename Key, typename Mapped, typename HasherT, typename KeyEqualT,
          typename AllocT>
struct ValueContainerPolicy {
  using Hasher = HasherT;
  using KeyEqual = KeyEqualT;
  using Value = std::pair<const Key, Mapped>;
  using ItemIter = F14ItemIter<Value>;
  using Iter = ValueContainerIterator<Value*>;
  using ConstIter = ValueContainerIterator<const Value*>;

  Iter makeIter(ItemIter const& it) const { return Iter{it.ptr}; }
  ConstIter makeConstIter(ItemIter const& it) const { return ConstIter{it.ptr}; }
};

template <typename Policy>
struct F14Table : Policy {
  using Value = typename Policy::Value;
  using ItemIter = typename Policy::ItemIter;
  Value* slot_;

  template <typename K>
  ItemIter find(K const& k) const {
    if (slot_ && slot_->first == k)
      return ItemIter{slot_};
    return ItemIter{nullptr};
  }
  template <typename K>
  std::pair<ItemIter, bool> tryEmplace(K const& k) {
    return {find(k), false};
  }
};

template <typename Policy>
class F14BasicMap {
 public:
  using key_type = decltype(Policy::Value::first);
  using mapped_type = decltype(Policy::Value::second);
  using iterator = typename Policy::Iter;
  using const_iterator = typename Policy::ConstIter;

  F14Table<Policy> table_;

  bool contains(const int& key) const { return !table_.find(key).atEnd(); }
  size_t count(const int& key) const { return contains(key) ? 1 : 0; }

  const_iterator find(const int& key) const {
    return table_.makeConstIter(table_.find(key));
  }
  iterator find(const int& key) {
    return table_.makeIter(table_.find(key));
  }

  mapped_type const& at(const int& key) const {
    auto it = find(key);
    return it->second;
  }
  mapped_type& at(const int& key) {
    auto it = find(key);
    return it->second;
  }
  mapped_type& operator[](const int& key) {
    auto p = table_.tryEmplace(key);
    auto it = table_.makeIter(p.first);
    return it->second;
  }

  void erase(const int& key) {
    if (table_.slot_ && table_.slot_->first == key)
      table_.slot_ = nullptr;
  }
};

} // namespace f14::detail

using VettedPolicy =
    f14::detail::ValueContainerPolicy<int, int, HeterogeneousAccessHash<int>,
                                      HeterogeneousAccessEqualTo<int>,
                                      std::allocator<std::pair<const int, int>>>;
using CustomPolicy =
    f14::detail::ValueContainerPolicy<int, int, CustomStatefulHash,
                                      HeterogeneousAccessEqualTo<int>,
                                      std::allocator<std::pair<const int, int>>>;

} // namespace folly

void opaque_call();

// --- Positive tests ---

// 1. `if (m.contains(k)) return m.at(k);` -> fused into 1 `F14Table::find`!
// CHECK-LABEL: cir.func dso_local @_Z16fuse_contains_at
// CHECK-NOT: contains
// CHECK-NOT: 2atER
// CHECK: cir.call @_ZNK5folly3f146detail8F14Table
// CHECK: cir.call @_ZNK5folly3f146detail11F14ItemIter
// CHECK: cir.call @_ZNK5folly3f146detail20ValueContainerPolicy
// CHECK: cir.get_member %{{.+}}[1] {name = "second"}
// OFF-LABEL: cir.func dso_local @_Z16fuse_contains_at
// OFF: contains
// OFF: 2atER
int fuse_contains_at(const folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m,
                     int k) {
  if (m.contains(k))
    return m.at(k);
  return 0;
}

// 2. `if (m.contains(k)) m[k] += 1;` -> fused, drops `operator[]`!
// CHECK-LABEL: cir.func dso_local @_Z21fuse_contains_bracket
// CHECK-NOT: contains
// CHECK-NOT: ixER
// CHECK: cir.call @_ZNK5folly3f146detail8F14Table
// CHECK: cir.call @_ZNK5folly3f146detail20ValueContainerPolicy
// CHECK: cir.get_member %{{.+}}[1] {name = "second"}
void fuse_contains_bracket(folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m,
                           int k) {
  if (m.contains(k))
    m[k] += 1;
}

// 3. Early-exit `!m.contains(k)` + multiple accesses under same guard!
// CHECK-LABEL: cir.func dso_local @_Z15fuse_early_exit
// CHECK-NOT: contains
// CHECK-NOT: 2atER
// CHECK: cir.call @_ZNK5folly3f146detail8F14Table
// CHECK: cir.get_member %{{.+}}[1] {name = "second"}
// CHECK-NOT: cir.get_member %{{.+}}[1] {name = "second"}
int fuse_early_exit(const folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m,
                    int k) {
  if (!m.contains(k))
    return -1;
  return m.at(k) + m.at(k);
}

// 4. `if (m.count(k) == 0) return 0; return m.at(k);` + `&&` short-circuit!
// CHECK-LABEL: cir.func dso_local @_Z18fuse_count_eq_zero
// CHECK-NOT: 5countER
// CHECK-NOT: 2atER
// CHECK: cir.call @_ZNK5folly3f146detail8F14Table
int fuse_count_eq_zero(const folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m,
                       int k) {
  if (m.count(k) == 0)
    return 0;
  return m.at(k);
}

// CHECK-LABEL: cir.func dso_local @_Z18fuse_short_circuit
// CHECK-NOT: contains
// CHECK-NOT: 2atER
// CHECK: cir.call @_ZNK5folly3f146detail8F14Table
int fuse_short_circuit(bool cond,
                       const folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m,
                       int k) {
  if (cond && m.contains(k))
    return m.at(k);
  return 0;
}

// --- Negative / soundness tests ---

// 5. After `m.erase(k)`: MUST NOT fuse!
// CHECK-LABEL: cir.func dso_local @_Z16no_fuse_after_er
// CHECK: contains
// CHECK: 2atER
int no_fuse_after_er(folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m,
                     int k) {
  if (m.contains(k)) {
    m.erase(k);
    return m.at(k);
  }
  return 0;
}

// 6. After opaque call: MUST NOT fuse!
// CHECK-LABEL: cir.func dso_local @_Z20no_fuse_after_opaque
// CHECK: contains
// CHECK: 2atER
int no_fuse_after_opaque(const folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m,
                         int k) {
  if (m.contains(k)) {
    opaque_call();
    return m.at(k);
  }
  return 0;
}

// 7. After key mutation `k = 99`: MUST NOT fuse!
// CHECK-LABEL: cir.func dso_local @_Z19no_fuse_key_mutated
// CHECK: contains
// CHECK: 2atER
int no_fuse_key_mutated(const folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m,
                        int k) {
  if (m.contains(k)) {
    k = 99;
    return m.at(k);
  }
  return 0;
}

// 8. Different key `k2`: MUST NOT fuse!
// CHECK-LABEL: cir.func dso_local @_Z16no_fuse_diff_key
// CHECK: contains
// CHECK: 2atER
int no_fuse_diff_key(const folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m,
                     int k1, int k2) {
  if (m.contains(k1))
    return m.at(k2);
  return 0;
}

// 9. Custom stateful hasher: MUST NOT fuse!
// CHECK-LABEL: cir.func dso_local @_Z21no_fuse_custom_hasher
// CHECK: contains
// CHECK: 2atER
int no_fuse_custom_hasher(const folly::f14::detail::F14BasicMap<folly::CustomPolicy>& m,
                          int k) {
  if (m.contains(k))
    return m.at(k);
  return 0;
}

void opaque_side_effect();

// 10. Regression V2: early-exit `if (m.contains(k)) { <non-quiet>; } else {
//     return 0; } return m.at(k);` MUST NOT fuse when the fallthrough `then`
//     region erases, mutates the key, inserts/rehashes, or makes an opaque
//     call!

// CHECK-LABEL: cir.func dso_local @_Z30no_fuse_fallthrough_then_erase
// CHECK: contains
// CHECK: 2atER
int no_fuse_fallthrough_then_erase(
    folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m, int k) {
  if (m.contains(k)) {
    m.erase(k);
  } else {
    return 0;
  }
  return m.at(k);
}

// CHECK-LABEL: cir.func dso_local @_Z34no_fuse_fallthrough_then_key_store
// CHECK: contains
// CHECK: 2atER
int no_fuse_fallthrough_then_key_store(
    const folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m, int k) {
  if (m.contains(k)) {
    k = 99;
  } else {
    return 0;
  }
  return m.at(k);
}

// CHECK-LABEL: cir.func dso_local @_Z31no_fuse_fallthrough_then_insert
// CHECK: contains
// CHECK: 2atER
int no_fuse_fallthrough_then_insert(
    folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m, int k) {
  if (m.contains(k)) {
    m[k + 1] = 7;
  } else {
    return 0;
  }
  return m.at(k);
}

// CHECK-LABEL: cir.func dso_local @_Z31no_fuse_fallthrough_then_opaque
// CHECK: contains
// CHECK: 2atER
int no_fuse_fallthrough_then_opaque(
    const folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m, int k) {
  if (m.contains(k)) {
    opaque_side_effect();
  } else {
    return 0;
  }
  return m.at(k);
}

// Positive control: quiet fallthrough `then` region STILL fuses cleanly!
// CHECK-LABEL: cir.func dso_local @_Z27fuse_fallthrough_then_quiet
// CHECK: __f14_fused_item
// CHECK: 4find
// CHECK-NOT: contains
// CHECK-NOT: 2atER
int fuse_fallthrough_then_quiet(
    const folly::f14::detail::F14BasicMap<folly::VettedPolicy>& m, int k) {
  int bonus = 0;
  if (m.contains(k)) {
    bonus = 42;
  } else {
    return 0;
  }
  return m.at(k) + bonus;
}

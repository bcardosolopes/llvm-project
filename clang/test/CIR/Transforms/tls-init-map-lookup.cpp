// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -mllvm -cir-map-lookup-opt \
// RUN:   -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1 -emit-cir %s -o - \
// RUN:   | FileCheck %s

// The structured inliner copies the access in a thread_local's wrapper into
// the caller, marked `tls_init`: it stands for the initializer, which can
// change the map. Such an access between `contains(k)` and `at(k)` keeps
// both lookups. A thread_local with a constant initializer runs nothing: its
// twin is fused.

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

struct Eraser {
  Eraser();
};
thread_local Eraser er;
thread_local int plain = 3;

// CHECK-LABEL: cir.func dso_local @_Z15neg_tls_between
// CHECK:         contains
// CHECK:         cir.call @_ZTH2er()
// CHECK:         cir.return
int neg_tls_between(const folly::f14::detail::F14BasicMap<folly::VettedPolicy> &m,
                    int k) {
  if (m.contains(k)) {
    (void)er;
    return m.at(k);
  }
  return 0;
}

// CHECK-LABEL: cir.func dso_local @_Z16tls_between_twin
// CHECK-NOT:     contains
// CHECK:         cir.return
int tls_between_twin(const folly::f14::detail::F14BasicMap<folly::VettedPolicy> &m,
                     int k) {
  if (m.contains(k)) {
    (void)plain;
    return m.at(k);
  }
  return 0;
}

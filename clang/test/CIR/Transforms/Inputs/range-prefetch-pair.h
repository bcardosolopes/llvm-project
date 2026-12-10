// A small model of libc++'s std::pair with the tuple protocol that
// structured bindings use. Found through -isystem, as a system header.
#ifndef LOOP_OPT_ABI
#define LOOP_OPT_ABI __1
#endif

namespace std {
inline namespace LOOP_OPT_ABI {
template <class T1, class T2> struct pair {
  T1 first;
  T2 second;
};
template <class T> struct tuple_size;
template <class T> struct tuple_size<const T> : tuple_size<T> {};
template <class T1, class T2> struct tuple_size<pair<T1, T2>> {
  static constexpr size_t value = 2;
};
template <size_t I, class T> struct tuple_element;
template <size_t I, class T> struct tuple_element<I, const T> {
  using type = const typename tuple_element<I, T>::type;
};
template <class T1, class T2> struct tuple_element<0, pair<T1, T2>> {
  using type = T1;
};
template <class T1, class T2> struct tuple_element<1, pair<T1, T2>> {
  using type = T2;
};
template <size_t I, class T1, class T2>
const typename tuple_element<I, pair<T1, T2>>::type &
get(const pair<T1, T2> &p) noexcept {
  if constexpr (I == 0)
    return p.first;
  else
    return p.second;
}
} // namespace LOOP_OPT_ABI
} // namespace std

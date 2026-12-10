// A stand-in for libc++ smart pointers, in the directory of the `__config`
// this compile reads.
#include <__config>
namespace std {
inline namespace __ndk1 {
template <class T> struct default_delete {
  void operator()(T *p) const { delete p; }
};
template <class T, class D = default_delete<T>> class unique_ptr {
  T *p;
  D d;

public:
  unique_ptr();
  unique_ptr(unique_ptr &&);
  ~unique_ptr();
};
template <class T> class shared_ptr {
  T *p;
  void *ctrl;

public:
  shared_ptr();
  shared_ptr(shared_ptr &&);
  ~shared_ptr();
};
template <class T> class weak_ptr {
  T *p;
  void *ctrl;

public:
  weak_ptr();
  weak_ptr(weak_ptr &&);
  ~weak_ptr();
};
// Not one of the three: a moved-from vector is only "valid but unspecified".
template <class T> class vector {
  T *b, *e, *c;

public:
  vector();
  vector(vector &&);
  ~vector();
};
} // namespace __ndk1
} // namespace std

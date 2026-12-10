// A WebRTC-like intrusive smart pointer for the cir-refcount-opt tests.
#pragma once
namespace std {
template <class T> struct remove_reference { using type = T; };
template <class T> struct remove_reference<T &> { using type = T; };
template <class T>
typename remove_reference<T>::type &&move(T &&t) noexcept {
  return static_cast<typename remove_reference<T>::type &&>(t);
}
} // namespace std
namespace webrtc {
template <class T> class scoped_refptr {
public:
  scoped_refptr() : ptr_(nullptr) {}
  scoped_refptr(T *p) : ptr_(p) {
    if (ptr_)
      ptr_->AddRef();
  }
  scoped_refptr(const scoped_refptr &r) : ptr_(r.ptr_) {
    if (ptr_)
      ptr_->AddRef();
  }
  scoped_refptr(scoped_refptr &&r) noexcept : ptr_(r.ptr_) { r.ptr_ = nullptr; }
  ~scoped_refptr() {
    if (ptr_)
      ptr_->Release();
  }
  T *get() const { return ptr_; }
  T *operator->() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }

private:
  T *ptr_;
};
} // namespace webrtc

// WebRTC's count, declared as in rtc_base/ref_counter.h.
namespace webrtc {
enum class RefCountReleaseStatus { kDroppedLastRef, kOtherRefsRemained };
namespace webrtc_impl {
class RefCounter {
public:
  explicit RefCounter(int n) : ref_count_(n) {}
  void IncRef();
  RefCountReleaseStatus DecRef();
  bool HasOneRef() const { return ref_count_ == 1; }
  // A reader without an observer's name; not in WebRTC.
  int count() const { return ref_count_; }

private:
  int ref_count_;
};
} // namespace webrtc_impl
} // namespace webrtc

// A non-virtual WebRTC refcounted object, as RefCountedNonVirtual.
struct Counted {
  void AddRef() const { ref_count_.IncRef(); }
  webrtc::RefCountReleaseStatus Release() const {
    const auto status = ref_count_.DecRef();
    if (status == webrtc::RefCountReleaseStatus::kDroppedLastRef)
      delete this;
    return status;
  }
  bool Exclusive() const { return ref_count_.count() == 1; }
  mutable webrtc::webrtc_impl::RefCounter ref_count_{0};
  int v = 4;
};

// The count updates are plain field updates, and the object is deleted only
// when the count reaches zero.
struct Obj {
  explicit Obj(int v) : v(v) {}
  void AddRef() const { ++rc; }
  void Release() const {
    if (--rc == 0)
      delete this;
  }
  mutable int rc = 0;
  int v;
};

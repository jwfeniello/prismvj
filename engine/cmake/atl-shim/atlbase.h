// Minimal stand-in for ATL's CComPtr and CComQIPtr, used only when the build
// machine lacks the Visual Studio ATL component (Build Tools installs often
// do). Diligent Core's Direct3D 11 backend needs nothing else from ATL.
// engine/cmake/gpu-deps.cmake adds this directory only if <atlbase.h> is missing.
#pragma once

#include <unknwn.h>

#include <memory>
#include <utility>

namespace ATL {

template <typename T>
class CComPtr {
 public:
  T* p = nullptr;

  CComPtr() noexcept = default;
  CComPtr(T* pointer) noexcept : p(pointer) { if (p) p->AddRef(); }
  CComPtr(const CComPtr& other) noexcept : p(other.p) { if (p) p->AddRef(); }
  CComPtr(CComPtr&& other) noexcept : p(std::exchange(other.p, nullptr)) {}
  ~CComPtr() { if (p) p->Release(); }

  CComPtr& operator=(T* pointer) noexcept {
    if (p != pointer) { if (pointer) pointer->AddRef(); if (p) p->Release(); p = pointer; }
    return *this;
  }
  CComPtr& operator=(const CComPtr& other) noexcept { return *this = other.p; }
  CComPtr& operator=(CComPtr&& other) noexcept {
    // operator& is overloaded (it yields T**, as in ATL), hence std::addressof.
    if (this != std::addressof(other)) { if (p) p->Release(); p = std::exchange(other.p, nullptr); }
    return *this;
  }

  operator T*() const noexcept { return p; }
  T& operator*() const noexcept { return *p; }
  T* operator->() const noexcept { return p; }
  T** operator&() noexcept { return &p; }
  bool operator!() const noexcept { return p == nullptr; }
  bool operator==(T* pointer) const noexcept { return p == pointer; }
  bool operator!=(T* pointer) const noexcept { return p != pointer; }
  bool operator<(T* pointer) const noexcept { return p < pointer; }

  void Release() noexcept { if (T* old = std::exchange(p, nullptr)) old->Release(); }
  void Attach(T* pointer) noexcept { if (p) p->Release(); p = pointer; }
  T* Detach() noexcept { return std::exchange(p, nullptr); }
  HRESULT CopyTo(T** out) const noexcept {
    if (!out) return E_POINTER;
    *out = p;
    if (p) p->AddRef();
    return S_OK;
  }
  template <typename Q>
  HRESULT QueryInterface(Q** out) const noexcept {
    return p ? p->QueryInterface(__uuidof(Q), reinterpret_cast<void**>(out)) : E_POINTER;
  }
  bool IsEqualObject(IUnknown* other) const noexcept {
    if (!p && !other) return true;
    if (!p || !other) return false;
    CComPtr<IUnknown> a, b;
    p->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void**>(&a.p));
    other->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void**>(&b.p));
    return a.p == b.p;
  }
};

template <typename T, const IID* = &__uuidof(T)>
class CComQIPtr : public CComPtr<T> {
 public:
  CComQIPtr() noexcept = default;
  CComQIPtr(T* pointer) noexcept : CComPtr<T>(pointer) {}
  CComQIPtr(IUnknown* unknown) noexcept {
    if (unknown) unknown->QueryInterface(__uuidof(T), reinterpret_cast<void**>(&this->p));
  }
  template <typename U>
  CComQIPtr(const CComPtr<U>& other) noexcept : CComQIPtr(static_cast<IUnknown*>(other.p)) {}
  CComQIPtr& operator=(IUnknown* unknown) noexcept {
    CComQIPtr fresh(unknown);
    std::swap(this->p, fresh.p);
    return *this;
  }
  CComQIPtr& operator=(T* pointer) noexcept { CComPtr<T>::operator=(pointer); return *this; }
};

}  // namespace ATL

#ifndef _ATL_NO_AUTOMATIC_NAMESPACE
using namespace ATL;
#endif

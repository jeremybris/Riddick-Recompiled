#pragma once
// Linux: the few Windows and Direct3D names the renderers' shared code and the Vulkan renderer are written with,
// so that code reads the same on both. Windows has them from its SDK and does not include this.
#ifndef _WIN32
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "gpu/dxgi_format.h"

// as DXC's WinAdapter.h has them, which spirv.cpp includes beside this: long is 64 bit here, nothing stores one
typedef long LONG;
typedef unsigned int UINT;

struct RECT {
    LONG left;
    LONG top;
    LONG right;
    LONG bottom;
};

// d3dcommon.h's values
enum D3D_PRIMITIVE_TOPOLOGY {
    D3D_PRIMITIVE_TOPOLOGY_UNDEFINED = 0,
    D3D_PRIMITIVE_TOPOLOGY_POINTLIST = 1,
    D3D_PRIMITIVE_TOPOLOGY_LINELIST = 2,
    D3D_PRIMITIVE_TOPOLOGY_LINESTRIP = 3,
    D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST = 4,
    D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP = 5,
};

// compiled shader code: a counted buffer with ID3DBlob's calls, made with one reference
class ID3DBlob {
public:
    explicit ID3DBlob(size_t bytes) : data_(bytes) {}
    unsigned long AddRef() { return ++refs_; }
    unsigned long Release() {
        unsigned long left = --refs_;
        if (!left) delete this;
        return left;
    }
    void* GetBufferPointer() { return data_.data(); }
    size_t GetBufferSize() { return data_.size(); }

private:
    ~ID3DBlob() = default;
    std::atomic<unsigned long> refs_{1};
    std::vector<uint8_t> data_;
};

namespace Microsoft::WRL {

// the part of WRL's ComPtr this code uses, for anything with AddRef and Release
template <class T>
class ComPtr {
public:
    ComPtr() = default;
    ComPtr(std::nullptr_t) {}
    ComPtr(T* p) : p_(p) {
        if (p_) p_->AddRef();
    }
    ComPtr(const ComPtr& o) : ComPtr(o.p_) {}
    ComPtr(ComPtr&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    ~ComPtr() { Reset(); }
    ComPtr& operator=(const ComPtr& o) {
        ComPtr(o).Swap(*this);
        return *this;
    }
    ComPtr& operator=(ComPtr&& o) noexcept {
        ComPtr(std::move(o)).Swap(*this);
        return *this;
    }
    void Swap(ComPtr& o) noexcept {
        T* p = p_;
        p_ = o.p_;
        o.p_ = p;
    }
    T* Get() const { return p_; }
    T* operator->() const { return p_; }
    explicit operator bool() const { return p_ != nullptr; }
    void Reset() {
        if (T* p = p_) {
            p_ = nullptr;
            p->Release();
        }
    }
    // takes over a reference the caller holds
    void Attach(T* p) {
        Reset();
        p_ = p;
    }
    T** GetAddressOf() { return &p_; }
    T** ReleaseAndGetAddressOf() {
        Reset();
        return &p_;
    }
    T** operator&() { return ReleaseAndGetAddressOf(); }

private:
    T* p_ = nullptr;
};

}  // namespace Microsoft::WRL
#endif

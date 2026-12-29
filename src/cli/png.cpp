// SPDX-License-Identifier: GPL-3.0-or-later

#include "cli/png.h"

#include <windows.h>
#include <wincodec.h>

namespace idw::png {
namespace {

template <typename T>
struct Held {
  T* p = nullptr;
  ~Held() {
    if (p) p->Release();
  }
  T* operator->() const { return p; }
};

}  // namespace

bool write(const wchar_t* file, uint32_t width, uint32_t height, const void* pixels) {
  static const HRESULT ready = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(ready)) return false;
  Held<IWICImagingFactory> factory;
  Held<IWICStream> stream;
  Held<IWICBitmap> bitmap;
  Held<IWICBitmapEncoder> encoder;
  Held<IWICBitmapFrameEncode> frame;
  const UINT row = width * 4;
  WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
  return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                                    reinterpret_cast<void**>(&factory.p))) &&
         SUCCEEDED(factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGR, row, row * height,
                                                   static_cast<BYTE*>(const_cast<void*>(pixels)), &bitmap.p)) &&
         SUCCEEDED(factory->CreateStream(&stream.p)) && SUCCEEDED(stream->InitializeFromFilename(file, GENERIC_WRITE)) &&
         SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder.p)) &&
         SUCCEEDED(encoder->Initialize(stream.p, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame.p, nullptr)) &&
         SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(width, height)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
         SUCCEEDED(frame->WriteSource(bitmap.p, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

}  // namespace idw::png

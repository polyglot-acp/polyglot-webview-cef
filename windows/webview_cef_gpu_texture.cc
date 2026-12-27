// Modified by Polyglot Contributors (2026) from hlwhl/webview_cef (Apache-2.0):
// Cross-process zero-copy GPU texture receiver (ADR 0017 Phase 1).
// ZERO CEF dependency — compiled into the thin webview_cef_plugin.dll.

#include "webview_cef_gpu_texture.h"

#include "../common/cef_ipc_protocol.h"

#include <flutter_windows.h>

#include <iostream>

namespace webview_cef {

using Microsoft::WRL::ComPtr;

namespace {

FlutterDesktopPixelFormat ToFlutterFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      return kFlutterDesktopPixelFormatRGBA8888;
    default:
      return kFlutterDesktopPixelFormatBGRA8888;
  }
}

struct TextureHolder {
  ComPtr<ID3D11Texture2D> texture;
};

}  // namespace

std::shared_ptr<RemoteGpuTextureRenderer> RemoteGpuTextureRenderer::Create(
    FlutterDesktopTextureRegistrarRef registrar) {
  std::shared_ptr<RemoteGpuTextureRenderer> renderer(
      new RemoteGpuTextureRenderer(registrar));
  renderer->RegisterWithSelf(renderer);
  return renderer;
}

RemoteGpuTextureRenderer::RemoteGpuTextureRenderer(
    FlutterDesktopTextureRegistrarRef registrar)
    : registrar_(registrar) {
  const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1,
                                      D3D_FEATURE_LEVEL_11_0};
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 flags, levels, ARRAYSIZE(levels),
                                 D3D11_SDK_VERSION, &device, nullptr, &context);
  if (FAILED(hr)) {
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                           levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                           &device, nullptr, &context);
  }
  if (SUCCEEDED(hr) && device && SUCCEEDED(device.As(&device_)) && device_) {
    context_ = context;
    use_gpu_surface_ = true;
  } else {
    device_.Reset();
    context_.Reset();
    use_gpu_surface_ = false;
  }
}

void RemoteGpuTextureRenderer::RegisterWithSelf(
    std::shared_ptr<RemoteGpuTextureRenderer> self) {
  if (!registrar_) return;

  reg_holder_ =
      new std::shared_ptr<RemoteGpuTextureRenderer>(std::move(self));

  FlutterDesktopTextureInfo info = {};
  if (use_gpu_surface_) {
    info.type = kFlutterDesktopGpuSurfaceTexture;
    info.gpu_surface_config.struct_size =
        sizeof(FlutterDesktopGpuSurfaceTextureConfig);
    info.gpu_surface_config.type =
        kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle;
    info.gpu_surface_config.user_data = reg_holder_;
    info.gpu_surface_config.callback =
        [](size_t width, size_t height,
           void* user_data) -> const FlutterDesktopGpuSurfaceDescriptor* {
      auto* holder =
          static_cast<std::shared_ptr<RemoteGpuTextureRenderer>*>(user_data);
      return (*holder)->ObtainGpuDescriptor(width, height);
    };
  } else {
    info.type = kFlutterDesktopPixelBufferTexture;
    info.pixel_buffer_config.user_data = reg_holder_;
    info.pixel_buffer_config.callback =
        [](size_t width, size_t height,
           void* user_data) -> const FlutterDesktopPixelBuffer* {
      auto* holder =
          static_cast<std::shared_ptr<RemoteGpuTextureRenderer>*>(user_data);
      return (*holder)->CopyPixelBuffer(width, height);
    };
  }

  texture_id_ =
      FlutterDesktopTextureRegistrarRegisterExternalTexture(registrar_, &info);
  if (texture_id_ == 0) {
    delete reg_holder_;
    reg_holder_ = nullptr;
  }
}

RemoteGpuTextureRenderer::~RemoteGpuTextureRenderer() {
  for (uint32_t i = 0; i < kRingSize; ++i) {
    ring_mutex_[i].Reset();
    ring_[i].Reset();
  }
  bridge_tex_.Reset();
  bridge_shared_handle_ = nullptr;
}

void RemoteGpuTextureRenderer::unregister() {
  FlutterDesktopTextureRegistrarRef registrar = nullptr;
  int64_t tid = 0;
  std::shared_ptr<RemoteGpuTextureRenderer>* holder = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (unregistered_) return;
    unregistered_ = true;
    registrar = registrar_;
    tid = texture_id_;
    holder = reg_holder_;
    reg_holder_ = nullptr;
    for (uint32_t i = 0; i < kRingSize; ++i) {
      ring_mutex_[i].Reset();
      ring_[i].Reset();
    }
    bridge_tex_.Reset();
    bridge_shared_handle_ = nullptr;
  }

  if (registrar && tid != 0) {
    FlutterDesktopTextureRegistrarUnregisterExternalTexture(
        registrar, tid,
        [](void* user_data) {
          delete static_cast<std::shared_ptr<RemoteGpuTextureRenderer>*>(
              user_data);
        },
        holder);
  } else if (holder != nullptr) {
    delete holder;
  }
}

bool RemoteGpuTextureRenderer::EnsureBridgeTextureLocked(UINT width,
                                                         UINT height,
                                                         DXGI_FORMAT format) {
  if (!device_ || width == 0 || height == 0) {
    return false;
  }
  if (bridge_tex_ && tex_width_ == width && tex_height_ == height &&
      tex_format_ == format) {
    return true;
  }
  bridge_tex_.Reset();
  bridge_shared_handle_ = nullptr;

  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;

  HRESULT hr = device_->CreateTexture2D(&desc, nullptr, &bridge_tex_);
  if (FAILED(hr) || !bridge_tex_) {
    if (!bridge_error_logged_) {
      bridge_error_logged_ = true;
      std::cerr << "webview_cef: CreateTexture2D bridge failed (0x" << std::hex
                << hr << ", " << std::dec << width << "x" << height << ")."
                << std::endl;
    }
    return false;
  }

  ComPtr<IDXGIResource> dxgi_resource;
  hr = bridge_tex_.As(&dxgi_resource);
  if (SUCCEEDED(hr) && dxgi_resource) {
    hr = dxgi_resource->GetSharedHandle(&bridge_shared_handle_);
  }
  if (FAILED(hr) || !bridge_shared_handle_) {
    if (!bridge_error_logged_) {
      bridge_error_logged_ = true;
      std::cerr << "webview_cef: GetSharedHandle failed (0x" << std::hex << hr
                << ")." << std::endl;
    }
    bridge_tex_.Reset();
    bridge_shared_handle_ = nullptr;
    return false;
  }

  tex_width_ = width;
  tex_height_ = height;
  tex_format_ = format;
  flutter_format_ = ToFlutterFormat(format);
  return true;
}

bool RemoteGpuTextureRenderer::registerSharedSurface(HANDLE child_process,
                                                     uint32_t slot_index,
                                                     uint64_t child_nt_handle) {
  if (!use_gpu_surface_ || !device_ || child_process == nullptr ||
      slot_index >= kRingSize || child_nt_handle == 0) {
    return false;
  }

  HANDLE local_handle = nullptr;
  const HANDLE remote_handle =
      reinterpret_cast<HANDLE>(static_cast<uintptr_t>(child_nt_handle));
  if (!DuplicateHandle(child_process, remote_handle, GetCurrentProcess(),
                       &local_handle, 0, FALSE, DUPLICATE_SAME_ACCESS) ||
      local_handle == nullptr) {
    if (!dup_error_logged_) {
      dup_error_logged_ = true;
      std::cerr << "webview_cef: DuplicateHandle failed (err="
                << GetLastError() << ")." << std::endl;
    }
    return false;
  }

  ComPtr<ID3D11Texture2D> opened;
  const HRESULT hr =
      device_->OpenSharedResource1(local_handle, IID_PPV_ARGS(&opened));
  // Always close the duplicated NT handle immediately after OpenSharedResource1
  // retains an internal kernel reference on the D3D11 texture.
  CloseHandle(local_handle);

  if (FAILED(hr) || !opened) {
    if (!open_error_logged_) {
      open_error_logged_ = true;
      std::cerr << "webview_cef: OpenSharedResource1 failed (0x" << std::hex
                << hr << ")." << std::endl;
    }
    return false;
  }

  ComPtr<IDXGIKeyedMutex> keyed_mutex;
  const HRESULT km_hr = opened.As(&keyed_mutex);
  if (FAILED(km_hr) || !keyed_mutex) {
    if (!open_error_logged_) {
      open_error_logged_ = true;
      std::cerr << "webview_cef: QueryInterface(IDXGIKeyedMutex) failed (0x"
                << std::hex << km_hr << ")." << std::endl;
    }
    return false;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (unregistered_) {
    return false;
  }
  ring_[slot_index] = std::move(opened);
  ring_mutex_[slot_index] = std::move(keyed_mutex);
  return true;
}

void RemoteGpuTextureRenderer::onFrameReady(uint32_t slot_index) {
  if (slot_index >= kRingSize) return;
  bool should_notify = false;
  int64_t tid = 0;
  FlutterDesktopTextureRegistrarRef registrar = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (unregistered_ || !use_gpu_surface_ || !device_ || !context_ ||
        !ring_[slot_index] || !ring_mutex_[slot_index]) {
      return;
    }
    const HRESULT acq_hr = ring_mutex_[slot_index]->AcquireSync(0, 16);
    if (acq_hr != S_OK) {
      return;
    }
    D3D11_TEXTURE2D_DESC src_desc = {};
    ring_[slot_index]->GetDesc(&src_desc);
    if (EnsureBridgeTextureLocked(src_desc.Width, src_desc.Height,
                                  src_desc.Format)) {
      context_->CopyResource(bridge_tex_.Get(), ring_[slot_index].Get());
      context_->Flush();
      should_notify = (registrar_ != nullptr && texture_id_ != 0);
      tid = texture_id_;
      registrar = registrar_;
    }
    ring_mutex_[slot_index]->ReleaseSync(0);
  }
  if (should_notify) {
    FlutterDesktopTextureRegistrarMarkExternalTextureFrameAvailable(registrar,
                                                                    tid);
  }
}

void RemoteGpuTextureRenderer::onSoftwareFrame(const uint8_t* bgra,
                                               uint32_t width,
                                               uint32_t height) {
  if (bgra == nullptr || width == 0 || height == 0) return;
  bool should_notify = false;
  int64_t tid = 0;
  FlutterDesktopTextureRegistrarRef registrar = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (unregistered_) return;

    if (use_gpu_surface_ && device_ && context_) {
      if (!EnsureBridgeTextureLocked(width, height,
                                     DXGI_FORMAT_B8G8R8A8_UNORM)) {
        return;
      }
      context_->UpdateSubresource(bridge_tex_.Get(), 0, nullptr, bgra,
                                  width * 4u, 0);
      context_->Flush();
    } else {
      const size_t bytes =
          static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
      rgba_backing_.resize(bytes);
      ipc::SwapBgraToRgba(rgba_backing_.data(), bgra, static_cast<int>(width),
                          static_cast<int>(height));
      pixel_buffer_.buffer = rgba_backing_.data();
      pixel_buffer_.width = width;
      pixel_buffer_.height = height;
      pixel_buffer_.release_context = nullptr;
      pixel_buffer_.release_callback = nullptr;
    }

    should_notify = (registrar_ != nullptr && texture_id_ != 0);
    tid = texture_id_;
    registrar = registrar_;
  }
  if (should_notify) {
    FlutterDesktopTextureRegistrarMarkExternalTextureFrameAvailable(registrar,
                                                                    tid);
  }
}

const FlutterDesktopGpuSurfaceDescriptor*
RemoteGpuTextureRenderer::ObtainGpuDescriptor(size_t /*width*/,
                                              size_t /*height*/) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (unregistered_ || !bridge_tex_ || !bridge_shared_handle_ ||
      tex_width_ == 0 || tex_height_ == 0) {
    return nullptr;
  }
  auto* holder = new TextureHolder{bridge_tex_};
  descriptor_ = {};
  descriptor_.struct_size = sizeof(FlutterDesktopGpuSurfaceDescriptor);
  descriptor_.handle = bridge_shared_handle_;
  descriptor_.width = descriptor_.visible_width = tex_width_;
  descriptor_.height = descriptor_.visible_height = tex_height_;
  descriptor_.format = flutter_format_;
  descriptor_.release_callback = [](void* release_context) {
    delete static_cast<TextureHolder*>(release_context);
  };
  descriptor_.release_context = holder;
  return &descriptor_;
}

const FlutterDesktopPixelBuffer* RemoteGpuTextureRenderer::CopyPixelBuffer(
    size_t /*width*/, size_t /*height*/) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (unregistered_ || pixel_buffer_.buffer == nullptr) {
    return nullptr;
  }
  return &pixel_buffer_;
}

}  // namespace webview_cef

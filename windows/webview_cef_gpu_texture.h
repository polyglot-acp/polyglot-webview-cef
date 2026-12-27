// Modified by Polyglot Contributors (2026) from hlwhl/webview_cef (Apache-2.0):
// Cross-process zero-copy GPU texture receiver (ADR 0017 Phase 1).
// ZERO CEF dependency — compiled into the thin webview_cef_plugin.dll.

#ifndef WEBVIEW_CEF_GPU_TEXTURE_H
#define WEBVIEW_CEF_GPU_TEXTURE_H

#include <flutter_texture_registrar.h>

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace webview_cef {

// Receives cross-process GPU shared surfaces from webview_cef_host.exe via
// DuplicateHandle + OpenSharedResource1 (once per resize) and GPU-copies the
// signalled ring slot into Flutter/ANGLE's legacy DXGI shared bridge texture
// on FrameReady. Also supports SoftwareFrame fallback (via UpdateSubresource on
// D3D11 or a Flutter pixel buffer if D3D11 is unavailable).
class RemoteGpuTextureRenderer {
 public:
  static constexpr uint32_t kRingSize = 2;

  static std::shared_ptr<RemoteGpuTextureRenderer> Create(
      FlutterDesktopTextureRegistrarRef registrar);

  ~RemoteGpuTextureRenderer();

  RemoteGpuTextureRenderer(const RemoteGpuTextureRenderer&) = delete;
  RemoteGpuTextureRenderer& operator=(const RemoteGpuTextureRenderer&) = delete;

  int64_t textureId() const { return texture_id_; }
  bool isValid() const { return texture_id_ != 0; }

  // Duplicates |child_nt_handle| from |child_process|, opens it once via
  // OpenSharedResource1, immediately closes the duplicated local handle, and
  // caches the opened ID3D11Texture2D in ring_[slot_index].
  bool registerSharedSurface(HANDLE child_process, uint32_t slot_index,
                             uint32_t width, uint32_t height,
                             DXGI_FORMAT format, uint64_t child_nt_handle);

  // GPU-copies ring_[slot_index] into the ANGLE bridge texture, flushes, and
  // marks the external Flutter texture frame available.
  void onFrameReady(uint32_t slot_index, uint32_t width, uint32_t height,
                    uint32_t format);

  // Software fallback frame delivery (BGRA bytes).
  void onSoftwareFrame(const uint8_t* bgra, uint32_t width, uint32_t height);

  // Unregisters the texture from Flutter and releases GPU resources.
  // Safe to call multiple times.
  void unregister();

 private:
  explicit RemoteGpuTextureRenderer(
      FlutterDesktopTextureRegistrarRef registrar);
  void RegisterWithSelf(std::shared_ptr<RemoteGpuTextureRenderer> self);

  const FlutterDesktopGpuSurfaceDescriptor* ObtainGpuDescriptor(size_t width,
                                                                size_t height);
  const FlutterDesktopPixelBuffer* CopyPixelBuffer(size_t width, size_t height);
  bool EnsureBridgeTextureLocked(UINT width, UINT height, DXGI_FORMAT format);

  FlutterDesktopTextureRegistrarRef registrar_ = nullptr;
  int64_t texture_id_ = 0;
  bool use_gpu_surface_ = false;
  bool unregistered_ = false;

  // Heap-allocated self-reference keeping this renderer alive until Flutter's
  // raster thread finishes unregistering the external texture.
  std::shared_ptr<RemoteGpuTextureRenderer>* reg_holder_ = nullptr;

  Microsoft::WRL::ComPtr<ID3D11Device1> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> ring_[kRingSize];
  Microsoft::WRL::ComPtr<ID3D11Texture2D> bridge_tex_;
  HANDLE bridge_shared_handle_ = nullptr;

  UINT tex_width_ = 0;
  UINT tex_height_ = 0;
  DXGI_FORMAT tex_format_ = DXGI_FORMAT_B8G8R8A8_UNORM;
  FlutterDesktopPixelFormat flutter_format_ =
      kFlutterDesktopPixelFormatBGRA8888;
  FlutterDesktopGpuSurfaceDescriptor descriptor_ = {};

  // Fallback CPU pixel buffer (only allocated if D3D11 creation failed).
  FlutterDesktopPixelBuffer pixel_buffer_ = {};
  std::vector<uint8_t> rgba_backing_;

  bool dup_error_logged_ = false;
  bool open_error_logged_ = false;
  bool bridge_error_logged_ = false;
  std::mutex mutex_;
};

}  // namespace webview_cef

#endif  // WEBVIEW_CEF_GPU_TEXTURE_H

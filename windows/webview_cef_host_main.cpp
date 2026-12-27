// Copyright (c) 2026 Polyglot Contributors (Apache-2.0).
// Out-of-process CEF browser host executable (ADR 0017 Phase 1).
//
// This executable is the ONLY Windows binary linking libcef.dll and
// libcef_dll_wrapper. It serves the thin Flutter plugin over a full-duplex
// overlapped Win32 Named Pipe and streams zero-copy frames via a 2-slot
// D3D11 SHARED_NTHANDLE texture ring.

#include "../common/cef_ipc_protocol.h"
#include "../common/webview_plugin.h"
#include "webview_cef_ipc_pipe.h"

#include <include/base/cef_callback.h>
#include <include/cef_app.h>
#include <include/wrapper/cef_closure_task.h>

#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
namespace ipc = webview_cef::ipc;

// Compile-time Contract SoT check: IPC key constants must match CEF headers.
static_assert(ipc::kKeyEventRawKeyDown == KEYEVENT_RAWKEYDOWN);
static_assert(ipc::kKeyEventKeyDown == KEYEVENT_KEYDOWN);
static_assert(ipc::kKeyEventKeyUp == KEYEVENT_KEYUP);
static_assert(ipc::kKeyEventChar == KEYEVENT_CHAR);
static_assert(ipc::kEventFlagNone == EVENTFLAG_NONE);
static_assert(ipc::kEventFlagCapsLockOn == EVENTFLAG_CAPS_LOCK_ON);
static_assert(ipc::kEventFlagShiftDown == EVENTFLAG_SHIFT_DOWN);
static_assert(ipc::kEventFlagControlDown == EVENTFLAG_CONTROL_DOWN);
static_assert(ipc::kEventFlagAltDown == EVENTFLAG_ALT_DOWN);
static_assert(ipc::kEventFlagLeftMouseButton == EVENTFLAG_LEFT_MOUSE_BUTTON);
static_assert(ipc::kEventFlagMiddleMouseButton == EVENTFLAG_MIDDLE_MOUSE_BUTTON);
static_assert(ipc::kEventFlagRightMouseButton == EVENTFLAG_RIGHT_MOUSE_BUTTON);
static_assert(ipc::kEventFlagCommandDown == EVENTFLAG_COMMAND_DOWN);
static_assert(ipc::kEventFlagNumLockOn == EVENTFLAG_NUM_LOCK_ON);
static_assert(ipc::kEventFlagIsKeyPad == EVENTFLAG_IS_KEY_PAD);
static_assert(ipc::kEventFlagIsLeft == EVENTFLAG_IS_LEFT);
static_assert(ipc::kEventFlagIsRight == EVENTFLAG_IS_RIGHT);
static_assert(ipc::kEventFlagAltGrDown == EVENTFLAG_ALTGR_DOWN);

struct WValueDeleter {
  void operator()(WValue* v) const {
    if (v != nullptr) {
      webview_value_unref(v);
    }
  }
};
using WValuePtr = std::shared_ptr<WValue>;

WValuePtr WrapWValue(WValue* raw) {
  return WValuePtr(raw, WValueDeleter{});
}

// Parse `--ipc-pipe=<name>` from the raw Windows command line without
// requiring shell32.lib.
std::wstring ParseIpcPipeArg(const wchar_t* cmdline) {
  if (cmdline == nullptr) return {};
  const std::wstring prefix = L"--ipc-pipe=";
  std::wstring s(cmdline);
  size_t pos = s.find(prefix);
  if (pos == std::wstring::npos) return {};
  pos += prefix.size();
  if (pos >= s.size()) return {};
  if (s[pos] == L'"') {
    ++pos;
    size_t end = s.find(L'"', pos);
    if (end == std::wstring::npos) return s.substr(pos);
    return s.substr(pos, end - pos);
  }
  size_t end = pos;
  while (end < s.size() && s[end] != L' ' && s[end] != L'\t') {
    ++end;
  }
  return s.substr(pos, end - pos);
}

std::wstring Utf8ToWide(const std::string& utf8) {
  if (utf8.empty()) return {};
  const int needed = MultiByteToWideChar(
      CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0) return {};
  std::wstring out(static_cast<size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                      &out[0], needed);
  return out;
}

// Shared D3D11 device inside the CEF host process (reused across all tabs).
class HostD3D11Device {
 public:
  bool EnsureInitialized() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (initialized_) return device_ != nullptr;
    initialized_ = true;

    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1,
                                        D3D_FEATURE_LEVEL_11_0};
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   flags, levels, ARRAYSIZE(levels),
                                   D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) {
      hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                             levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &dev,
                             nullptr, &ctx);
    }
    if (FAILED(hr) || !dev) {
      std::cerr << "webview_cef_host: D3D11CreateDevice failed (0x" << std::hex
                << hr << ")" << std::endl;
      return false;
    }
    if (FAILED(dev.As(&device_)) || !device_) {
      device_.Reset();
      return false;
    }
    context_ = ctx;
    return true;
  }

  std::mutex& mutex() { return mutex_; }
  ID3D11Device1* device() const { return device_.Get(); }
  ID3D11DeviceContext* context() const { return context_.Get(); }

  void Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    context_.Reset();
    device_.Reset();
    initialized_ = false;
  }

 private:
  std::mutex mutex_;
  bool initialized_ = false;
  ComPtr<ID3D11Device1> device_;
  ComPtr<ID3D11DeviceContext> context_;
};

// 2-slot cross-process GPU texture ring (ADR 0017 Section 3).
class HostGpuTexture : public webview_cef::WebviewTexture {
 public:
  static constexpr uint32_t kRingSize = 2;

  HostGpuTexture(HostD3D11Device* d3d, ipc::WinNamedPipeTransport* pipe,
                 int64_t slot_id)
      : d3d_(d3d), pipe_(pipe) {
    textureId = slot_id;
  }

  ~HostGpuTexture() override { ReleaseRing(); }

  void onAcceleratedFrame(const void* sharedHandle, int width, int height,
                          int format) override {
    if (sharedHandle == nullptr || pipe_ == nullptr || !pipe_->IsOpen() ||
        browserId <= 0) {
      return;
    }
    if (!d3d_ || !d3d_->EnsureInitialized()) {
      return;
    }

    std::lock_guard<std::mutex> lock(d3d_->mutex());
    ID3D11Device1* dev = d3d_->device();
    ID3D11DeviceContext* ctx = d3d_->context();
    if (!dev || !ctx) return;

    ComPtr<ID3D11Texture2D> cef_tex;
    HANDLE raw_handle = reinterpret_cast<HANDLE>(const_cast<void*>(sharedHandle));
    HRESULT hr = dev->OpenSharedResource1(raw_handle, IID_PPV_ARGS(&cef_tex));
    if (FAILED(hr) || !cef_tex) {
      hr = dev->OpenSharedResource(raw_handle, IID_PPV_ARGS(&cef_tex));
    }
    if (FAILED(hr) || !cef_tex) {
      if (!open_error_logged_) {
        open_error_logged_ = true;
        std::cerr << "webview_cef_host: OpenSharedResource1 failed (0x"
                  << std::hex << hr << ")" << std::endl;
      }
      return;
    }

    D3D11_TEXTURE2D_DESC src_desc = {};
    cef_tex->GetDesc(&src_desc);
    if (src_desc.Width == 0 || src_desc.Height == 0) {
      return;
    }

    if (!EnsureRingLocked(dev, src_desc.Width, src_desc.Height,
                          src_desc.Format)) {
      return;
    }

    const uint32_t slot = next_slot_;
    next_slot_ = (next_slot_ + 1u) % kRingSize;

    ctx->CopyResource(ring_tex_[slot].Get(), cef_tex.Get());
    ctx->Flush();

    ipc::FrameReadyMsg msg;
    msg.browserId = static_cast<int32_t>(browserId);
    msg.slotIndex = slot;
    msg.width = src_desc.Width;
    msg.height = src_desc.Height;
    msg.format = static_cast<uint32_t>(format);
    pipe_->WriteFrame(ipc::EncodeFrameReady(msg));
  }

  void onFrame(const void* buffer, int width, int height) override {
    if (buffer == nullptr || width <= 0 || height <= 0 || pipe_ == nullptr ||
        !pipe_->IsOpen() || browserId <= 0) {
      return;
    }
    pipe_->WriteFrame(ipc::EncodeSoftwareFrame(
        static_cast<int32_t>(browserId), static_cast<uint32_t>(width),
        static_cast<uint32_t>(height), buffer));
  }

 private:
  void ReleaseRing() {
    for (uint32_t i = 0; i < kRingSize; ++i) {
      ring_tex_[i].Reset();
      if (nt_handle_[i] != nullptr) {
        CloseHandle(nt_handle_[i]);
        nt_handle_[i] = nullptr;
      }
    }
    width_ = 0;
    height_ = 0;
    format_ = DXGI_FORMAT_UNKNOWN;
  }

  bool EnsureRingLocked(ID3D11Device1* dev, UINT width, UINT height,
                        DXGI_FORMAT format) {
    if (ring_tex_[0] && ring_tex_[1] && width_ == width && height_ == height &&
        format_ == format) {
      return true;
    }
    ReleaseRing();

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags =
        D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

    for (uint32_t i = 0; i < kRingSize; ++i) {
      HRESULT hr = dev->CreateTexture2D(&desc, nullptr, &ring_tex_[i]);
      if (FAILED(hr) || !ring_tex_[i]) {
        if (!ring_error_logged_) {
          ring_error_logged_ = true;
          std::cerr << "webview_cef_host: CreateTexture2D ring slot " << i
                    << " failed (0x" << std::hex << hr << ")" << std::endl;
        }
        ReleaseRing();
        return false;
      }
      ComPtr<IDXGIResource1> dxgi_res;
      hr = ring_tex_[i].As(&dxgi_res);
      if (SUCCEEDED(hr) && dxgi_res) {
        hr = dxgi_res->CreateSharedHandle(
            nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
            nullptr, &nt_handle_[i]);
      }
      if (FAILED(hr) || nt_handle_[i] == nullptr) {
        if (!ring_error_logged_) {
          ring_error_logged_ = true;
          std::cerr << "webview_cef_host: CreateSharedHandle slot " << i
                    << " failed (0x" << std::hex << hr << ")" << std::endl;
        }
        ReleaseRing();
        return false;
      }
    }

    width_ = width;
    height_ = height;
    format_ = format;

    for (uint32_t i = 0; i < kRingSize; ++i) {
      ipc::SurfaceRegisterMsg reg;
      reg.browserId = static_cast<int32_t>(browserId);
      reg.slotIndex = i;
      reg.width = width;
      reg.height = height;
      reg.dxgiFormat = static_cast<uint32_t>(format);
      reg.childNtHandle =
          static_cast<uint64_t>(reinterpret_cast<uintptr_t>(nt_handle_[i]));
      pipe_->WriteFrame(ipc::EncodeSurfaceRegister(reg));
    }
    return true;
  }

  HostD3D11Device* d3d_ = nullptr;
  ipc::WinNamedPipeTransport* pipe_ = nullptr;
  ComPtr<ID3D11Texture2D> ring_tex_[kRingSize];
  HANDLE nt_handle_[kRingSize] = {nullptr, nullptr};
  UINT width_ = 0;
  UINT height_ = 0;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  uint32_t next_slot_ = 0;
  bool open_error_logged_ = false;
  bool ring_error_logged_ = false;
};

// ---- Visibility-gated VSync driver -----------------------------------------
// Runs IDXGIOutput::WaitForVBlank ONLY while host_visible is true. When the
// browser panel is hidden, the thread parks on vsync_cv with 0% CPU and zero
// VBlank wakeups.

struct VsyncState {
  std::mutex mutex;
  std::condition_variable cv;
  bool running = false;
  bool visible = true;
  std::thread thread;
  std::shared_ptr<webview_cef::WebviewPlugin> plugin;

  static ComPtr<IDXGIOutput> AcquirePrimaryDxgiOutput() {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return nullptr;
    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapters1(0, &adapter))) return nullptr;
    ComPtr<IDXGIOutput> output;
    if (FAILED(adapter->EnumOutputs(0, &output))) return nullptr;
    return output;
  }

  static UINT QueryRefreshIntervalMs() {
    DEVMODEW dm = {};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) &&
        dm.dmDisplayFrequency > 1) {
      return (std::max)(UINT(1), UINT(1000 / dm.dmDisplayFrequency));
    }
    return 16;
  }

  void Start(std::shared_ptr<webview_cef::WebviewPlugin> target_plugin) {
    std::lock_guard<std::mutex> lock(mutex);
    if (running) return;
    plugin = std::move(target_plugin);
    running = true;
    thread = std::thread([this]() { ThreadProc(); });
  }

  void SetVisible(bool is_visible) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      visible = is_visible;
    }
    cv.notify_all();
  }

  void Stop() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!running) return;
      running = false;
    }
    cv.notify_all();
    if (thread.joinable()) {
      thread.join();
    }
    std::lock_guard<std::mutex> lock(mutex);
    plugin.reset();
  }

 private:
  void ThreadProc() {
    ComPtr<IDXGIOutput> output = AcquirePrimaryDxgiOutput();
    const UINT fallback_ms = QueryRefreshIntervalMs();
    while (true) {
      std::shared_ptr<webview_cef::WebviewPlugin> current_plugin;
      {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this]() { return !running || visible; });
        if (!running) break;
        current_plugin = plugin;
      }

      if (output) {
        if (FAILED(output->WaitForVBlank())) {
          output.Reset();
        }
      }
      if (!output) {
        std::this_thread::sleep_for(std::chrono::milliseconds(fallback_ms));
        output = AcquirePrimaryDxgiOutput();
      }

      {
        std::lock_guard<std::mutex> lock(mutex);
        if (!running || !visible) continue;
      }
      if (current_plugin) {
        current_plugin->tickBeginFrame();
      }
    }
  }
};

// Connects the Named Pipe client to the parent plugin's server instance.
HANDLE ConnectToParentPipe(const std::wstring& pipe_name) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (true) {
    HANDLE h = CreateFileW(pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED,
                           nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      return h;
    }
    const DWORD err = GetLastError();
    if (err != ERROR_PIPE_BUSY && err != ERROR_FILE_NOT_FOUND) {
      return INVALID_HANDLE_VALUE;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return INVALID_HANDLE_VALUE;
    }
    if (err == ERROR_PIPE_BUSY) {
      WaitNamedPipeW(pipe_name.c_str(), 200);
    } else {
      Sleep(20);
    }
  }
}

}  // namespace

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE /*prev*/,
                      _In_ wchar_t* /*command_line*/, int /*show_command*/) {
  // 1. CEF subprocess entry point: when CEF spawns GPU/Renderer/Network/Utility
  //    children from this exe (via browser_subprocess_path), CefExecuteProcess
  //    handles them and returns >= 0 immediately.
  CefMainArgs main_args(instance);
  const int sub_exit = webview_cef::initCEFProcesses(main_args);
  if (sub_exit >= 0) {
    return sub_exit;
  }

  // 2. Parse --ipc-pipe=<name> passed by the parent Flutter plugin.
  const std::wstring pipe_name = ParseIpcPipeArg(GetCommandLineW());
  if (pipe_name.empty()) {
    return 1;
  }

  // 3. Point CEF's browser_subprocess_path to this executable so all Chromium
  //    child processes launch from webview_cef_host.exe.
  wchar_t self_path[MAX_PATH] = {};
  const DWORD self_len = GetModuleFileNameW(nullptr, self_path, MAX_PATH);
  if (self_len > 0 && self_len < MAX_PATH) {
    webview_cef::setWinBrowserSubprocessPath(std::wstring(self_path, self_len));
  }

  // 4. Connect to the parent's Named Pipe.
  HANDLE raw_pipe = ConnectToParentPipe(pipe_name);
  if (raw_pipe == INVALID_HANDLE_VALUE) {
    return 2;
  }

  ipc::WinNamedPipeTransport pipe;
  if (!pipe.Attach(raw_pipe)) {
    return 3;
  }

  HostD3D11Device d3d_device;
  VsyncState vsync;
  auto plugin = std::make_shared<webview_cef::WebviewPlugin>();
  std::atomic<int64_t> next_host_slot_id{1};

  plugin->setInvokeMethodFunc([&pipe](std::string method, WValue* arguments) {
    if (pipe.IsOpen()) {
      pipe.WriteFrame(ipc::EncodeEventInvoke(method, arguments));
    }
  });

  plugin->setCreateTextureFunc([&d3d_device, &pipe, &next_host_slot_id]() {
    const int64_t slot_id = next_host_slot_id.fetch_add(1);
    return std::static_pointer_cast<webview_cef::WebviewTexture>(
        std::make_shared<HostGpuTexture>(&d3d_device, &pipe, slot_id));
  });

  // Main thread task queue: CefInitialize() and CefShutdown() MUST run on the
  // same thread (this main thread) when multi_threaded_message_loop == true.
  std::mutex main_mutex;
  std::condition_variable main_cv;
  std::deque<std::function<void()>> main_tasks;
  bool shutdown_requested = false;

  auto post_main = [&](std::function<void()> task) {
    {
      std::lock_guard<std::mutex> lock(main_mutex);
      main_tasks.push_back(std::move(task));
    }
    main_cv.notify_one();
  };

  auto request_shutdown = [&]() {
    {
      std::lock_guard<std::mutex> lock(main_mutex);
      shutdown_requested = true;
    }
    main_cv.notify_one();
  };

  // Helper to send a MethodResult reply over the pipe.
  auto send_method_result = [&pipe](uint32_t req_id, int status,
                                    WValue* value) {
    if (pipe.IsOpen()) {
      pipe.WriteFrame(
          ipc::EncodeMethodResult(req_id, static_cast<int32_t>(status), value));
    }
  };

  // Reader thread: reads IPC frames from the parent plugin and dispatches them.
  std::thread reader_thread([&]() {
    ipc::Opcode opcode = ipc::Opcode::Shutdown;
    std::vector<uint8_t> payload;

    while (pipe.ReadFrame(opcode, payload)) {
      switch (opcode) {
        case ipc::Opcode::MethodCall: {
          uint32_t req_id = 0;
          std::string method;
          WValue* raw_args = nullptr;
          if (!ipc::DecodeMethodCall(payload.data(), payload.size(), req_id,
                                     method, raw_args)) {
            continue;
          }
          WValuePtr args = WrapWValue(raw_args);

          if (method == "init") {
            post_main([&, req_id, args]() {
              plugin->HandleMethodCall(
                  "init", args.get(),
                  [&send_method_result, &vsync, &plugin, req_id](int ret,
                                                                 WValue* resp) {
                    if (ret > 0 && webview_cef::isCefRuntimeInitialized()) {
                      vsync.Start(plugin);
                    }
                    send_method_result(req_id, ret, resp);
                  });
            });
          } else if (method == "quit") {
            send_method_result(req_id, 1, nullptr);
            request_shutdown();
            return;
          } else if (method == "setVisible") {
            bool visible = true;
            if (args &&
                webview_value_get_type(args.get()) == Webview_Value_Type_Bool) {
              visible = webview_value_get_bool(args.get());
            }
            vsync.SetVisible(visible);
            if (webview_cef::isCefRuntimeInitialized()) {
              CefPostTask(TID_UI, base::BindOnce(
                                      [](std::shared_ptr<webview_cef::WebviewPlugin> p,
                                         bool v) { p->setHostVisible(v); },
                                      plugin, visible));
            }
            send_method_result(req_id, 1, nullptr);
          } else if (method == "hasNativeKeySupport") {
            WValue* ret_val = webview_value_new_bool(true);
            send_method_result(req_id, 1, ret_val);
            webview_value_unref(ret_val);
          } else {
            if (!webview_cef::isCefRuntimeInitialized()) {
              WValue* err = webview_value_new_string("CEF is not initialized");
              send_method_result(req_id, -1, err);
              webview_value_unref(err);
              continue;
            }
            CefPostTask(
                TID_UI,
                base::BindOnce(
                    [](std::shared_ptr<webview_cef::WebviewPlugin> p,
                       std::string m, WValuePtr a,
                       std::function<void(int, WValue*)> cb) {
                      p->HandleMethodCall(std::move(m), a.get(), std::move(cb));
                    },
                    plugin, std::move(method), std::move(args),
                    [&send_method_result, req_id](int ret, WValue* resp) {
                      send_method_result(req_id, ret, resp);
                    }));
          }
          break;
        }

        case ipc::Opcode::KeyEvent: {
          ipc::KeyEventMsg msg;
          if (!ipc::DecodeKeyEvent(payload.data(), payload.size(), msg)) {
            continue;
          }
          if (!webview_cef::isCefRuntimeInitialized()) continue;
          CefKeyEvent ev;
          ev.type = static_cast<cef_key_event_type_t>(msg.type);
          ev.modifiers = msg.modifiers;
          ev.windows_key_code = msg.winKeyCode;
          ev.native_key_code = msg.nativeKeyCode;
          ev.is_system_key = msg.isSystemKey;
          ev.character = static_cast<char16_t>(msg.character);
          ev.unmodified_character = static_cast<char16_t>(msg.unmodifiedChar);
          CefPostTask(TID_UI,
                      base::BindOnce(
                          [](std::shared_ptr<webview_cef::WebviewPlugin> p,
                             CefKeyEvent k) { p->sendKeyEvent(k); },
                          plugin, ev));
          break;
        }

        case ipc::Opcode::ImeEvent: {
          ipc::ImeEventMsg msg;
          if (!ipc::DecodeImeEvent(payload.data(), payload.size(), msg)) {
            continue;
          }
          if (!webview_cef::isCefRuntimeInitialized()) continue;
          std::wstring wide_text = Utf8ToWide(msg.utf8Text);
          CefPostTask(
              TID_UI,
              base::BindOnce(
                  [](std::shared_ptr<webview_cef::WebviewPlugin> p,
                     uint8_t action, int cursor, std::wstring text) {
                    if (action == ipc::kImeActionSetComposition) {
                      p->imeSetCompositionNative(text, cursor);
                    } else if (action == ipc::kImeActionCommitText) {
                      p->imeCommitTextNative(text);
                    } else if (action == ipc::kImeActionFinishComposition) {
                      p->imeFinishCompositionNative();
                    }
                  },
                  plugin, msg.action, static_cast<int>(msg.cursor),
                  std::move(wide_text)));
          break;
        }

        case ipc::Opcode::HostVisibility: {
          ipc::HostVisibilityMsg msg;
          if (!ipc::DecodeHostVisibility(payload.data(), payload.size(), msg)) {
            continue;
          }
          const bool visible = msg.visible != 0;
          vsync.SetVisible(visible);
          if (webview_cef::isCefRuntimeInitialized()) {
            CefPostTask(TID_UI,
                        base::BindOnce(
                            [](std::shared_ptr<webview_cef::WebviewPlugin> p,
                               bool v) { p->setHostVisible(v); },
                            plugin, visible));
          }
          break;
        }

        case ipc::Opcode::Shutdown: {
          request_shutdown();
          return;
        }

        default:
          break;
      }
    }

    // Pipe EOF or broken pipe: parent disconnected -> exit cleanly.
    request_shutdown();
  });

  // Main thread loop: execute main-thread tasks (init) until shutdown.
  while (true) {
    std::function<void()> task;
    {
      std::unique_lock<std::mutex> lock(main_mutex);
      main_cv.wait(lock,
                   [&]() { return shutdown_requested || !main_tasks.empty(); });
      if (!main_tasks.empty()) {
        task = std::move(main_tasks.front());
        main_tasks.pop_front();
      } else if (shutdown_requested) {
        break;
      }
    }
    if (task) {
      task();
    }
  }

  // Graceful teardown sequence:
  // 1. Stop VSync immediately so no new BeginFrames are posted.
  vsync.Stop();

  // 2. Close all browsers on CEF's UI thread and wait for the UI task to run.
  if (webview_cef::isCefRuntimeInitialized()) {
    HANDLE closed_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (closed_event) {
      CefPostTask(TID_UI,
                  base::BindOnce(
                      [](std::shared_ptr<webview_cef::WebviewPlugin> p,
                         HANDLE ev) {
                        p->uninitCallback();
                        p->closeAllBrowsers(true);
                        SetEvent(ev);
                      },
                      plugin, closed_event));
      WaitForSingleObject(closed_event, 1000);
      CloseHandle(closed_event);
    } else {
      plugin->uninitCallback();
      plugin->closeAllBrowsers(true);
    }
    // Give Chromium a brief window to flush browser close tasks before
    // CefShutdown().
    Sleep(50);
  }

  // 3. Release plugin + D3D11 textures before CefShutdown().
  plugin.reset();
  d3d_device.Reset();

  // 4. Shut down CEF on the same main thread that ran CefInitialize().
  webview_cef::stopCEF();

  // 5. Unblock and join the IPC reader thread, then close the pipe.
  pipe.Cancel();
  if (reader_thread.joinable()) {
    reader_thread.join();
  }
  pipe.Close();
  return 0;
}

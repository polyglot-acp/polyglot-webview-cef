// Modified by Polyglot Contributors (2026) from hlwhl/webview_cef (Apache-2.0):
// Thin zero-CEF Windows plugin bridging Flutter to out-of-process
// webview_cef_host.exe (ADR 0017 Phase 1).

#ifndef FLUTTER_PLUGIN_WEBVIEW_CEF_PLUGIN_H_
#define FLUTTER_PLUGIN_WEBVIEW_CEF_PLUGIN_H_

#include "../common/cef_ipc_protocol.h"
#include "webview_cef_gpu_texture.h"
#include "webview_cef_ipc_pipe.h"

#include <flutter/method_channel.h>
#include <flutter/plugin_registrar_windows.h>

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace webview_cef {

class WebviewCefPlugin : public flutter::Plugin {
 public:
  static void RegisterWithRegistrar(FlutterDesktopPluginRegistrarRef registrar);
  static void handleMessageProc(HWND hwnd, UINT message, WPARAM wparam,
                                LPARAM lparam);

  WebviewCefPlugin();
  virtual ~WebviewCefPlugin();

  WebviewCefPlugin(const WebviewCefPlugin&) = delete;
  WebviewCefPlugin& operator=(const WebviewCefPlugin&) = delete;

  // O(1) local focus/IME queries used by ImeSubclassProc & handleMessageProc.
  bool isAnyBrowserFocused();
  bool isEditableFocused();

  void sendKeyEvent(const ipc::KeyEventMsg& ev);
  void sendImeEvent(uint8_t action, int32_t cursor,
                    const std::string& utf8_text);

 private:
  struct PendingCall {
    std::string method;
    std::shared_ptr<flutter::MethodResult<flutter::EncodableValue>> result;
  };

  struct BrowserFocusState {
    bool isFocused = false;
    bool editableFocused = false;
  };

  void HandleMethodCall(
      const flutter::MethodCall<flutter::EncodableValue>& method_call,
      std::shared_ptr<flutter::MethodResult<flutter::EncodableValue>> result);

  bool EnsureHostStarted(std::string& error_out);
  void ShutdownHostSync();
  void ReaderThreadProc(HANDLE child_process);

  int64_t AllocateTextureForBrowser(int browser_id);
  void ReleaseTextureAndFocus(int browser_id);
  void ClearAllTexturesAndFocus();
  void FailAllPendingCalls(const std::string& code, const std::string& message);
  void PostToUiThread(std::function<void()> task);

  FlutterDesktopTextureRegistrarRef m_textureRegistrar = nullptr;
  std::unique_ptr<flutter::MethodChannel<flutter::EncodableValue>> m_channel;
  HWND m_hwnd = nullptr;

  std::shared_ptr<std::atomic<bool>> alive_ =
      std::make_shared<std::atomic<bool>>(true);

  // Serializes host start / shutdown lifecycle transitions.
  std::mutex lifecycle_mutex_;
  std::thread shutdown_thread_;

  // Protects IPC transport state, pending calls, local textures, and focus map.
  std::mutex state_mutex_;
  ipc::WinNamedPipeTransport pipe_;
  HANDLE h_child_process_ = nullptr;
  HANDLE h_job_ = nullptr;
  std::thread reader_thread_;
  bool host_running_ = false;
  bool intentional_shutdown_ = false;
  bool last_host_visible_ = true;

  std::atomic<uint32_t> next_req_id_{1};
  std::unordered_map<uint32_t, PendingCall> pending_calls_;
  std::unordered_map<int, std::shared_ptr<RemoteGpuTextureRenderer>> textures_;
  std::unordered_map<int, BrowserFocusState> focus_states_;
};

}  // namespace webview_cef

#endif  // FLUTTER_PLUGIN_WEBVIEW_CEF_PLUGIN_H_

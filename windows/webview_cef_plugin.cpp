// Modified by Polyglot Contributors (2026) from hlwhl/webview_cef (Apache-2.0):
// Thin zero-CEF Windows plugin managing out-of-process webview_cef_host.exe
// via Named Pipe IPC, Win32 Job Object containment, and cross-process GPU
// texture sharing (ADR 0017 Phase 1).

#include "webview_cef_plugin.h"
#include "webview_cef_keyevent.h"

#include <windows.h>
#include <bcrypt.h>
#include <commctrl.h>
#include <imm.h>
#include <sddl.h>

#include <flutter/method_channel.h>
#include <flutter/plugin_registrar_windows.h>
#include <flutter/standard_method_codec.h>
#include <flutter_windows.h>

#include <atomic>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace webview_cef {

namespace {

constexpr UINT_PTR kImeSubclassId = 1;
constexpr UINT kMsgRunUiTask = WM_APP + 0x4345;

// UI-thread-only map from Flutter view HWND to active plugin instance.
std::unordered_map<HWND, WebviewCefPlugin*> g_hwndPlugins;
// Tracks HWNDs whose active OS IME composition started while a CEF editable
// node had focus (UI-thread only).
std::unordered_set<HWND> g_cefNativeComposingHwnds;

std::wstring GenerateRandomPipeToken() {
  uint8_t bytes[16] = {};
  const NTSTATUS status = BCryptGenRandom(
      nullptr, bytes, static_cast<ULONG>(sizeof(bytes)),
      BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (status < 0) {
    return {};
  }
  static constexpr wchar_t kHex[] = L"0123456789abcdef";
  std::wstring out;
  out.reserve(32);
  for (uint8_t b : bytes) {
    out.push_back(kHex[(b >> 4) & 0x0Fu]);
    out.push_back(kHex[b & 0x0Fu]);
  }
  return out;
}

std::string WideToUtf8(const std::wstring& wide) {
  if (wide.empty()) return {};
  const int needed = WideCharToMultiByte(
      CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0,
      nullptr, nullptr);
  if (needed <= 0) return {};
  std::string out(static_cast<size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                      &out[0], needed, nullptr, nullptr);
  return out;
}

std::wstring LocateHostExecutable() {
  HMODULE h_self = nullptr;
  if (!GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(&LocateHostExecutable), &h_self) ||
      h_self == nullptr) {
    return {};
  }
  wchar_t module_path[MAX_PATH] = {};
  const DWORD len = GetModuleFileNameW(h_self, module_path, MAX_PATH);
  if (len == 0 || len >= MAX_PATH) {
    return {};
  }
  std::wstring dir(module_path, len);
  const size_t slash = dir.find_last_of(L"\\/");
  if (slash == std::wstring::npos) {
    return L"webview_cef_host.exe";
  }
  return dir.substr(0, slash + 1) + L"webview_cef_host.exe";
}

flutter::EncodableValue EncodeWValueToFlValue(WValue* args) {
  if (args == nullptr) {
    return flutter::EncodableValue();
  }
  switch (webview_value_get_type(args)) {
    case Webview_Value_Type_Bool:
      return flutter::EncodableValue(webview_value_get_bool(args));
    case Webview_Value_Type_Int:
      return flutter::EncodableValue(webview_value_get_int(args));
    case Webview_Value_Type_Float:
      return flutter::EncodableValue(
          static_cast<double>(webview_value_get_float(args)));
    case Webview_Value_Type_Double:
      return flutter::EncodableValue(webview_value_get_double(args));
    case Webview_Value_Type_String: {
      const char* s = webview_value_get_string(args);
      return flutter::EncodableValue(s != nullptr ? std::string(s)
                                                  : std::string());
    }
    case Webview_Value_Type_Uint8_List: {
      const uint8_t* data = webview_value_get_uint8_list(args);
      const size_t len = webview_value_get_len(args);
      return flutter::EncodableValue(
          len > 0 ? std::vector<uint8_t>(data, data + len)
                  : std::vector<uint8_t>());
    }
    case Webview_Value_Type_Int32_List: {
      const int32_t* data = webview_value_get_int32_list(args);
      const size_t len = webview_value_get_len(args);
      return flutter::EncodableValue(
          len > 0 ? std::vector<int32_t>(data, data + len)
                  : std::vector<int32_t>());
    }
    case Webview_Value_Type_Int64_List: {
      const int64_t* data = webview_value_get_int64_list(args);
      const size_t len = webview_value_get_len(args);
      return flutter::EncodableValue(
          len > 0 ? std::vector<int64_t>(data, data + len)
                  : std::vector<int64_t>());
    }
    case Webview_Value_Type_Float_List: {
      const float* data = webview_value_get_float_list(args);
      const size_t len = webview_value_get_len(args);
      return flutter::EncodableValue(
          len > 0 ? std::vector<float>(data, data + len)
                  : std::vector<float>());
    }
    case Webview_Value_Type_Double_List: {
      const double* data = webview_value_get_double_list(args);
      const size_t len = webview_value_get_len(args);
      return flutter::EncodableValue(
          len > 0 ? std::vector<double>(data, data + len)
                  : std::vector<double>());
    }
    case Webview_Value_Type_List: {
      flutter::EncodableList ret;
      const size_t len = webview_value_get_len(args);
      ret.reserve(len);
      for (size_t i = 0; i < len; ++i) {
        ret.push_back(
            EncodeWValueToFlValue(webview_value_get_list_value(args, i)));
      }
      return ret;
    }
    case Webview_Value_Type_Map: {
      flutter::EncodableMap ret;
      const size_t len = webview_value_get_len(args);
      for (size_t i = 0; i < len; ++i) {
        ret[EncodeWValueToFlValue(webview_value_get_key(args, i))] =
            EncodeWValueToFlValue(webview_value_get_value(args, i));
      }
      return ret;
    }
    default:
      return flutter::EncodableValue();
  }
}

WValue* EncodeFlValueToWValue(const flutter::EncodableValue* args,
                              bool top_level = true) {
  if (args == nullptr || args->IsNull()) {
    return top_level ? nullptr : webview_value_new_null();
  }
  if (const auto* b = std::get_if<bool>(args)) {
    return webview_value_new_bool(*b);
  }
  if (const auto* i32 = std::get_if<int32_t>(args)) {
    return webview_value_new_int(*i32);
  }
  if (const auto* i64 = std::get_if<int64_t>(args)) {
    return webview_value_new_int(*i64);
  }
  if (const auto* d = std::get_if<double>(args)) {
    return webview_value_new_double(*d);
  }
  if (const auto* s = std::get_if<std::string>(args)) {
    return webview_value_new_string(s->c_str());
  }
  if (const auto* list = std::get_if<std::vector<uint8_t>>(args)) {
    static const uint8_t kEmpty = 0;
    return webview_value_new_uint8_list(
        list->empty() ? &kEmpty : list->data(), list->size());
  }
  if (const auto* list = std::get_if<std::vector<int32_t>>(args)) {
    static const int32_t kEmpty = 0;
    return webview_value_new_int32_list(
        list->empty() ? &kEmpty : list->data(), list->size());
  }
  if (const auto* list = std::get_if<std::vector<int64_t>>(args)) {
    static const int64_t kEmpty = 0;
    return webview_value_new_int64_list(
        list->empty() ? &kEmpty : list->data(), list->size());
  }
  if (const auto* list = std::get_if<std::vector<float>>(args)) {
    static const float kEmpty = 0.0f;
    return webview_value_new_float_list(
        list->empty() ? &kEmpty : list->data(), list->size());
  }
  if (const auto* list = std::get_if<std::vector<double>>(args)) {
    static const double kEmpty = 0.0;
    return webview_value_new_double_list(
        list->empty() ? &kEmpty : list->data(), list->size());
  }
  if (const auto* list = std::get_if<flutter::EncodableList>(args)) {
    WValue* ret = webview_value_new_list();
    for (const auto& item : *list) {
      WValue* val = EncodeFlValueToWValue(&item, false);
      webview_value_append(ret, val);
      webview_value_unref(val);
    }
    return ret;
  }
  if (const auto* map = std::get_if<flutter::EncodableMap>(args)) {
    WValue* ret = webview_value_new_map();
    for (const auto& kv : *map) {
      WValue* k = EncodeFlValueToWValue(&kv.first, false);
      WValue* v = EncodeFlValueToWValue(&kv.second, false);
      webview_value_set(ret, k, v);
      webview_value_unref(k);
      webview_value_unref(v);
    }
    return ret;
  }
  return top_level ? nullptr : webview_value_new_null();
}

// Intercepts WM_IME_* before DefWindowProc when a CEF editable node has focus,
// and executes posted UI-thread tasks for MethodChannel / MethodResult replies.
LRESULT CALLBACK ImeSubclassProc(HWND hwnd, UINT message, WPARAM wparam,
                                 LPARAM lparam, UINT_PTR, DWORD_PTR) {
  if (message == kMsgRunUiTask) {
    auto* task = reinterpret_cast<std::function<void()>*>(lparam);
    if (task != nullptr) {
      (*task)();
      delete task;
    }
    return 0;
  }

  auto pit = g_hwndPlugins.find(hwnd);
  WebviewCefPlugin* plugin = pit != g_hwndPlugins.end() ? pit->second : nullptr;
  const bool cef_editable_focused =
      plugin != nullptr && plugin->isEditableFocused();

  switch (message) {
    case WM_IME_SETCONTEXT:
      if (!cef_editable_focused) {
        return DefSubclassProc(hwnd, message, wparam, lparam);
      }
      lparam &= ~ISC_SHOWUICOMPOSITIONWINDOW;
      return DefSubclassProc(hwnd, message, wparam, lparam);
    case WM_IME_STARTCOMPOSITION:
      if (!cef_editable_focused) {
        return DefSubclassProc(hwnd, message, wparam, lparam);
      }
      g_cefNativeComposingHwnds.insert(hwnd);
      return 0;
    case WM_IME_COMPOSITION: {
      if (!cef_editable_focused) {
        return DefSubclassProc(hwnd, message, wparam, lparam);
      }
      g_cefNativeComposingHwnds.insert(hwnd);
      HIMC imc = ImmGetContext(hwnd);
      if (imc) {
        if (lparam & GCS_RESULTSTR) {
          LONG bytes =
              ImmGetCompositionStringW(imc, GCS_RESULTSTR, nullptr, 0);
          if (bytes > 0) {
            std::wstring ws(static_cast<size_t>(bytes) / sizeof(wchar_t),
                            L'\0');
            ImmGetCompositionStringW(imc, GCS_RESULTSTR, &ws[0],
                                     static_cast<DWORD>(bytes));
            plugin->sendImeEvent(ipc::kImeActionCommitText, 0, WideToUtf8(ws));
          }
        }
        if (lparam & GCS_COMPSTR) {
          LONG bytes = ImmGetCompositionStringW(imc, GCS_COMPSTR, nullptr, 0);
          if (bytes > 0) {
            std::wstring ws(static_cast<size_t>(bytes) / sizeof(wchar_t),
                            L'\0');
            ImmGetCompositionStringW(imc, GCS_COMPSTR, &ws[0],
                                     static_cast<DWORD>(bytes));
            const int32_t cursor = static_cast<int32_t>(
                ImmGetCompositionStringW(imc, GCS_CURSORPOS, nullptr, 0));
            plugin->sendImeEvent(ipc::kImeActionSetComposition, cursor,
                                 WideToUtf8(ws));
          } else if (bytes == 0) {
            plugin->sendImeEvent(ipc::kImeActionSetComposition, 0, "");
          }
        }
        ImmReleaseContext(hwnd, imc);
      }
      return 0;
    }
    case WM_IME_ENDCOMPOSITION: {
      const bool was_cef_composing = g_cefNativeComposingHwnds.erase(hwnd) > 0;
      if (!was_cef_composing) {
        return DefSubclassProc(hwnd, message, wparam, lparam);
      }
      if (plugin != nullptr) {
        plugin->sendImeEvent(ipc::kImeActionFinishComposition, 0, "");
      }
      return 0;
    }
  }
  return DefSubclassProc(hwnd, message, wparam, lparam);
}

}  // namespace

void WebviewCefPlugin::RegisterWithRegistrar(
    FlutterDesktopPluginRegistrarRef registrar) {
  auto plugin = std::make_unique<WebviewCefPlugin>();
  plugin->m_textureRegistrar =
      FlutterDesktopRegistrarGetTextureRegistrar(registrar);
  auto* window_registrar =
      flutter::PluginRegistrarManager::GetInstance()
          ->GetRegistrar<flutter::PluginRegistrarWindows>(registrar);

  plugin->m_channel =
      std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
          window_registrar->messenger(), "webview_cef",
          &flutter::StandardMethodCodec::GetInstance());

  plugin->m_channel->SetMethodCallHandler(
      [plugin_pointer = plugin.get()](const auto& call, auto result) {
        plugin_pointer->HandleMethodCall(call, std::move(result));
      });

  plugin->m_hwnd =
      FlutterDesktopViewGetHWND(FlutterDesktopPluginRegistrarGetView(registrar));
  g_hwndPlugins[plugin->m_hwnd] = plugin.get();
  SetWindowSubclass(plugin->m_hwnd, ImeSubclassProc, kImeSubclassId, 0);

  window_registrar->AddPlugin(std::move(plugin));
}

WebviewCefPlugin::WebviewCefPlugin() = default;

WebviewCefPlugin::~WebviewCefPlugin() {
  alive_->store(false, std::memory_order_release);
  if (m_hwnd != nullptr) {
    g_cefNativeComposingHwnds.erase(m_hwnd);
    RemoveWindowSubclass(m_hwnd, ImeSubclassProc, kImeSubclassId);
    g_hwndPlugins.erase(m_hwnd);
  }
  if (shutdown_thread_.joinable()) {
    shutdown_thread_.join();
  }
  ShutdownHostSync();
}

void WebviewCefPlugin::PostToUiThread(std::function<void()> task) {
  if (!alive_->load(std::memory_order_acquire) || m_hwnd == nullptr) {
    return;
  }
  auto alive = alive_;
  auto* fn = new std::function<void()>(
      [alive = std::move(alive), task = std::move(task)]() {
        if (alive->load(std::memory_order_acquire)) {
          task();
        }
      });
  if (!PostMessageW(m_hwnd, kMsgRunUiTask, 0, reinterpret_cast<LPARAM>(fn))) {
    delete fn;
  }
}

bool WebviewCefPlugin::isAnyBrowserFocused() {
  std::lock_guard<std::mutex> lock(state_mutex_);
  for (const auto& kv : focus_states_) {
    if (kv.second.isFocused) {
      return true;
    }
  }
  return false;
}

bool WebviewCefPlugin::isEditableFocused() {
  std::lock_guard<std::mutex> lock(state_mutex_);
  for (const auto& kv : focus_states_) {
    if (kv.second.isFocused) {
      return kv.second.editableFocused;
    }
  }
  return false;
}

void WebviewCefPlugin::sendKeyEvent(const ipc::KeyEventMsg& ev) {
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!host_running_) return;
  }
  pipe_.WriteFrame(ipc::EncodeKeyEvent(ev));
}

void WebviewCefPlugin::sendImeEvent(uint8_t action, int32_t cursor,
                                    const std::string& utf8_text) {
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!host_running_) return;
  }
  ipc::ImeEventMsg msg;
  msg.action = action;
  msg.cursor = cursor;
  msg.utf8Text = utf8_text;
  pipe_.WriteFrame(ipc::EncodeImeEvent(msg));
}

int64_t WebviewCefPlugin::AllocateTextureForBrowser(int browser_id) {
  auto renderer = RemoteGpuTextureRenderer::Create(m_textureRegistrar);
  const int64_t tid = renderer ? renderer->textureId() : 0;
  std::shared_ptr<RemoteGpuTextureRenderer> previous;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto it = textures_.find(browser_id);
    if (it != textures_.end()) {
      previous = std::move(it->second);
    }
    textures_[browser_id] = std::move(renderer);
  }
  if (previous) {
    previous->unregister();
  }
  return tid;
}

void WebviewCefPlugin::ReleaseTextureAndFocus(int browser_id) {
  std::shared_ptr<RemoteGpuTextureRenderer> renderer;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto tit = textures_.find(browser_id);
    if (tit != textures_.end()) {
      renderer = std::move(tit->second);
      textures_.erase(tit);
    }
    focus_states_.erase(browser_id);
  }
  if (renderer) {
    renderer->unregister();
  }
}

void WebviewCefPlugin::ClearAllTexturesAndFocus() {
  std::vector<std::shared_ptr<RemoteGpuTextureRenderer>> to_release;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    to_release.reserve(textures_.size());
    for (auto& kv : textures_) {
      if (kv.second) {
        to_release.push_back(std::move(kv.second));
      }
    }
    textures_.clear();
    focus_states_.clear();
  }
  for (auto& r : to_release) {
    r->unregister();
  }
}

void WebviewCefPlugin::FailAllPendingCalls(const std::string& code,
                                           const std::string& message) {
  std::unordered_map<uint32_t, PendingCall> calls;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    calls.swap(pending_calls_);
  }
  if (calls.empty()) return;
  PostToUiThread([calls = std::move(calls), code, message]() {
    for (const auto& kv : calls) {
      if (kv.second.result) {
        kv.second.result->Error(code, message);
      }
    }
  });
}

bool WebviewCefPlugin::EnsureHostStarted(std::string& error_out) {
  std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);

  {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    if (host_running_) {
      return true;
    }
  }

  // Reap any previously exited host thread/handles cleanly before spawning.
  if (reader_thread_.joinable()) {
    reader_thread_.join();
  }
  pipe_.Close();
  {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    if (h_child_process_ != nullptr) {
      CloseHandle(h_child_process_);
      h_child_process_ = nullptr;
    }
    if (h_job_ != nullptr) {
      CloseHandle(h_job_);
      h_job_ = nullptr;
    }
  }

  const std::wstring host_exe = LocateHostExecutable();
  if (host_exe.empty() ||
      GetFileAttributesW(host_exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
    error_out = "webview_cef_host.exe not found next to webview_cef_plugin.dll";
    return false;
  }

  const std::wstring pipe_token = GenerateRandomPipeToken();
  if (pipe_token.empty()) {
    error_out = "BCryptGenRandom failed while generating IPC pipe name";
    return false;
  }
  const std::wstring pipe_name =
      L"\\\\.\\pipe\\polyglot_webview_cef_" + pipe_token;

  PSECURITY_DESCRIPTOR sd = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:(A;;GA;;;OW)", SDDL_REVISION_1, &sd, nullptr)) {
    error_out =
        "ConvertStringSecurityDescriptorToSecurityDescriptorW failed (" +
        std::to_string(GetLastError()) + ")";
    return false;
  }
  SECURITY_ATTRIBUTES sa = {};
  sa.nLength = sizeof(sa);
  sa.lpSecurityDescriptor = sd;
  sa.bInheritHandle = FALSE;

  HANDLE h_pipe = CreateNamedPipeW(
      pipe_name.c_str(),
      PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
          PIPE_REJECT_REMOTE_CLIENTS,
      1, 65536, 65536, 0, &sa);
  const DWORD pipe_err = GetLastError();
  LocalFree(sd);
  if (h_pipe == INVALID_HANDLE_VALUE) {
    error_out = "CreateNamedPipeW failed (" + std::to_string(pipe_err) + ")";
    return false;
  }

  HANDLE connect_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (connect_event == nullptr) {
    CloseHandle(h_pipe);
    error_out = "CreateEventW failed";
    return false;
  }

  OVERLAPPED connect_ov = {};
  connect_ov.hEvent = connect_event;
  BOOL connected_now = ConnectNamedPipe(h_pipe, &connect_ov);
  if (!connected_now) {
    const DWORD err = GetLastError();
    if (err == ERROR_PIPE_CONNECTED) {
      SetEvent(connect_event);
    } else if (err != ERROR_IO_PENDING) {
      CloseHandle(connect_event);
      CloseHandle(h_pipe);
      error_out = "ConnectNamedPipe failed (" + std::to_string(err) + ")";
      return false;
    }
  }

  // Create Job Object with KILL_ON_JOB_CLOSE so webview_cef_host.exe and its
  // entire Chromium child tree die immediately if the parent process crashes.
  HANDLE h_job = CreateJobObjectW(nullptr, nullptr);
  if (h_job != nullptr) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(h_job, JobObjectExtendedLimitInformation,
                                 &jeli, sizeof(jeli))) {
      CloseHandle(h_job);
      h_job = nullptr;
    }
  }

  std::wstring cmdline = L"\"" + host_exe + L"\" --ipc-pipe=" + pipe_name;
  std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
  cmd_buf.push_back(L'\0');

  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi = {};
  const DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW;
  if (!CreateProcessW(host_exe.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE,
                      flags, nullptr, nullptr, &si, &pi)) {
    const DWORD err = GetLastError();
    if (h_job != nullptr) CloseHandle(h_job);
    CancelIoEx(h_pipe, &connect_ov);
    CloseHandle(connect_event);
    CloseHandle(h_pipe);
    error_out = "CreateProcessW(webview_cef_host.exe) failed (" +
                std::to_string(err) + ")";
    return false;
  }

  if (h_job != nullptr) {
    if (!AssignProcessToJobObject(h_job, pi.hProcess)) {
      std::cerr << "webview_cef: AssignProcessToJobObject failed ("
                << GetLastError() << ")" << std::endl;
    }
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);

  // Wait for either the host to connect to the pipe or exit prematurely.
  HANDLE wait_handles[2] = {connect_event, pi.hProcess};
  const DWORD wait_res =
      WaitForMultipleObjects(2, wait_handles, FALSE, 10000);
  DWORD transferred = 0;
  bool pipe_connected = false;
  if (wait_res == WAIT_OBJECT_0) {
    if (GetOverlappedResult(h_pipe, &connect_ov, &transferred, FALSE) ||
        GetLastError() == ERROR_PIPE_CONNECTED) {
      pipe_connected = true;
    }
  }
  if (!pipe_connected) {
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CancelIoEx(h_pipe, &connect_ov);
    CloseHandle(connect_event);
    CloseHandle(h_pipe);
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hProcess);
    if (h_job != nullptr) CloseHandle(h_job);
    error_out = wait_res == WAIT_OBJECT_0 + 1
                    ? ("webview_cef_host.exe exited early with code " +
                       std::to_string(exit_code))
                    : "Timed out waiting for webview_cef_host.exe IPC pipe";
    return false;
  }
  CloseHandle(connect_event);

  ULONG client_pid = 0;
  if (!GetNamedPipeClientProcessId(h_pipe, &client_pid) ||
      client_pid != pi.dwProcessId) {
    CloseHandle(h_pipe);
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hProcess);
    if (h_job != nullptr) CloseHandle(h_job);
    error_out = "Named pipe client PID mismatch or verification failed";
    return false;
  }

  if (!pipe_.Attach(h_pipe)) {
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hProcess);
    if (h_job != nullptr) CloseHandle(h_job);
    error_out = "Failed to initialize Named Pipe transport";
    return false;
  }

  bool initial_visible = true;
  {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    h_child_process_ = pi.hProcess;
    h_job_ = h_job;
    host_running_ = true;
    intentional_shutdown_ = false;
    initial_visible = last_host_visible_;
  }

  reader_thread_ =
      std::thread(&WebviewCefPlugin::ReaderThreadProc, this, pi.hProcess);

  if (!initial_visible) {
    pipe_.WriteFrame(ipc::EncodeHostVisibility(false));
  }
  return true;
}

void WebviewCefPlugin::ShutdownHostSync() {
  std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);

  HANDLE child = nullptr;
  bool was_running = false;
  {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    was_running = host_running_;
    intentional_shutdown_ = true;
    host_running_ = false;
    child = h_child_process_;
  }

  if (was_running) {
    pipe_.WriteFrame(ipc::EncodeShutdown());
  }

  if (child != nullptr) {
    const DWORD wait = WaitForSingleObject(child, 2000);
    if (wait != WAIT_OBJECT_0) {
      TerminateProcess(child, 1);
      WaitForSingleObject(child, 500);
    }
  }

  pipe_.Cancel();
  if (reader_thread_.joinable()) {
    reader_thread_.join();
  }
  pipe_.Close();

  {
    std::lock_guard<std::mutex> state_lock(state_mutex_);
    if (h_child_process_ != nullptr) {
      CloseHandle(h_child_process_);
      h_child_process_ = nullptr;
    }
    if (h_job_ != nullptr) {
      CloseHandle(h_job_);
      h_job_ = nullptr;
    }
    intentional_shutdown_ = false;
  }

  ClearAllTexturesAndFocus();
  FailAllPendingCalls("host_shutdown", "CEF host shut down");
}

void WebviewCefPlugin::ReaderThreadProc(HANDLE child_process) {
  ipc::Opcode opcode = ipc::Opcode::Shutdown;
  std::vector<uint8_t> payload;

  while (pipe_.ReadFrame(opcode, payload)) {
    switch (opcode) {
      case ipc::Opcode::MethodResult: {
        uint32_t req_id = 0;
        int32_t status = 0;
        WValue* raw_val = nullptr;
        if (!ipc::DecodeMethodResult(payload.data(), payload.size(), req_id,
                                     status, raw_val)) {
          continue;
        }
        std::shared_ptr<WValue> val_guard(
            raw_val, [](WValue* v) { if (v) webview_value_unref(v); });

        PendingCall call;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          auto it = pending_calls_.find(req_id);
          if (it == pending_calls_.end()) {
            continue;
          }
          call = std::move(it->second);
          pending_calls_.erase(it);
        }

        if (call.method == "create" && status > 0 && raw_val != nullptr &&
            webview_value_get_type(raw_val) == Webview_Value_Type_List &&
            webview_value_get_len(raw_val) >= 1) {
          const int browser_id = static_cast<int>(
              webview_value_get_int(webview_value_get_list_value(raw_val, 0)));
          const int64_t local_tid = AllocateTextureForBrowser(browser_id);
          flutter::EncodableList rewritten;
          rewritten.push_back(
              flutter::EncodableValue(static_cast<int64_t>(browser_id)));
          rewritten.push_back(flutter::EncodableValue(local_tid));
          PostToUiThread([res = std::move(call.result),
                          val = flutter::EncodableValue(std::move(rewritten))]() {
            if (res) res->Success(val);
          });
        } else {
          flutter::EncodableValue fl_val = EncodeWValueToFlValue(raw_val);
          PostToUiThread([res = std::move(call.result), status,
                          val = std::move(fl_val)]() {
            if (!res) return;
            if (status > 0) {
              res->Success(val);
            } else if (status < 0) {
              res->Error("error", "error", val);
            } else {
              res->NotImplemented();
            }
          });
        }
        break;
      }

      case ipc::Opcode::EventInvoke: {
        std::string method;
        WValue* raw_args = nullptr;
        if (!ipc::DecodeEventInvoke(payload.data(), payload.size(), method,
                                    raw_args)) {
          continue;
        }
        std::shared_ptr<WValue> args_guard(
            raw_args, [](WValue* v) { if (v) webview_value_unref(v); });

        if (method == "onPopupBrowserCreated" && raw_args != nullptr &&
            webview_value_get_type(raw_args) == Webview_Value_Type_Map) {
          WValue* b_val = webview_value_get_by_string(raw_args, "browserId");
          if (b_val != nullptr &&
              webview_value_get_type(b_val) == Webview_Value_Type_Int) {
            const int browser_id =
                static_cast<int>(webview_value_get_int(b_val));
            const int64_t local_tid = AllocateTextureForBrowser(browser_id);
            WValue* t_val = webview_value_new_int(local_tid);
            webview_value_set_string(raw_args, "textureId", t_val);
            webview_value_unref(t_val);
          }
        } else if (method == "onFocusedNodeChangeMessage" &&
                   raw_args != nullptr &&
                   webview_value_get_type(raw_args) == Webview_Value_Type_Map) {
          WValue* b_val = webview_value_get_by_string(raw_args, "browserId");
          WValue* e_val = webview_value_get_by_string(raw_args, "editable");
          if (b_val != nullptr && e_val != nullptr) {
            const int browser_id =
                static_cast<int>(webview_value_get_int(b_val));
            const bool editable = webview_value_get_bool(e_val);
            std::lock_guard<std::mutex> lock(state_mutex_);
            focus_states_[browser_id].editableFocused = editable;
          }
        } else if (method == "onBrowserClosed" && raw_args != nullptr &&
                   webview_value_get_type(raw_args) == Webview_Value_Type_Map) {
          WValue* b_val = webview_value_get_by_string(raw_args, "browserId");
          if (b_val != nullptr) {
            const int browser_id =
                static_cast<int>(webview_value_get_int(b_val));
            ReleaseTextureAndFocus(browser_id);
          }
        }

        flutter::EncodableValue fl_args = EncodeWValueToFlValue(raw_args);
        PostToUiThread([this, method = std::move(method),
                        fl_args = std::move(fl_args)]() {
          if (m_channel) {
            m_channel->InvokeMethod(
                method, std::make_unique<flutter::EncodableValue>(fl_args));
          }
        });
        break;
      }

      case ipc::Opcode::SurfaceRegister: {
        ipc::SurfaceRegisterMsg msg;
        if (!ipc::DecodeSurfaceRegister(payload.data(), payload.size(), msg)) {
          continue;
        }
        std::shared_ptr<RemoteGpuTextureRenderer> renderer;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          auto it = textures_.find(static_cast<int>(msg.browserId));
          if (it != textures_.end()) {
            renderer = it->second;
          }
        }
        if (renderer) {
          renderer->registerSharedSurface(child_process, msg.slotIndex,
                                          msg.childNtHandle);
        }
        // Always ack after DuplicateHandle completes (even if
        // OpenSharedResource1 failed or the browser already closed) so the
        // host releases its NT handle without leaking or racing.
        ipc::SurfaceAckMsg ack;
        ack.browserId = msg.browserId;
        ack.childNtHandle = msg.childNtHandle;
        pipe_.WriteFrame(ipc::EncodeSurfaceAck(ack));
        break;
      }

      case ipc::Opcode::FrameReady: {
        ipc::FrameReadyMsg msg;
        if (!ipc::DecodeFrameReady(payload.data(), payload.size(), msg)) {
          continue;
        }
        std::shared_ptr<RemoteGpuTextureRenderer> renderer;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          auto it = textures_.find(static_cast<int>(msg.browserId));
          if (it != textures_.end()) {
            renderer = it->second;
          }
        }
        if (renderer) {
          renderer->onFrameReady(msg.slotIndex);
        }
        break;
      }

      case ipc::Opcode::SoftwareFrame: {
        int32_t browser_id = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        const uint8_t* bgra = nullptr;
        if (!ipc::DecodeSoftwareFrameHeader(payload.data(), payload.size(),
                                            browser_id, width, height, bgra)) {
          continue;
        }
        std::shared_ptr<RemoteGpuTextureRenderer> renderer;
        {
          std::lock_guard<std::mutex> lock(state_mutex_);
          auto it = textures_.find(static_cast<int>(browser_id));
          if (it != textures_.end()) {
            renderer = it->second;
          }
        }
        if (renderer) {
          renderer->onSoftwareFrame(bgra, width, height);
        }
        break;
      }

      default:
        break;
    }
  }

  // Pipe disconnected: distinguish intentional shutdown vs unexpected crash.
  bool unexpected = false;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!intentional_shutdown_) {
      unexpected = true;
      host_running_ = false;
    }
  }

  if (unexpected) {
    DWORD exit_code = 1;
    if (child_process != nullptr) {
      WaitForSingleObject(child_process, 500);
      GetExitCodeProcess(child_process, &exit_code);
    }
    ClearAllTexturesAndFocus();
    FailAllPendingCalls("host_exited",
                        "CEF host process exited unexpectedly");

    flutter::EncodableMap event_args;
    event_args[flutter::EncodableValue("exitCode")] =
        flutter::EncodableValue(static_cast<int64_t>(exit_code));

    PostToUiThread([this, event_args = std::move(event_args)]() {
      if (m_channel) {
        m_channel->InvokeMethod(
            "onHostExited",
            std::make_unique<flutter::EncodableValue>(event_args));
      }
    });
  }
}

void WebviewCefPlugin::HandleMethodCall(
    const flutter::MethodCall<flutter::EncodableValue>& method_call,
    std::shared_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  const std::string& method = method_call.method_name();
  const flutter::EncodableValue* args = method_call.arguments();

  // Answer native key capability locally without launching the host process.
  if (method == "hasNativeKeySupport") {
    result->Success(flutter::EncodableValue(true));
    return;
  }

  // Visibility gating -> sends HostVisibility IPC directly.
  if (method == "setVisible") {
    bool visible = true;
    if (args != nullptr) {
      if (const auto* b = std::get_if<bool>(args)) {
        visible = *b;
      }
    }
    bool running = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      last_host_visible_ = visible;
      running = host_running_;
    }
    if (running) {
      pipe_.WriteFrame(ipc::EncodeHostVisibility(visible));
    }
    result->Success();
    return;
  }

  // Repeatable quit -> shut down host off the UI thread so Flutter stays smooth
  // while guaranteeing the Dart Future resolves only after the host exits.
  if (method == "quit") {
    if (shutdown_thread_.joinable()) {
      shutdown_thread_.join();
    }
    shutdown_thread_ = std::thread([this, res = std::move(result)]() mutable {
      ShutdownHostSync();
      PostToUiThread([res = std::move(res)]() {
        if (res) res->Success();
      });
    });
    return;
  }

  // Lazily spawn webview_cef_host.exe on init (supporting repeated init->quit->init).
  if (method == "init") {
    if (shutdown_thread_.joinable()) {
      shutdown_thread_.join();
    }
    std::string err;
    if (!EnsureHostStarted(err)) {
      result->Error("host_start_failed", err);
      return;
    }
  }

  // Update O(1) local focus & texture state before forwarding.
  if (method == "setClientFocus" && args != nullptr) {
    if (const auto* list = std::get_if<flutter::EncodableList>(args)) {
      if (list->size() >= 2) {
        int browser_id = 0;
        if (const auto* i32 = std::get_if<int32_t>(&(*list)[0])) {
          browser_id = *i32;
        } else if (const auto* i64 = std::get_if<int64_t>(&(*list)[0])) {
          browser_id = static_cast<int>(*i64);
        }
        bool focused = false;
        if (const auto* b = std::get_if<bool>(&(*list)[1])) {
          focused = *b;
        }
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (focused) {
          for (auto& kv : focus_states_) {
            if (kv.first != browser_id) {
              kv.second.isFocused = false;
            }
          }
        }
        focus_states_[browser_id].isFocused = focused;
      }
    }
  } else if (method == "close" && args != nullptr) {
    int browser_id = 0;
    if (const auto* i32 = std::get_if<int32_t>(args)) {
      browser_id = *i32;
    } else if (const auto* i64 = std::get_if<int64_t>(args)) {
      browser_id = static_cast<int>(*i64);
    }
    if (browser_id > 0) {
      ReleaseTextureAndFocus(browser_id);
    }
  }

  // Forward MethodCall to webview_cef_host.exe.
  WValue* w_args = EncodeFlValueToWValue(args, true);
  const uint32_t req_id = next_req_id_.fetch_add(1);
  auto frame = ipc::EncodeMethodCall(req_id, method, w_args);
  if (w_args != nullptr) {
    webview_value_unref(w_args);
  }
  if (frame.empty()) {
    result->Error("ipc_encode_failed", "Failed to encode IPC request");
    return;
  }

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!host_running_) {
      if (method == "close" || method == "setClientFocus") {
        result->Success();
      } else {
        result->Error("not_initialized", "CEF host is not running");
      }
      return;
    }
    pending_calls_.emplace(req_id, PendingCall{method, result});
  }

  if (!pipe_.WriteFrame(frame)) {
    std::shared_ptr<flutter::MethodResult<flutter::EncodableValue>> failed;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      auto it = pending_calls_.find(req_id);
      if (it != pending_calls_.end()) {
        failed = std::move(it->second.result);
        pending_calls_.erase(it);
      }
    }
    if (failed) {
      failed->Error("ipc_write_failed", "Failed to send IPC request to CEF host");
    }
  }
}

void WebviewCefPlugin::handleMessageProc(HWND hwnd, UINT message, WPARAM wparam,
                                         LPARAM lparam) {
  switch (message) {
    case WM_SYSCHAR:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_CHAR: {
      auto pit = g_hwndPlugins.find(hwnd);
      if (pit != g_hwndPlugins.end() && pit->second != nullptr &&
          pit->second->isAnyBrowserFocused()) {
        ipc::KeyEventMsg key_event = getIpcKeyEvent(message, wparam, lparam);
        pit->second->sendKeyEvent(key_event);
      }
      break;
    }
    default:
      break;
  }
}

}  // namespace webview_cef

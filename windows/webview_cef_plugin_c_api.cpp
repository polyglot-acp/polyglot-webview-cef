#include "include/webview_cef/webview_cef_plugin_c_api.h"

#include "webview_cef_plugin.h"

void WebviewCefPluginCApiRegisterWithRegistrar(
    FlutterDesktopPluginRegistrarRef registrar) {
  webview_cef::WebviewCefPlugin::RegisterWithRegistrar(registrar);
}

// Backward-compatible no-op: CEF now runs exclusively inside the out-of-process
// webview_cef_host.exe helper (ADR 0017 Phase 1). Existing runners that still
// invoke initCEFProcesses(hInstance) continue to boot with zero libcef.dll load.
FLUTTER_PLUGIN_EXPORT int initCEFProcesses(HINSTANCE /*hInstance*/) {
  return -1;
}

FLUTTER_PLUGIN_EXPORT void handleWndProcForCEF(HWND hwnd, unsigned int message,
                                               unsigned __int64 wParam,
                                               __int64 lParam) {
  webview_cef::WebviewCefPlugin::handleMessageProc(hwnd, message, wParam,
                                                   lParam);
}

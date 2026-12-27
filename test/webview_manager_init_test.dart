// Modified by Polyglot Contributors (2026) from hlwhl/webview_cef (Apache-2.0):
// CefInitialize error-surfacing and initialization guard tests.

import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:webview_cef/webview_cef.dart';

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  const MethodChannel channel = MethodChannel('webview_cef');
  final List<MethodCall> calls = <MethodCall>[];

  setUp(() {
    calls.clear();
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, (MethodCall call) async => null);
  });

  tearDown(() {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, null);
  });

  /// Records the arguments the manager sends with 'init'.
  Future<dynamic> initArguments({String? userAgent, String? rootCachePath}) async {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, (MethodCall call) async {
      calls.add(call);
      return null;
    });
    await WebviewManager()
        .initialize(userAgent: userAgent, rootCachePath: rootCachePath);
    return calls.firstWhere((MethodCall call) => call.method == 'init').arguments;
  }

  test('init is sent without arguments when nothing is configured', () async {
    expect(await initArguments(), isNull);
  });

  test('init carries the user agent', () async {
    expect(await initArguments(userAgent: 'agent/1.0'),
        <String, String>{'userAgent': 'agent/1.0'});
  });

  test('init carries the root cache path', () async {
    expect(await initArguments(rootCachePath: '/tmp/webview_cef'),
        <String, String>{'rootCachePath': '/tmp/webview_cef'});
  });

  test('init carries both settings', () async {
    expect(
      await initArguments(userAgent: 'agent/1.0', rootCachePath: '/tmp/webview_cef'),
      <String, String>{'userAgent': 'agent/1.0', 'rootCachePath': '/tmp/webview_cef'},
    );
  });

  test('empty settings are left out', () async {
    expect(await initArguments(userAgent: '', rootCachePath: ''), isNull);
  });

  test('init carries CDP port, remoteAllowOrigins, and proxy settings', () async {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, (MethodCall call) async {
      calls.add(call);
      return null;
    });
    await WebviewManager().initialize(
      rootCachePath: '/tmp/polyglot-profile',
      remoteDebuggingPort: 9223,
      proxyServer: 'http://127.0.0.1:17891',
      proxyBypassList: 'localhost;127.0.0.1',
    );
    expect(
      calls.firstWhere((MethodCall call) => call.method == 'init').arguments,
      <String, String>{
        'rootCachePath': '/tmp/polyglot-profile',
        'remoteDebuggingPort': '9223',
        'proxyServer': 'http://127.0.0.1:17891',
        'proxyBypassList': 'localhost;127.0.0.1',
        'remoteAllowOrigins': '*',
      },
    );
  });

  test('init carries noProxyServer and respects allowRemoteOrigins=false', () async {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, (MethodCall call) async {
      calls.add(call);
      return null;
    });
    await WebviewManager().initialize(
      remoteDebuggingPort: 9225,
      noProxyServer: true,
      allowRemoteOrigins: false,
    );
    expect(
      calls.firstWhere((MethodCall call) => call.method == 'init').arguments,
      <String, String>{
        'remoteDebuggingPort': '9225',
        'noProxyServer': 'true',
      },
    );
  });

  test('normalizePointerScrollDelta negates both axes and maps Shift+Wheel to horizontal', () {
    expect(
      WebView.normalizePointerScrollDelta(const Offset(12, 40), shiftPressed: false),
      const Offset(-12, -40),
    );
    expect(
      WebView.normalizePointerScrollDelta(const Offset(0, 40), shiftPressed: true),
      const Offset(-40, 0),
    );
    expect(
      WebView.normalizePointerScrollDelta(const Offset(-15, 40), shiftPressed: true),
      const Offset(15, -40),
    );
  });

  test('onPopupBrowserCreated attaches live popup controller and onBrowserClosed notifies', () async {
    WebViewController? attached;
    String? attachedUrl;
    int? closedId;
    WebviewManager().onPopupBrowserCreated = (controller, url) {
      attached = controller;
      attachedUrl = url;
    };
    WebviewManager().onBrowserClosed = (id) {
      closedId = id;
    };
    addTearDown(() {
      WebviewManager().onPopupBrowserCreated = null;
      WebviewManager().onBrowserClosed = null;
    });

    await WebviewManager().methodCallhandler(
      const MethodCall('onPopupBrowserCreated', <String, Object>{
        'browserId': 42,
        'textureId': 7,
        'url': 'https://sso.internal.example/',
      }),
    );

    expect(attached, isNotNull);
    expect(attached!.value, isTrue);
    expect(attached!.browserId, 42);
    expect(attachedUrl, 'https://sso.internal.example/');

    await WebviewManager().methodCallhandler(
      const MethodCall('onBrowserClosed', <String, Object>{'browserId': 42}),
    );
    expect(closedId, 42);
  });

  test('setVisible forwards boolean and swallows MissingPluginException', () async {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, (MethodCall call) async {
      calls.add(call);
      return null;
    });

    await WebviewManager().setVisible(false);
    await WebviewManager().setVisible(true);
    expect(
      calls.where((c) => c.method == 'setVisible').map((c) => c.arguments).toList(),
      <Object?>[false, true],
    );

    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, (MethodCall call) async {
      throw MissingPluginException('unsupported');
    });
    await expectLater(WebviewManager().setVisible(false), completes);
  });

  test('quit resets state and allows repeatable initialize cycles', () async {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, (MethodCall call) async {
      calls.add(call);
      return null;
    });

    final manager = WebviewManager();
    await manager.initialize(rootCachePath: '/tmp/cef-cycle');
    expect(manager.value, isTrue);

    await manager.quit();
    expect(manager.value, isFalse);
    expect(calls.where((c) => c.method == 'quit').length, 1);

    // Calling quit again while already stopped is a safe no-op.
    await manager.quit();
    expect(calls.where((c) => c.method == 'quit').length, 1);

    // Subsequent initialize works cleanly.
    await manager.initialize(rootCachePath: '/tmp/cef-cycle');
    expect(manager.value, isTrue);
    expect(calls.where((c) => c.method == 'init').length, 2);
  });

  test('onHostExited clears webviews, resets value, and invokes callback', () async {
    int? observedCode;
    final manager = WebviewManager();
    manager.onHostExited = (int exitCode) {
      observedCode = exitCode;
    };
    addTearDown(() {
      manager.onHostExited = null;
    });

    await manager.initialize();
    expect(manager.value, isTrue);

    await manager.methodCallhandler(
      const MethodCall('onHostExited', <String, Object>{
        'exitCode': 3221225477,
      }),
    );

    expect(manager.value, isFalse);
    expect(observedCode, 3221225477);
  });

  test('onBrowserCreated ignores stale pending entry after onHostExited race', () async {
    final manager = WebviewManager();
    await manager.initialize();
    final pendingIndex = manager.nextIndex;
    manager.createWebView();

    await manager.methodCallhandler(
      const MethodCall('onHostExited', <String, Object>{'exitCode': 1}),
    );
    expect(manager.value, isFalse);

    // Simulates an in-flight create() completing after onHostExited cleared
    // _tempWebViews: must be a safe no-op rather than throwing a null check.
    expect(() => manager.onBrowserCreated(pendingIndex, 99), returnsNormally);
  });
}

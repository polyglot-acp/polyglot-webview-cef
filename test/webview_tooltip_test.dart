// Added by Polyglot Contributors (2026): tooltip coordinate clamping and lifecycle cleanup tests (Apache-2.0)

import 'dart:ui';

import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:webview_cef/webview_cef.dart';

const int _browserId = 29;

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  const MethodChannel channel = MethodChannel('webview_cef');

  setUp(() {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, (MethodCall call) async {
      return call.method == 'create' ? <int>[_browserId, 1] : null;
    });
  });

  tearDown(() {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(channel, null);
  });

  testWidgets(
    'right-docked WebView tooltip clamps within WebView bounds and dismisses on pointer exit or unmount',
    (WidgetTester tester) async {
      tester.view.physicalSize = const Size(1200, 720);
      tester.view.devicePixelRatio = 1.0;
      addTearDown(tester.view.resetPhysicalSize);
      addTearDown(tester.view.resetDevicePixelRatio);

      late final WebViewController controller;
      await tester.runAsync(() async {
        await WebviewManager().initialize();
        controller = WebviewManager().createWebView();
        await controller.initialize('https://example.com');
      });

      final showWebView = ValueNotifier<bool>(true);
      addTearDown(showWebView.dispose);

      await tester.pumpWidget(
        Directionality(
          textDirection: TextDirection.ltr,
          child: Overlay(
            initialEntries: [
              OverlayEntry(
                builder: (context) => Row(
                  children: [
                    const SizedBox(width: 720, height: 720),
                    Expanded(
                      child: ValueListenableBuilder<bool>(
                        valueListenable: showWebView,
                        builder: (context, visible, _) => visible
                            ? controller.webviewWidget
                            : const SizedBox.shrink(),
                      ),
                    ),
                  ],
                ),
              ),
            ],
          ),
        ),
      );
      await tester.pump(const Duration(milliseconds: 100));

      final gesture = await tester.createGesture(kind: PointerDeviceKind.mouse);
      addTearDown(gesture.removePointer);
      await gesture.addPointer(location: const Offset(200, 300));
      await tester.pump();

      // Hover inside the right-docked WebView (x in [720, 1200]).
      await gesture.moveTo(const Offset(1020, 320));
      await tester.pump();

      controller.onToolTip?.call(
        'Example Long Product Title — Outdoor Technical Hardshell Jacket',
      );
      await tester.pump(const Duration(milliseconds: 550));

      final tooltipFinder = find.byKey(const ValueKey<String>('webview-cef-tooltip'));
      expect(tooltipFinder, findsOneWidget);

      final webViewRect = tester.getRect(find.byType(WebView));
      final tooltipRect = tester.getRect(tooltipFinder);
      expect(tooltipRect.left, greaterThanOrEqualTo(webViewRect.left));
      expect(tooltipRect.right, lessThanOrEqualTo(webViewRect.right));
      expect(tooltipRect.top, greaterThanOrEqualTo(webViewRect.top));
      expect(tooltipRect.bottom, lessThanOrEqualTo(webViewRect.bottom));

      // Moving pointer back into the left chat pane must immediately dismiss the tooltip.
      await gesture.moveTo(const Offset(240, 320));
      await tester.pump();
      expect(tooltipFinder, findsNothing);

      // Re-enter, show tooltip again, then unmount WebView: tooltip must be cleaned up.
      await gesture.moveTo(const Offset(960, 360));
      await tester.pump();
      controller.onToolTip?.call('Second tooltip before unmount');
      await tester.pump(const Duration(milliseconds: 550));
      expect(tooltipFinder, findsOneWidget);

      showWebView.value = false;
      await tester.pump();
      await tester.pump();
      expect(tooltipFinder, findsNothing);
    },
  );
}

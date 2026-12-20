// Modified by Polyglot Contributors (2026): fixed overlay coordinate clamping, pointer-exit/dispose cleanup, and non-mutating layout (Apache-2.0)

import 'dart:async';
import 'dart:math' as math;

import 'package:flutter/widgets.dart';

class WebviewTooltip {
  WebviewTooltip(BuildContext context) {
    _overlayState = Overlay.of(context);
    _box = context.findRenderObject() as RenderBox;
  }

  late OverlayState _overlayState;
  OverlayEntry? _overlayEntry;
  Timer? _timer;
  TooltipStatus _eStatus = TooltipStatus.hide;
  String _currentText = '';
  Offset cursorOffset = Offset.zero;
  late RenderBox _box;
  final TextStyle _textStyle =
      const TextStyle(color: Color(0xFF000000), fontSize: 13);

  static const double _maxTooltipWidth = 360.0;
  static const double _edgePadding = 8.0;
  static const double _cursorOffsetX = 12.0;
  static const double _cursorOffsetY = 18.0;

  void _removeOverlay() {
    _overlayEntry?.remove();
    _overlayEntry = null;
  }

  void _buildOverlayEntry(String text) {
    _timer?.cancel();
    _timer = Timer(const Duration(milliseconds: 500), () {
      if (!_overlayState.mounted || !_box.attached || !_box.hasSize) {
        _eStatus = TooltipStatus.hide;
        _currentText = '';
        return;
      }
      _removeOverlay();
      _overlayEntry = OverlayEntry(builder: (context) {
        if (!_box.attached || !_box.hasSize) {
          return const SizedBox.shrink();
        }
        final RenderBox? overlayBox =
            _overlayState.context.findRenderObject() as RenderBox?;
        if (overlayBox == null || !overlayBox.attached || !overlayBox.hasSize) {
          return const SizedBox.shrink();
        }

        final Offset overlayOrigin = Offset.zero;
        final Rect overlayRect = overlayOrigin & overlayBox.size;
        final Offset webViewTopLeft = overlayBox.globalToLocal(
          _box.localToGlobal(Offset.zero),
        );
        final Rect webViewRect = webViewTopLeft & _box.size;
        final Rect bounds = webViewRect.intersect(overlayRect);
        if (bounds.isEmpty) {
          return const SizedBox.shrink();
        }

        final double maxContentWidth = math.max(
          48.0,
          math.min(_maxTooltipWidth, bounds.width - _edgePadding * 2) - 16.0,
        );
        final TextPainter textPainter = TextPainter(
          locale: Localizations.maybeLocaleOf(context),
          textDirection: TextDirection.ltr,
          text: TextSpan(text: text, style: _textStyle),
          maxLines: 5,
          ellipsis: '...',
        )..layout(maxWidth: maxContentWidth);

        final double tooltipWidth = textPainter.width + 16.0;
        final double tooltipHeight = textPainter.height + 10.0;

        // Convert global cursor coordinate into Overlay space without mutating
        // `cursorOffset` across rebuilds, and keep the tooltip strictly inside
        // the hosting WebView bounds so it never bleeds into sibling panes.
        final Offset localCursor = overlayBox.globalToLocal(cursorOffset);
        final double minLeft = bounds.left + _edgePadding;
        final double maxLeft = math.max(
          minLeft,
          bounds.right - tooltipWidth - _edgePadding,
        );
        double left = localCursor.dx + _cursorOffsetX;
        if (left + tooltipWidth + _edgePadding > bounds.right) {
          left = localCursor.dx - tooltipWidth - 8.0;
        }
        left = left.clamp(minLeft, maxLeft);

        final double minTop = bounds.top + _edgePadding;
        final double maxTop = math.max(
          minTop,
          bounds.bottom - tooltipHeight - _edgePadding,
        );
        double top = localCursor.dy + _cursorOffsetY;
        if (top + tooltipHeight + _edgePadding > bounds.bottom) {
          top = localCursor.dy - tooltipHeight - 8.0;
        }
        top = top.clamp(minTop, maxTop);

        return Positioned(
          top: top,
          left: left,
          child: IgnorePointer(
            child: Container(
              key: const ValueKey<String>('webview-cef-tooltip'),
              width: tooltipWidth,
              padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
              decoration: BoxDecoration(
                color: const Color(0xFFFFFFFF),
                borderRadius: const BorderRadius.all(Radius.circular(4)),
                border: Border.all(color: const Color(0x22000000)),
                boxShadow: const [
                  BoxShadow(
                    blurRadius: 6,
                    offset: Offset(0, 2),
                    color: Color(0x28000000),
                  ),
                ],
              ),
              child: RichText(
                text: TextSpan(text: text, style: _textStyle),
                maxLines: 5,
                overflow: TextOverflow.ellipsis,
              ),
            ),
          ),
        );
      });
      _overlayState.insert(_overlayEntry!);
      _eStatus = TooltipStatus.shown;
    });
  }

  void showToolTip(String text) {
    final String normalized = text.trim();
    if (normalized.isEmpty) {
      hide();
      return;
    }
    if (_eStatus != TooltipStatus.hide && _currentText == normalized) {
      return;
    }
    hide();
    _currentText = normalized;
    _eStatus = TooltipStatus.prepare;
    _buildOverlayEntry(normalized);
  }

  void hide() {
    _timer?.cancel();
    _timer = null;
    _removeOverlay();
    _currentText = '';
    _eStatus = TooltipStatus.hide;
  }

  void dispose() {
    hide();
  }
}

enum TooltipStatus {
  //Tooltip is prepare to show, Timer is running
  prepare,
  //Tooltip is alreay shown
  shown,
  //Tooltip is hide or uninitialized
  hide
}

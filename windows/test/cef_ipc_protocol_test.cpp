// Copyright (c) 2026 Polyglot Contributors (Apache-2.0).
// Native C++17 contract tests for common/cef_ipc_protocol.h (ADR 0017).
//
// Builds standalone with zero external test framework and exception-free flags:
//   cl /std:c++17 /W4 /WX /D_HAS_EXCEPTIONS=0 /utf-8 /I common ^
//      windows/test/cef_ipc_protocol_test.cpp common/webview_value.cc

#include "cef_ipc_protocol.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

namespace ipc = webview_cef::ipc;

int g_failures = 0;

#define CHECK(expr)                                                            \
  do {                                                                         \
    if (!(expr)) {                                                             \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);     \
      ++g_failures;                                                            \
      return;                                                                  \
    }                                                                          \
  } while (false)

struct FrameView {
  ipc::Opcode opcode = ipc::Opcode::Shutdown;
  const uint8_t* payload = nullptr;
  uint32_t payload_len = 0;
};

bool UnpackFrame(const std::vector<uint8_t>& frame, FrameView& out) {
  if (frame.size() < ipc::kFrameHeaderBytes) return false;
  ipc::ByteReader r(frame.data(), ipc::kFrameHeaderBytes);
  uint32_t len = 0;
  uint8_t raw_op = 0;
  if (!r.readU32(len) || !r.readU8(raw_op)) return false;
  if (len > ipc::kMaxPayloadBytes) return false;
  if (frame.size() != ipc::kFrameHeaderBytes + len) return false;
  out.opcode = static_cast<ipc::Opcode>(raw_op);
  out.payload = frame.data() + ipc::kFrameHeaderBytes;
  out.payload_len = len;
  return true;
}

struct ScopedWValue {
  WValue* ptr = nullptr;
  explicit ScopedWValue(WValue* p = nullptr) : ptr(p) {}
  ~ScopedWValue() {
    if (ptr != nullptr) webview_value_unref(ptr);
  }
  ScopedWValue(const ScopedWValue&) = delete;
  ScopedWValue& operator=(const ScopedWValue&) = delete;
};

void TestAllWValueTagsRoundTrip() {
  ScopedWValue map(webview_value_new_map());

  ScopedWValue v_null(webview_value_new_null());
  ScopedWValue v_bool_t(webview_value_new_bool(true));
  ScopedWValue v_bool_f(webview_value_new_bool(false));
  ScopedWValue v_int_min(
      webview_value_new_int((std::numeric_limits<int64_t>::min)()));
  ScopedWValue v_int_max(
      webview_value_new_int((std::numeric_limits<int64_t>::max)()));
  ScopedWValue v_float(webview_value_new_float(3.25f));
  ScopedWValue v_double(webview_value_new_double(-123456.789012));
  ScopedWValue v_str(webview_value_new_string("hello-世界-🚀"));
  ScopedWValue v_empty_str(webview_value_new_string(""));

  const uint8_t u8_data[] = {0x00, 0x7F, 0x80, 0xFF};
  ScopedWValue v_u8(webview_value_new_uint8_list(u8_data, 4));
  const uint8_t empty_u8 = 0;
  ScopedWValue v_u8_empty(webview_value_new_uint8_list(&empty_u8, 0));

  const int32_t i32_data[] = {-42, 0, 123456};
  ScopedWValue v_i32(webview_value_new_int32_list(i32_data, 3));

  const int64_t i64_data[] = {-900000000000LL, 900000000000LL};
  ScopedWValue v_i64(webview_value_new_int64_list(i64_data, 2));

  const float f32_data[] = {1.5f, -2.5f};
  ScopedWValue v_f32(webview_value_new_float_list(f32_data, 2));

  const double f64_data[] = {0.125, -99.875};
  ScopedWValue v_f64(webview_value_new_double_list(f64_data, 2));

  ScopedWValue list(webview_value_new_list());
  webview_value_append(list.ptr, v_null.ptr);
  webview_value_append(list.ptr, v_bool_t.ptr);
  webview_value_append(list.ptr, v_str.ptr);

  webview_value_set_string(map.ptr, "null", v_null.ptr);
  webview_value_set_string(map.ptr, "bool_t", v_bool_t.ptr);
  webview_value_set_string(map.ptr, "bool_f", v_bool_f.ptr);
  webview_value_set_string(map.ptr, "int_min", v_int_min.ptr);
  webview_value_set_string(map.ptr, "int_max", v_int_max.ptr);
  webview_value_set_string(map.ptr, "float", v_float.ptr);
  webview_value_set_string(map.ptr, "double", v_double.ptr);
  webview_value_set_string(map.ptr, "str", v_str.ptr);
  webview_value_set_string(map.ptr, "empty_str", v_empty_str.ptr);
  webview_value_set_string(map.ptr, "u8", v_u8.ptr);
  webview_value_set_string(map.ptr, "u8_empty", v_u8_empty.ptr);
  webview_value_set_string(map.ptr, "i32", v_i32.ptr);
  webview_value_set_string(map.ptr, "i64", v_i64.ptr);
  webview_value_set_string(map.ptr, "f32", v_f32.ptr);
  webview_value_set_string(map.ptr, "f64", v_f64.ptr);
  webview_value_set_string(map.ptr, "list", list.ptr);

  ipc::ByteWriter w;
  CHECK(ipc::SerializeWValue(w, map.ptr));

  ipc::ByteReader r(w.bytes().data(), w.bytes().size());
  WValue* decoded_raw = nullptr;
  CHECK(ipc::DeserializeWValue(r, decoded_raw, false));
  CHECK(r.remaining() == 0);
  ScopedWValue decoded(decoded_raw);
  CHECK(decoded.ptr != nullptr);
  CHECK(webview_value_get_type(decoded.ptr) == Webview_Value_Type_Map);

  WValue* f_null = webview_value_get_by_string(decoded.ptr, "null");
  CHECK(f_null != nullptr &&
        webview_value_get_type(f_null) == Webview_Value_Type_Null);

  CHECK(webview_value_get_bool(
            webview_value_get_by_string(decoded.ptr, "bool_t")) == true);
  CHECK(webview_value_get_bool(
            webview_value_get_by_string(decoded.ptr, "bool_f")) == false);
  CHECK(webview_value_get_int(
            webview_value_get_by_string(decoded.ptr, "int_min")) ==
        (std::numeric_limits<int64_t>::min)());
  CHECK(webview_value_get_int(
            webview_value_get_by_string(decoded.ptr, "int_max")) ==
        (std::numeric_limits<int64_t>::max)());
  CHECK(webview_value_get_float(
            webview_value_get_by_string(decoded.ptr, "float")) == 3.25f);
  CHECK(std::fabs(webview_value_get_double(
                      webview_value_get_by_string(decoded.ptr, "double")) -
                  (-123456.789012)) < 1e-9);
  CHECK(std::string(webview_value_get_string(
            webview_value_get_by_string(decoded.ptr, "str"))) ==
        "hello-世界-🚀");
  CHECK(std::string(webview_value_get_string(
            webview_value_get_by_string(decoded.ptr, "empty_str"))) == "");

  WValue* f_u8 = webview_value_get_by_string(decoded.ptr, "u8");
  CHECK(webview_value_get_len(f_u8) == 4);
  CHECK(std::memcmp(webview_value_get_uint8_list(f_u8), u8_data, 4) == 0);
  CHECK(webview_value_get_len(
            webview_value_get_by_string(decoded.ptr, "u8_empty")) == 0);

  WValue* f_i32 = webview_value_get_by_string(decoded.ptr, "i32");
  CHECK(webview_value_get_len(f_i32) == 3);
  CHECK(webview_value_get_int32_list(f_i32)[0] == -42);
  CHECK(webview_value_get_int32_list(f_i32)[2] == 123456);

  WValue* f_i64 = webview_value_get_by_string(decoded.ptr, "i64");
  CHECK(webview_value_get_len(f_i64) == 2);
  CHECK(webview_value_get_int64_list(f_i64)[1] == 900000000000LL);

  WValue* f_f32 = webview_value_get_by_string(decoded.ptr, "f32");
  CHECK(webview_value_get_len(f_f32) == 2);
  CHECK(webview_value_get_float_list(f_f32)[1] == -2.5f);

  WValue* f_f64 = webview_value_get_by_string(decoded.ptr, "f64");
  CHECK(webview_value_get_len(f_f64) == 2);
  CHECK(webview_value_get_double_list(f_f64)[0] == 0.125);

  WValue* f_list = webview_value_get_by_string(decoded.ptr, "list");
  CHECK(webview_value_get_len(f_list) == 3);
  CHECK(webview_value_get_type(webview_value_get_list_value(f_list, 0)) ==
        Webview_Value_Type_Null);
  CHECK(webview_value_get_bool(webview_value_get_list_value(f_list, 1)) ==
        true);
  CHECK(std::string(webview_value_get_string(
            webview_value_get_list_value(f_list, 2))) == "hello-世界-🚀");

  // Top-level nullptr round-trips to nullptr when null_as_nullptr == true.
  ipc::ByteWriter nw;
  CHECK(ipc::SerializeWValue(nw, nullptr));
  ipc::ByteReader nr(nw.bytes().data(), nw.bytes().size());
  WValue* null_out = reinterpret_cast<WValue*>(0x1);
  CHECK(ipc::DeserializeWValue(nr, null_out, true));
  CHECK(null_out == nullptr);
}

void TestAllOpcodesRoundTrip() {
  // 1. MethodCall
  {
    ScopedWValue arg(webview_value_new_string("https://example.com"));
    auto frame = ipc::EncodeMethodCall(77u, "create", arg.ptr);
    FrameView fv;
    CHECK(UnpackFrame(frame, fv));
    CHECK(fv.opcode == ipc::Opcode::MethodCall);
    uint32_t req_id = 0;
    std::string method;
    WValue* out_arg = nullptr;
    CHECK(ipc::DecodeMethodCall(fv.payload, fv.payload_len, req_id, method,
                                out_arg));
    ScopedWValue guard(out_arg);
    CHECK(req_id == 77u);
    CHECK(method == "create");
    CHECK(std::string(webview_value_get_string(out_arg)) ==
          "https://example.com");
  }

  // 2. MethodResult (with value and with nullptr)
  {
    ScopedWValue val(webview_value_new_int(42));
    auto frame = ipc::EncodeMethodResult(88u, 1, val.ptr);
    FrameView fv;
    CHECK(UnpackFrame(frame, fv));
    CHECK(fv.opcode == ipc::Opcode::MethodResult);
    uint32_t req_id = 0;
    int32_t status = 0;
    WValue* out_val = nullptr;
    CHECK(ipc::DecodeMethodResult(fv.payload, fv.payload_len, req_id, status,
                                  out_val));
    ScopedWValue guard(out_val);
    CHECK(req_id == 88u && status == 1 && webview_value_get_int(out_val) == 42);

    auto null_frame = ipc::EncodeMethodResult(89u, -1, nullptr);
    CHECK(UnpackFrame(null_frame, fv));
    WValue* null_out = reinterpret_cast<WValue*>(0x1);
    CHECK(ipc::DecodeMethodResult(fv.payload, fv.payload_len, req_id, status,
                                  null_out));
    CHECK(req_id == 89u && status == -1 && null_out == nullptr);
  }

  // 3. EventInvoke
  {
    ScopedWValue payload_map(webview_value_new_map());
    ScopedWValue b_id(webview_value_new_int(5));
    webview_value_set_string(payload_map.ptr, "browserId", b_id.ptr);
    auto frame = ipc::EncodeEventInvoke("onBrowserClosed", payload_map.ptr);
    FrameView fv;
    CHECK(UnpackFrame(frame, fv));
    CHECK(fv.opcode == ipc::Opcode::EventInvoke);
    std::string method;
    WValue* out_args = nullptr;
    CHECK(ipc::DecodeEventInvoke(fv.payload, fv.payload_len, method, out_args));
    ScopedWValue guard(out_args);
    CHECK(method == "onBrowserClosed");
    CHECK(webview_value_get_int(
              webview_value_get_by_string(out_args, "browserId")) == 5);
  }

  // 4. KeyEvent
  {
    ipc::KeyEventMsg in;
    in.type = ipc::kKeyEventRawKeyDown;
    in.modifiers = ipc::kEventFlagControlDown | ipc::kEventFlagShiftDown;
    in.winKeyCode = 0x41;
    in.nativeKeyCode = 0x001E0001;
    in.isSystemKey = 1;
    in.character = u'A';
    in.unmodifiedChar = u'a';
    auto frame = ipc::EncodeKeyEvent(in);
    FrameView fv;
    CHECK(UnpackFrame(frame, fv));
    CHECK(fv.opcode == ipc::Opcode::KeyEvent);
    CHECK(fv.payload_len == 21u);
    ipc::KeyEventMsg out;
    CHECK(ipc::DecodeKeyEvent(fv.payload, fv.payload_len, out));
    CHECK(out.type == in.type && out.modifiers == in.modifiers &&
          out.winKeyCode == in.winKeyCode &&
          out.nativeKeyCode == in.nativeKeyCode &&
          out.isSystemKey == in.isSystemKey && out.character == in.character &&
          out.unmodifiedChar == in.unmodifiedChar);
  }

  // 5. ImeEvent
  {
    ipc::ImeEventMsg in;
    in.action = ipc::kImeActionSetComposition;
    in.cursor = 2;
    in.utf8Text = "你好";
    auto frame = ipc::EncodeImeEvent(in);
    FrameView fv;
    CHECK(UnpackFrame(frame, fv));
    CHECK(fv.opcode == ipc::Opcode::ImeEvent);
    ipc::ImeEventMsg out;
    CHECK(ipc::DecodeImeEvent(fv.payload, fv.payload_len, out));
    CHECK(out.action == in.action && out.cursor == in.cursor &&
          out.utf8Text == in.utf8Text);
  }

  // 6. SurfaceRegister (16-byte compact payload)
  {
    ipc::SurfaceRegisterMsg in;
    in.browserId = 12;
    in.slotIndex = 1;
    in.childNtHandle = 0x1122334455667788ULL;
    auto frame = ipc::EncodeSurfaceRegister(in);
    FrameView fv;
    CHECK(UnpackFrame(frame, fv));
    CHECK(fv.opcode == ipc::Opcode::SurfaceRegister);
    CHECK(fv.payload_len == 16u);
    ipc::SurfaceRegisterMsg out;
    CHECK(ipc::DecodeSurfaceRegister(fv.payload, fv.payload_len, out));
    CHECK(out.browserId == in.browserId && out.slotIndex == in.slotIndex &&
          out.childNtHandle == in.childNtHandle);
  }

  // 7. FrameReady (8-byte compact payload)
  {
    ipc::FrameReadyMsg in;
    in.browserId = 12;
    in.slotIndex = 1;
    auto frame = ipc::EncodeFrameReady(in);
    FrameView fv;
    CHECK(UnpackFrame(frame, fv));
    CHECK(fv.opcode == ipc::Opcode::FrameReady);
    CHECK(fv.payload_len == 8u);
    ipc::FrameReadyMsg out;
    CHECK(ipc::DecodeFrameReady(fv.payload, fv.payload_len, out));
    CHECK(out.browserId == in.browserId && out.slotIndex == in.slotIndex);
  }

  // 8. SurfaceAck (12-byte payload)
  {
    ipc::SurfaceAckMsg in;
    in.browserId = 12;
    in.childNtHandle = 0xAABBCCDDEEFF0011ULL;
    auto frame = ipc::EncodeSurfaceAck(in);
    FrameView fv;
    CHECK(UnpackFrame(frame, fv));
    CHECK(fv.opcode == ipc::Opcode::SurfaceAck);
    CHECK(fv.payload_len == 12u);
    ipc::SurfaceAckMsg out;
    CHECK(ipc::DecodeSurfaceAck(fv.payload, fv.payload_len, out));
    CHECK(out.browserId == in.browserId &&
          out.childNtHandle == in.childNtHandle);
  }

  // 9. HostVisibility
  {
    for (bool visible : {false, true}) {
      auto frame = ipc::EncodeHostVisibility(visible);
      FrameView fv;
      CHECK(UnpackFrame(frame, fv));
      CHECK(fv.opcode == ipc::Opcode::HostVisibility);
      CHECK(fv.payload_len == 1u);
      ipc::HostVisibilityMsg out;
      CHECK(ipc::DecodeHostVisibility(fv.payload, fv.payload_len, out));
      CHECK((out.visible != 0) == visible);
    }
  }

  // 10. Shutdown
  {
    auto frame = ipc::EncodeShutdown();
    FrameView fv;
    CHECK(UnpackFrame(frame, fv));
    CHECK(fv.opcode == ipc::Opcode::Shutdown);
    CHECK(fv.payload_len == 0u);
  }

  // 11. SoftwareFrame + SwapBgraToRgba
  {
    const uint32_t bgra[2] = {0xFF112233u, 0x80AABBCCu};
    auto frame = ipc::EncodeSoftwareFrame(9, 2, 1, bgra);
    FrameView fv;
    CHECK(UnpackFrame(frame, fv));
    CHECK(fv.opcode == ipc::Opcode::SoftwareFrame);
    int32_t bid = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    const uint8_t* pixels = nullptr;
    CHECK(ipc::DecodeSoftwareFrameHeader(fv.payload, fv.payload_len, bid, w, h,
                                         pixels));
    CHECK(bid == 9 && w == 2 && h == 1);
    CHECK(std::memcmp(pixels, bgra, sizeof(bgra)) == 0);

    uint32_t rgba[2] = {};
    ipc::SwapBgraToRgba(rgba, pixels, 2, 1);
    CHECK(rgba[0] == 0xFF332211u);
    CHECK(rgba[1] == 0x80CCBBAAu);
  }
}

void TestNegativeAndBoundaryCases() {
  // 1. Truncated frames / payloads must fail cleanly without reading OOB.
  {
    FrameView fv;
    CHECK(!UnpackFrame({}, fv));
    CHECK(!UnpackFrame({1, 0, 0, 0}, fv));
    CHECK(!UnpackFrame({4, 0, 0, 0, 0x07, 1, 2}, fv));

    ipc::SurfaceRegisterMsg sr;
    const uint8_t short_buf[15] = {};
    CHECK(!ipc::DecodeSurfaceRegister(short_buf, 15, sr));

    ipc::FrameReadyMsg fr;
    CHECK(!ipc::DecodeFrameReady(short_buf, 7, fr));

    ipc::SurfaceAckMsg sa;
    CHECK(!ipc::DecodeSurfaceAck(short_buf, 11, sa));

    ipc::KeyEventMsg ke;
    CHECK(!ipc::DecodeKeyEvent(short_buf, 15, ke));

    ipc::ImeEventMsg ie;
    CHECK(!ipc::DecodeImeEvent(short_buf, 4, ie));

    ipc::HostVisibilityMsg hv;
    CHECK(!ipc::DecodeHostVisibility(short_buf, 0, hv));

    int32_t bid = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    const uint8_t* px = nullptr;
    // Claims 2x2 (16 bytes) but only provides 12-byte header.
    const uint8_t bad_sw[12] = {1, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0};
    CHECK(!ipc::DecodeSoftwareFrameHeader(bad_sw, sizeof(bad_sw), bid, w, h,
                                          px));

    // Unknown WValue tag must fail.
    const uint8_t bad_tag[1] = {0xFE};
    ipc::ByteReader br(bad_tag, 1);
    WValue* out = nullptr;
    CHECK(!ipc::DeserializeWValue(br, out));
  }

  // 2. kMaxPayloadBytes rejection in BuildFrame & EncodeSoftwareFrame.
  {
    const uint8_t dummy = 0;
    auto oversized = ipc::BuildFrame(ipc::Opcode::MethodCall, &dummy,
                                     static_cast<size_t>(ipc::kMaxPayloadBytes) + 1u);
    CHECK(oversized.empty());

    // 4097 x 4097 x 4 = 67,141,636 > kMaxPayloadBytes (64 MiB).
    auto huge_sw = ipc::EncodeSoftwareFrame(1, 4097, 4097, &dummy);
    CHECK(huge_sw.empty());
  }

  // 3. kMaxWValueDepth: depth == 64 succeeds; depth == 65 fails cleanly
  //    (no truncated frame emitted by EncodeMethodCall/MethodResult/EventInvoke).
  {
    auto make_nested_list = [](int nesting_depth) -> WValue* {
      WValue* cur = webview_value_new_int(7);
      for (int i = 0; i < nesting_depth; ++i) {
        WValue* parent = webview_value_new_list();
        webview_value_append(parent, cur);
        webview_value_unref(cur);
        cur = parent;
      }
      return cur;
    };

    ScopedWValue ok_nested(make_nested_list(ipc::kMaxWValueDepth));
    auto ok_frame = ipc::EncodeMethodCall(1u, "deepOk", ok_nested.ptr);
    CHECK(!ok_frame.empty());
    FrameView fv;
    CHECK(UnpackFrame(ok_frame, fv));
    uint32_t req_id = 0;
    std::string method;
    WValue* decoded_ok = nullptr;
    CHECK(ipc::DecodeMethodCall(fv.payload, fv.payload_len, req_id, method,
                                decoded_ok));
    ScopedWValue guard_ok(decoded_ok);
    CHECK(req_id == 1u && method == "deepOk");

    ScopedWValue too_deep(make_nested_list(ipc::kMaxWValueDepth + 1));
    ipc::ByteWriter bw;
    CHECK(!ipc::SerializeWValue(bw, too_deep.ptr));
    CHECK(ipc::EncodeMethodCall(2u, "tooDeep", too_deep.ptr).empty());
    CHECK(ipc::EncodeMethodResult(2u, 1, too_deep.ptr).empty());
    CHECK(ipc::EncodeEventInvoke("tooDeep", too_deep.ptr).empty());

    // Craft a raw byte stream with depth == kMaxWValueDepth + 1 and confirm
    // DeserializeWValue rejects it cleanly.
    ipc::ByteWriter raw_deep;
    for (int i = 0; i <= ipc::kMaxWValueDepth; ++i) {
      raw_deep.writeU8(static_cast<uint8_t>(ipc::ValueTag::List));
      raw_deep.writeU32(1u);
    }
    raw_deep.writeU8(static_cast<uint8_t>(ipc::ValueTag::Null));
    ipc::ByteReader dr(raw_deep.bytes().data(), raw_deep.bytes().size());
    WValue* deep_out = nullptr;
    CHECK(!ipc::DeserializeWValue(dr, deep_out));
    CHECK(deep_out == nullptr);
  }
}

}  // namespace

int main() {
  TestAllWValueTagsRoundTrip();
  TestAllOpcodesRoundTrip();
  TestNegativeAndBoundaryCases();

  if (g_failures != 0) {
    std::fprintf(stderr, "cef_ipc_protocol_test: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("cef_ipc_protocol_test: ALL PASSED\n");
  return 0;
}

// Copyright (c) 2026 Polyglot Contributors (Apache-2.0).
// Binary IPC wire protocol (Contract SoT per ADR 0017) shared between the
// thin Flutter plugin and the out-of-process CEF browser host.
//
// Zero OS or CEF header dependencies: pure standard C++ + WValue.

#ifndef WEBVIEW_CEF_IPC_PROTOCOL_H_
#define WEBVIEW_CEF_IPC_PROTOCOL_H_

#include "webview_value.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace webview_cef {
namespace ipc {

// Maximum accepted IPC frame payload (64 MiB; accommodates 4K software fallback
// frames and large JS evaluation results while guarding against corrupt headers).
inline constexpr uint32_t kMaxPayloadBytes = 64u * 1024u * 1024u;
inline constexpr size_t kFrameHeaderBytes = 5;
inline constexpr int kMaxWValueDepth = 64;

// Wire opcodes (ADR 0017 Section 2).
enum class Opcode : uint8_t {
  MethodCall = 0x01,
  MethodResult = 0x02,
  EventInvoke = 0x03,
  KeyEvent = 0x04,
  ImeEvent = 0x05,
  SurfaceRegister = 0x06,
  FrameReady = 0x07,
  HostVisibility = 0x08,
  Shutdown = 0x09,
  SoftwareFrame = 0x0A,
};

// IME action values for Opcode::ImeEvent.
inline constexpr uint8_t kImeActionSetComposition = 0;
inline constexpr uint8_t kImeActionCommitText = 1;
inline constexpr uint8_t kImeActionFinishComposition = 2;

// CEF-compatible key event type constants (verified via static_assert in host).
inline constexpr uint32_t kKeyEventRawKeyDown = 0;
inline constexpr uint32_t kKeyEventKeyDown = 1;
inline constexpr uint32_t kKeyEventKeyUp = 2;
inline constexpr uint32_t kKeyEventChar = 3;

// CEF-compatible event flag bitmasks (verified via static_assert in host).
inline constexpr uint32_t kEventFlagNone = 0;
inline constexpr uint32_t kEventFlagCapsLockOn = 1u << 0;
inline constexpr uint32_t kEventFlagShiftDown = 1u << 1;
inline constexpr uint32_t kEventFlagControlDown = 1u << 2;
inline constexpr uint32_t kEventFlagAltDown = 1u << 3;
inline constexpr uint32_t kEventFlagLeftMouseButton = 1u << 4;
inline constexpr uint32_t kEventFlagMiddleMouseButton = 1u << 5;
inline constexpr uint32_t kEventFlagRightMouseButton = 1u << 6;
inline constexpr uint32_t kEventFlagCommandDown = 1u << 7;
inline constexpr uint32_t kEventFlagNumLockOn = 1u << 8;
inline constexpr uint32_t kEventFlagIsKeyPad = 1u << 9;
inline constexpr uint32_t kEventFlagIsLeft = 1u << 10;
inline constexpr uint32_t kEventFlagIsRight = 1u << 11;
inline constexpr uint32_t kEventFlagAltGrDown = 1u << 12;

// Binary WValue wire type tags.
enum class ValueTag : uint8_t {
  Null = 0,
  Bool = 1,
  Int = 2,
  Float = 3,
  Double = 4,
  String = 5,
  Uint8List = 6,
  Int32List = 7,
  Int64List = 8,
  FloatList = 9,
  DoubleList = 10,
  List = 11,
  Map = 12,
};

// Little-endian binary serializer (no exceptions).
class ByteWriter {
 public:
  explicit ByteWriter(size_t reserve_bytes = 64) { buf_.reserve(reserve_bytes); }

  void writeU8(uint8_t v) { buf_.push_back(v); }

  void writeU16(uint16_t v) {
    buf_.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf_.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  }

  void writeU32(uint32_t v) {
    buf_.push_back(static_cast<uint8_t>(v & 0xFFu));
    buf_.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf_.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf_.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
  }

  void writeI32(int32_t v) { writeU32(static_cast<uint32_t>(v)); }

  void writeU64(uint64_t v) {
    for (int i = 0; i < 8; ++i) {
      buf_.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
  }

  void writeI64(int64_t v) { writeU64(static_cast<uint64_t>(v)); }

  void writeF32(float v) {
    uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(v));
    std::memcpy(&bits, &v, sizeof(bits));
    writeU32(bits);
  }

  void writeF64(double v) {
    uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(v));
    std::memcpy(&bits, &v, sizeof(bits));
    writeU64(bits);
  }

  void writeBytes(const void* data, size_t len) {
    if (len == 0) return;
    const auto* p = static_cast<const uint8_t*>(data);
    buf_.insert(buf_.end(), p, p + len);
  }

  void writeString(const std::string& s) {
    writeU32(static_cast<uint32_t>(s.size()));
    writeBytes(s.data(), s.size());
  }

  void writeCString(const char* s) {
    if (s == nullptr) {
      writeU32(0);
      return;
    }
    const size_t len = std::strlen(s);
    writeU32(static_cast<uint32_t>(len));
    writeBytes(s, len);
  }

  const std::vector<uint8_t>& bytes() const { return buf_; }
  std::vector<uint8_t> takeBytes() { return std::move(buf_); }

 private:
  std::vector<uint8_t> buf_;
};

// Little-endian bounds-checked binary deserializer (no exceptions).
class ByteReader {
 public:
  ByteReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

  size_t remaining() const { return size_ - pos_; }
  const uint8_t* current() const { return data_ + pos_; }

  bool readU8(uint8_t& out) {
    if (remaining() < 1) return false;
    out = data_[pos_++];
    return true;
  }

  bool readU16(uint16_t& out) {
    if (remaining() < 2) return false;
    out = static_cast<uint16_t>(data_[pos_]) |
          (static_cast<uint16_t>(data_[pos_ + 1]) << 8);
    pos_ += 2;
    return true;
  }

  bool readU32(uint32_t& out) {
    if (remaining() < 4) return false;
    out = static_cast<uint32_t>(data_[pos_]) |
          (static_cast<uint32_t>(data_[pos_ + 1]) << 8) |
          (static_cast<uint32_t>(data_[pos_ + 2]) << 16) |
          (static_cast<uint32_t>(data_[pos_ + 3]) << 24);
    pos_ += 4;
    return true;
  }

  bool readI32(int32_t& out) {
    uint32_t u = 0;
    if (!readU32(u)) return false;
    out = static_cast<int32_t>(u);
    return true;
  }

  bool readU64(uint64_t& out) {
    if (remaining() < 8) return false;
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
      v |= static_cast<uint64_t>(data_[pos_ + i]) << (i * 8);
    }
    pos_ += 8;
    out = v;
    return true;
  }

  bool readI64(int64_t& out) {
    uint64_t u = 0;
    if (!readU64(u)) return false;
    out = static_cast<int64_t>(u);
    return true;
  }

  bool readF32(float& out) {
    uint32_t bits = 0;
    if (!readU32(bits)) return false;
    std::memcpy(&out, &bits, sizeof(out));
    return true;
  }

  bool readF64(double& out) {
    uint64_t bits = 0;
    if (!readU64(bits)) return false;
    std::memcpy(&out, &bits, sizeof(out));
    return true;
  }

  bool readBytes(void* dst, size_t len) {
    if (remaining() < len) return false;
    if (len > 0) {
      std::memcpy(dst, data_ + pos_, len);
      pos_ += len;
    }
    return true;
  }

  bool readString(std::string& out) {
    uint32_t len = 0;
    if (!readU32(len)) return false;
    if (remaining() < len) return false;
    out.assign(reinterpret_cast<const char*>(data_ + pos_), len);
    pos_ += len;
    return true;
  }

  bool skip(size_t len) {
    if (remaining() < len) return false;
    pos_ += len;
    return true;
  }

 private:
  const uint8_t* data_;
  size_t size_;
  size_t pos_ = 0;
};

// Serializes a WValue (nullable) into a ByteWriter.
inline bool SerializeWValue(ByteWriter& w, WValue* value, int depth = 0) {
  if (depth > kMaxWValueDepth) {
    return false;
  }
  if (value == nullptr) {
    w.writeU8(static_cast<uint8_t>(ValueTag::Null));
    return true;
  }
  switch (webview_value_get_type(value)) {
    case Webview_Value_Type_Null:
      w.writeU8(static_cast<uint8_t>(ValueTag::Null));
      return true;
    case Webview_Value_Type_Bool:
      w.writeU8(static_cast<uint8_t>(ValueTag::Bool));
      w.writeU8(webview_value_get_bool(value) ? 1 : 0);
      return true;
    case Webview_Value_Type_Int:
      w.writeU8(static_cast<uint8_t>(ValueTag::Int));
      w.writeI64(webview_value_get_int(value));
      return true;
    case Webview_Value_Type_Float:
      w.writeU8(static_cast<uint8_t>(ValueTag::Float));
      w.writeF32(webview_value_get_float(value));
      return true;
    case Webview_Value_Type_Double:
      w.writeU8(static_cast<uint8_t>(ValueTag::Double));
      w.writeF64(webview_value_get_double(value));
      return true;
    case Webview_Value_Type_String:
      w.writeU8(static_cast<uint8_t>(ValueTag::String));
      w.writeCString(webview_value_get_string(value));
      return true;
    case Webview_Value_Type_Uint8_List: {
      w.writeU8(static_cast<uint8_t>(ValueTag::Uint8List));
      const size_t len = webview_value_get_len(value);
      w.writeU32(static_cast<uint32_t>(len));
      if (len > 0) {
        w.writeBytes(webview_value_get_uint8_list(value), len);
      }
      return true;
    }
    case Webview_Value_Type_Int32_List: {
      w.writeU8(static_cast<uint8_t>(ValueTag::Int32List));
      const size_t len = webview_value_get_len(value);
      w.writeU32(static_cast<uint32_t>(len));
      const int32_t* data = webview_value_get_int32_list(value);
      for (size_t i = 0; i < len; ++i) {
        w.writeI32(data[i]);
      }
      return true;
    }
    case Webview_Value_Type_Int64_List: {
      w.writeU8(static_cast<uint8_t>(ValueTag::Int64List));
      const size_t len = webview_value_get_len(value);
      w.writeU32(static_cast<uint32_t>(len));
      const int64_t* data = webview_value_get_int64_list(value);
      for (size_t i = 0; i < len; ++i) {
        w.writeI64(data[i]);
      }
      return true;
    }
    case Webview_Value_Type_Float_List: {
      w.writeU8(static_cast<uint8_t>(ValueTag::FloatList));
      const size_t len = webview_value_get_len(value);
      w.writeU32(static_cast<uint32_t>(len));
      const float* data = webview_value_get_float_list(value);
      for (size_t i = 0; i < len; ++i) {
        w.writeF32(data[i]);
      }
      return true;
    }
    case Webview_Value_Type_Double_List: {
      w.writeU8(static_cast<uint8_t>(ValueTag::DoubleList));
      const size_t len = webview_value_get_len(value);
      w.writeU32(static_cast<uint32_t>(len));
      const double* data = webview_value_get_double_list(value);
      for (size_t i = 0; i < len; ++i) {
        w.writeF64(data[i]);
      }
      return true;
    }
    case Webview_Value_Type_List: {
      w.writeU8(static_cast<uint8_t>(ValueTag::List));
      const size_t len = webview_value_get_len(value);
      w.writeU32(static_cast<uint32_t>(len));
      for (size_t i = 0; i < len; ++i) {
        if (!SerializeWValue(w, webview_value_get_list_value(value, i), depth + 1)) {
          return false;
        }
      }
      return true;
    }
    case Webview_Value_Type_Map: {
      w.writeU8(static_cast<uint8_t>(ValueTag::Map));
      const size_t len = webview_value_get_len(value);
      w.writeU32(static_cast<uint32_t>(len));
      for (size_t i = 0; i < len; ++i) {
        if (!SerializeWValue(w, webview_value_get_key(value, i), depth + 1)) {
          return false;
        }
        if (!SerializeWValue(w, webview_value_get_value(value, i), depth + 1)) {
          return false;
        }
      }
      return true;
    }
  }
  w.writeU8(static_cast<uint8_t>(ValueTag::Null));
  return true;
}

// Deserializes a WValue from a ByteReader. Caller owns |out| and must call
// webview_value_unref(out) when non-null. If |null_as_nullptr| is true, a
// top-level ValueTag::Null sets |out| = nullptr (nested container elements
// always receive webview_value_new_null()).
inline bool DeserializeWValue(ByteReader& r, WValue*& out,
                              bool null_as_nullptr = false, int depth = 0) {
  out = nullptr;
  if (depth > kMaxWValueDepth) {
    return false;
  }
  uint8_t raw_tag = 0;
  if (!r.readU8(raw_tag)) {
    return false;
  }
  switch (static_cast<ValueTag>(raw_tag)) {
    case ValueTag::Null:
      out = null_as_nullptr ? nullptr : webview_value_new_null();
      return true;
    case ValueTag::Bool: {
      uint8_t b = 0;
      if (!r.readU8(b)) return false;
      out = webview_value_new_bool(b != 0);
      return true;
    }
    case ValueTag::Int: {
      int64_t v = 0;
      if (!r.readI64(v)) return false;
      out = webview_value_new_int(v);
      return true;
    }
    case ValueTag::Float: {
      float v = 0.0f;
      if (!r.readF32(v)) return false;
      out = webview_value_new_float(v);
      return true;
    }
    case ValueTag::Double: {
      double v = 0.0;
      if (!r.readF64(v)) return false;
      out = webview_value_new_double(v);
      return true;
    }
    case ValueTag::String: {
      std::string s;
      if (!r.readString(s)) return false;
      // Use webview_value_new_string (strdup/malloc) rather than
      // webview_value_new_string_len (which uses new[] while unref calls free).
      out = webview_value_new_string(s.c_str());
      return true;
    }
    case ValueTag::Uint8List: {
      uint32_t len = 0;
      if (!r.readU32(len) || r.remaining() < len) return false;
      std::vector<uint8_t> tmp(len);
      if (len > 0 && !r.readBytes(tmp.data(), len)) return false;
      static const uint8_t kEmpty = 0;
      out = webview_value_new_uint8_list(len > 0 ? tmp.data() : &kEmpty, len);
      return true;
    }
    case ValueTag::Int32List: {
      uint32_t len = 0;
      if (!r.readU32(len) || r.remaining() < static_cast<size_t>(len) * 4) return false;
      std::vector<int32_t> tmp(len);
      for (uint32_t i = 0; i < len; ++i) {
        if (!r.readI32(tmp[i])) return false;
      }
      static const int32_t kEmpty = 0;
      out = webview_value_new_int32_list(len > 0 ? tmp.data() : &kEmpty, len);
      return true;
    }
    case ValueTag::Int64List: {
      uint32_t len = 0;
      if (!r.readU32(len) || r.remaining() < static_cast<size_t>(len) * 8) return false;
      std::vector<int64_t> tmp(len);
      for (uint32_t i = 0; i < len; ++i) {
        if (!r.readI64(tmp[i])) return false;
      }
      static const int64_t kEmpty = 0;
      out = webview_value_new_int64_list(len > 0 ? tmp.data() : &kEmpty, len);
      return true;
    }
    case ValueTag::FloatList: {
      uint32_t len = 0;
      if (!r.readU32(len) || r.remaining() < static_cast<size_t>(len) * 4) return false;
      std::vector<float> tmp(len);
      for (uint32_t i = 0; i < len; ++i) {
        if (!r.readF32(tmp[i])) return false;
      }
      static const float kEmpty = 0.0f;
      out = webview_value_new_float_list(len > 0 ? tmp.data() : &kEmpty, len);
      return true;
    }
    case ValueTag::DoubleList: {
      uint32_t len = 0;
      if (!r.readU32(len) || r.remaining() < static_cast<size_t>(len) * 8) return false;
      std::vector<double> tmp(len);
      for (uint32_t i = 0; i < len; ++i) {
        if (!r.readF64(tmp[i])) return false;
      }
      static const double kEmpty = 0.0;
      out = webview_value_new_double_list(len > 0 ? tmp.data() : &kEmpty, len);
      return true;
    }
    case ValueTag::List: {
      uint32_t len = 0;
      if (!r.readU32(len) || len > r.remaining()) return false;
      WValue* list = webview_value_new_list();
      for (uint32_t i = 0; i < len; ++i) {
        WValue* item = nullptr;
        if (!DeserializeWValue(r, item, false, depth + 1)) {
          webview_value_unref(list);
          return false;
        }
        webview_value_append(list, item);
        webview_value_unref(item);
      }
      out = list;
      return true;
    }
    case ValueTag::Map: {
      uint32_t len = 0;
      if (!r.readU32(len) || static_cast<size_t>(len) * 2 > r.remaining()) return false;
      WValue* map = webview_value_new_map();
      for (uint32_t i = 0; i < len; ++i) {
        WValue* k = nullptr;
        WValue* v = nullptr;
        if (!DeserializeWValue(r, k, false, depth + 1) ||
            !DeserializeWValue(r, v, false, depth + 1)) {
          if (k) webview_value_unref(k);
          if (v) webview_value_unref(v);
          webview_value_unref(map);
          return false;
        }
        webview_value_set(map, k, v);
        webview_value_unref(k);
        webview_value_unref(v);
      }
      out = map;
      return true;
    }
  }
  return false;
}

// ---- Structured payload types & codecs -------------------------------------

struct KeyEventMsg {
  uint32_t type = 0;
  uint32_t modifiers = 0;
  int32_t winKeyCode = 0;
  int32_t nativeKeyCode = 0;
  uint8_t isSystemKey = 0;
  uint16_t character = 0;
  uint16_t unmodifiedChar = 0;
};

struct ImeEventMsg {
  uint8_t action = 0;
  int32_t cursor = 0;
  std::string utf8Text;
};

struct SurfaceRegisterMsg {
  int32_t browserId = 0;
  uint32_t slotIndex = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t dxgiFormat = 0;
  uint64_t childNtHandle = 0;
};

struct FrameReadyMsg {
  int32_t browserId = 0;
  uint32_t slotIndex = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t format = 0;
};

struct HostVisibilityMsg {
  uint8_t visible = 1;
};

// Wraps |payload| with the 5-byte little-endian frame header:
// [uint32 payloadLen][uint8 opcode][payload bytes].
inline std::vector<uint8_t> BuildFrame(Opcode opcode, const uint8_t* payload,
                                       size_t payload_len) {
  ByteWriter w(kFrameHeaderBytes + payload_len);
  w.writeU32(static_cast<uint32_t>(payload_len));
  w.writeU8(static_cast<uint8_t>(opcode));
  if (payload_len > 0 && payload != nullptr) {
    w.writeBytes(payload, payload_len);
  }
  return w.takeBytes();
}

inline std::vector<uint8_t> BuildFrame(Opcode opcode,
                                       const std::vector<uint8_t>& payload) {
  return BuildFrame(opcode, payload.data(), payload.size());
}

inline std::vector<uint8_t> EncodeMethodCall(uint32_t req_id,
                                             const std::string& method,
                                             WValue* args) {
  ByteWriter w;
  w.writeU32(req_id);
  w.writeString(method);
  SerializeWValue(w, args);
  return BuildFrame(Opcode::MethodCall, w.bytes());
}

inline bool DecodeMethodCall(const uint8_t* data, size_t len, uint32_t& req_id,
                             std::string& method, WValue*& args) {
  ByteReader r(data, len);
  if (!r.readU32(req_id) || !r.readString(method)) return false;
  return DeserializeWValue(r, args, true);
}

inline std::vector<uint8_t> EncodeMethodResult(uint32_t req_id, int32_t status,
                                               WValue* value) {
  ByteWriter w;
  w.writeU32(req_id);
  w.writeI32(status);
  SerializeWValue(w, value);
  return BuildFrame(Opcode::MethodResult, w.bytes());
}

inline bool DecodeMethodResult(const uint8_t* data, size_t len,
                               uint32_t& req_id, int32_t& status,
                               WValue*& value) {
  ByteReader r(data, len);
  if (!r.readU32(req_id) || !r.readI32(status)) return false;
  return DeserializeWValue(r, value, true);
}

inline std::vector<uint8_t> EncodeEventInvoke(const std::string& method,
                                              WValue* args) {
  ByteWriter w;
  w.writeString(method);
  SerializeWValue(w, args);
  return BuildFrame(Opcode::EventInvoke, w.bytes());
}

inline bool DecodeEventInvoke(const uint8_t* data, size_t len,
                              std::string& method, WValue*& args) {
  ByteReader r(data, len);
  if (!r.readString(method)) return false;
  return DeserializeWValue(r, args, true);
}

inline std::vector<uint8_t> EncodeKeyEvent(const KeyEventMsg& msg) {
  ByteWriter w(21);
  w.writeU32(msg.type);
  w.writeU32(msg.modifiers);
  w.writeI32(msg.winKeyCode);
  w.writeI32(msg.nativeKeyCode);
  w.writeU8(msg.isSystemKey);
  w.writeU16(msg.character);
  w.writeU16(msg.unmodifiedChar);
  return BuildFrame(Opcode::KeyEvent, w.bytes());
}

inline bool DecodeKeyEvent(const uint8_t* data, size_t len, KeyEventMsg& msg) {
  ByteReader r(data, len);
  return r.readU32(msg.type) && r.readU32(msg.modifiers) &&
         r.readI32(msg.winKeyCode) && r.readI32(msg.nativeKeyCode) &&
         r.readU8(msg.isSystemKey) && r.readU16(msg.character) &&
         r.readU16(msg.unmodifiedChar);
}

inline std::vector<uint8_t> EncodeImeEvent(const ImeEventMsg& msg) {
  ByteWriter w(16 + msg.utf8Text.size());
  w.writeU8(msg.action);
  w.writeI32(msg.cursor);
  w.writeString(msg.utf8Text);
  return BuildFrame(Opcode::ImeEvent, w.bytes());
}

inline bool DecodeImeEvent(const uint8_t* data, size_t len, ImeEventMsg& msg) {
  ByteReader r(data, len);
  return r.readU8(msg.action) && r.readI32(msg.cursor) &&
         r.readString(msg.utf8Text);
}

inline std::vector<uint8_t> EncodeSurfaceRegister(
    const SurfaceRegisterMsg& msg) {
  ByteWriter w(28);
  w.writeI32(msg.browserId);
  w.writeU32(msg.slotIndex);
  w.writeU32(msg.width);
  w.writeU32(msg.height);
  w.writeU32(msg.dxgiFormat);
  w.writeU64(msg.childNtHandle);
  return BuildFrame(Opcode::SurfaceRegister, w.bytes());
}

inline bool DecodeSurfaceRegister(const uint8_t* data, size_t len,
                                  SurfaceRegisterMsg& msg) {
  ByteReader r(data, len);
  return r.readI32(msg.browserId) && r.readU32(msg.slotIndex) &&
         r.readU32(msg.width) && r.readU32(msg.height) &&
         r.readU32(msg.dxgiFormat) && r.readU64(msg.childNtHandle);
}

inline std::vector<uint8_t> EncodeFrameReady(const FrameReadyMsg& msg) {
  ByteWriter w(20);
  w.writeI32(msg.browserId);
  w.writeU32(msg.slotIndex);
  w.writeU32(msg.width);
  w.writeU32(msg.height);
  w.writeU32(msg.format);
  return BuildFrame(Opcode::FrameReady, w.bytes());
}

inline bool DecodeFrameReady(const uint8_t* data, size_t len,
                             FrameReadyMsg& msg) {
  ByteReader r(data, len);
  return r.readI32(msg.browserId) && r.readU32(msg.slotIndex) &&
         r.readU32(msg.width) && r.readU32(msg.height) &&
         r.readU32(msg.format);
}

inline std::vector<uint8_t> EncodeHostVisibility(bool visible) {
  ByteWriter w(1);
  w.writeU8(visible ? 1 : 0);
  return BuildFrame(Opcode::HostVisibility, w.bytes());
}

inline bool DecodeHostVisibility(const uint8_t* data, size_t len,
                                 HostVisibilityMsg& msg) {
  ByteReader r(data, len);
  return r.readU8(msg.visible);
}

inline std::vector<uint8_t> EncodeShutdown() {
  return BuildFrame(Opcode::Shutdown, nullptr, 0);
}

inline std::vector<uint8_t> EncodeSoftwareFrame(int32_t browser_id,
                                                uint32_t width, uint32_t height,
                                                const void* bgra_bytes) {
  const size_t pixel_bytes = static_cast<size_t>(width) * height * 4u;
  ByteWriter w(12 + pixel_bytes);
  w.writeI32(browser_id);
  w.writeU32(width);
  w.writeU32(height);
  if (pixel_bytes > 0 && bgra_bytes != nullptr) {
    w.writeBytes(bgra_bytes, pixel_bytes);
  }
  return BuildFrame(Opcode::SoftwareFrame, w.bytes());
}

inline bool DecodeSoftwareFrameHeader(const uint8_t* data, size_t len,
                                      int32_t& browser_id, uint32_t& width,
                                      uint32_t& height,
                                      const uint8_t*& bgra_out) {
  ByteReader r(data, len);
  if (!r.readI32(browser_id) || !r.readU32(width) || !r.readU32(height)) {
    return false;
  }
  const uint64_t expected =
      static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u;
  if (expected > kMaxPayloadBytes || r.remaining() != expected) {
    return false;
  }
  bgra_out = r.current();
  return true;
}

// BGRA -> RGBA swizzle for software pixel-buffer fallback (no CEF dependency).
inline void SwapBgraToRgba(void* dest, const void* src, int width, int height) {
  auto* d = static_cast<uint32_t*>(dest);
  const auto* s = static_cast<const uint32_t*>(src);
  const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
  for (size_t i = 0; i < count; ++i) {
    const uint32_t bgra = s[i];
    d[i] = ((bgra & 0x00FF0000u) >> 16) | (bgra & 0xFF00FF00u) |
           ((bgra & 0x000000FFu) << 16);
  }
}

}  // namespace ipc
}  // namespace webview_cef

#endif  // WEBVIEW_CEF_IPC_PROTOCOL_H_

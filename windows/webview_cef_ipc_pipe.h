// Copyright (c) 2026 Polyglot Contributors (Apache-2.0).
// Full-duplex overlapped Win32 Named Pipe framing transport for ADR 0017 IPC.

#ifndef WEBVIEW_CEF_IPC_PIPE_H_
#define WEBVIEW_CEF_IPC_PIPE_H_

#include "../common/cef_ipc_protocol.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace webview_cef {
namespace ipc {

// Full-duplex overlapped Win32 Named Pipe transport.
// - Reads are driven by a single reader thread.
// - Writes are mutex-serialized and safe from any thread concurrently with reads.
// - Cancel() unblocks any in-flight overlapped ReadFile/WriteFile immediately.
class WinNamedPipeTransport {
 public:
  WinNamedPipeTransport() = default;
  ~WinNamedPipeTransport() { Close(); }

  WinNamedPipeTransport(const WinNamedPipeTransport&) = delete;
  WinNamedPipeTransport& operator=(const WinNamedPipeTransport&) = delete;

  // Takes ownership of an already-opened FILE_FLAG_OVERLAPPED pipe handle.
  bool Attach(HANDLE pipe) {
    Close();
    if (pipe == nullptr || pipe == INVALID_HANDLE_VALUE) {
      return false;
    }
    read_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    write_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!read_event_ || !write_event_) {
      CloseHandle(pipe);
      Close();
      return false;
    }
    pipe_ = pipe;
    cancelled_.store(false, std::memory_order_release);
    return true;
  }

  // Cancels any pending overlapped I/O so the reader thread exits promptly.
  void Cancel() {
    cancelled_.store(true, std::memory_order_release);
    HANDLE h = pipe_;
    if (h != INVALID_HANDLE_VALUE) {
      CancelIoEx(h, nullptr);
    }
  }

  // Closes the pipe and its events. Must be called only after the reader thread
  // has exited (or before it starts).
  void Close() {
    cancelled_.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(write_mutex_);
    if (pipe_ != INVALID_HANDLE_VALUE) {
      CancelIoEx(pipe_, nullptr);
      CloseHandle(pipe_);
      pipe_ = INVALID_HANDLE_VALUE;
    }
    if (read_event_ != nullptr) {
      CloseHandle(read_event_);
      read_event_ = nullptr;
    }
    if (write_event_ != nullptr) {
      CloseHandle(write_event_);
      write_event_ = nullptr;
    }
  }

  bool IsOpen() const {
    return pipe_ != INVALID_HANDLE_VALUE &&
           !cancelled_.load(std::memory_order_acquire);
  }

  bool WriteFrame(const std::vector<uint8_t>& frame) {
    if (frame.empty()) return false;
    std::lock_guard<std::mutex> lock(write_mutex_);
    if (pipe_ == INVALID_HANDLE_VALUE ||
        cancelled_.load(std::memory_order_acquire)) {
      return false;
    }
    const uint8_t* ptr = frame.data();
    size_t remaining = frame.size();
    while (remaining > 0) {
      const DWORD chunk =
          remaining > 0x7FFFFFFFu ? 0x7FFFFFFFu : static_cast<DWORD>(remaining);
      ResetEvent(write_event_);
      OVERLAPPED ov = {};
      ov.hEvent = write_event_;
      DWORD written = 0;
      BOOL ok = WriteFile(pipe_, ptr, chunk, &written, &ov);
      if (!ok) {
        const DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
          return false;
        }
        if (!GetOverlappedResult(pipe_, &ov, &written, TRUE)) {
          return false;
        }
      }
      if (written == 0) {
        return false;
      }
      ptr += written;
      remaining -= written;
    }
    return true;
  }

  bool ReadFrame(Opcode& opcode_out, std::vector<uint8_t>& payload_out) {
    uint8_t header[kFrameHeaderBytes] = {};
    if (!ReadExact(header, kFrameHeaderBytes)) {
      return false;
    }
    ByteReader hr(header, kFrameHeaderBytes);
    uint32_t payload_len = 0;
    uint8_t raw_opcode = 0;
    if (!hr.readU32(payload_len) || !hr.readU8(raw_opcode)) {
      return false;
    }
    if (payload_len > kMaxPayloadBytes) {
      return false;
    }
    payload_out.resize(payload_len);
    if (payload_len > 0 && !ReadExact(payload_out.data(), payload_len)) {
      return false;
    }
    opcode_out = static_cast<Opcode>(raw_opcode);
    return true;
  }

 private:
  bool ReadExact(void* dst, size_t len) {
    auto* ptr = static_cast<uint8_t*>(dst);
    size_t remaining = len;
    while (remaining > 0) {
      if (pipe_ == INVALID_HANDLE_VALUE ||
          cancelled_.load(std::memory_order_acquire)) {
        return false;
      }
      const DWORD chunk =
          remaining > 0x7FFFFFFFu ? 0x7FFFFFFFu : static_cast<DWORD>(remaining);
      ResetEvent(read_event_);
      OVERLAPPED ov = {};
      ov.hEvent = read_event_;
      DWORD got = 0;
      BOOL ok = ReadFile(pipe_, ptr, chunk, &got, &ov);
      if (!ok) {
        const DWORD err = GetLastError();
        if (err != ERROR_IO_PENDING) {
          return false;
        }
        if (!GetOverlappedResult(pipe_, &ov, &got, TRUE)) {
          return false;
        }
      }
      if (got == 0) {
        return false;
      }
      ptr += got;
      remaining -= got;
    }
    return true;
  }

  HANDLE pipe_ = INVALID_HANDLE_VALUE;
  HANDLE read_event_ = nullptr;
  HANDLE write_event_ = nullptr;
  std::atomic<bool> cancelled_{false};
  std::mutex write_mutex_;
};

}  // namespace ipc
}  // namespace webview_cef

#endif  // WEBVIEW_CEF_IPC_PIPE_H_

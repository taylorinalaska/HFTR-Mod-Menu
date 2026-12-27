// hfctl <-> hfbridge wire protocol (version 1).
// Transport: named pipe \\.\pipe\hfbridge-<pid>, byte mode, one client at a time.
// Frame: uint32 little-endian payload length, then UTF-8 payload.
// Request payload: a command line, e.g. "cvar get r_Width".
// Response payload: first line "ok" or "err <code> <message>", remaining lines are the result body.
#pragma once
#include <windows.h>
#include <string>

#define HF_PROTO_VERSION 1
#define HF_BRIDGE_VERSION "0.2.0"
#define HF_PIPE_PREFIX L"\\\\.\\pipe\\hfbridge-"
#define HF_MAX_FRAME (16u * 1024u * 1024u)

namespace hf {

inline bool ReadAll(HANDLE h, void* buf, DWORD n) {
    BYTE* p = (BYTE*)buf;
    while (n) {
        DWORD got = 0;
        if (!ReadFile(h, p, n, &got, nullptr) || got == 0) return false;
        p += got; n -= got;
    }
    return true;
}

inline bool WriteAll(HANDLE h, const void* buf, DWORD n) {
    const BYTE* p = (const BYTE*)buf;
    while (n) {
        DWORD put = 0;
        if (!WriteFile(h, p, n, &put, nullptr)) return false;
        p += put; n -= put;
    }
    return true;
}

inline bool ReadFrame(HANDLE h, std::string& out) {
    DWORD len = 0;
    if (!ReadAll(h, &len, 4) || len > HF_MAX_FRAME) return false;
    out.resize(len);
    return len == 0 || ReadAll(h, &out[0], len);
}

inline bool WriteFrame(HANDLE h, const std::string& s) {
    DWORD len = (DWORD)s.size();
    return WriteAll(h, &len, 4) && (len == 0 || WriteAll(h, s.data(), len));
}

}  // namespace hf

// SPDX-License-Identifier: GPL-3.0-or-later

#include "wrappers/clipboard_host.h"

#include <windows.h>

#include <string>

#include "base/log.h"
#include "ikernel/pasteboard.h"
#include "xnu/signals.h"

namespace idw::clipboard_host {
namespace {

namespace pasteboard = ikernel::pasteboard;

constexpr UINT kInFront = WM_APP, kGive = WM_APP + 1;

HWND g_phone, g_window;
DWORD g_seen;            // the number of the clipboard's content that iOS has, or need not have
std::string g_identity;  // of the pasteboard's content that Windows has, or need not have

bool open_clipboard() {
  constexpr int kTries = 10;
  for (int i = 0; i < kTries; ++i) {
    if (OpenClipboard(g_window)) return true;
    Sleep(10);  // another program has it open
  }
  return false;
}

std::string text_of_clipboard() {
  // Password managers mark what nobody else is to keep.
  static const UINT kPrivate = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
  std::string out;
  if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || IsClipboardFormatAvailable(kPrivate) || !open_clipboard()) return out;
  const HANDLE data = GetClipboardData(CF_UNICODETEXT);
  if (const auto* text = data ? static_cast<const wchar_t*>(GlobalLock(data)) : nullptr) {
    std::wstring lines;
    for (const wchar_t* p = text; *p; ++p)
      if (*p != L'\r' || p[1] != L'\n') lines += *p;
    out.resize(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, lines.data(), static_cast<int>(lines.size()), nullptr, 0, nullptr, nullptr)));
    WideCharToMultiByte(CP_UTF8, 0, lines.data(), static_cast<int>(lines.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    GlobalUnlock(data);
  }
  CloseClipboard();
  return out;
}

void put_on_clipboard(const std::string& text) {
  std::wstring wide(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0)), 0);
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), static_cast<int>(wide.size()));
  std::wstring lines;
  for (size_t i = 0; i < wide.size(); ++i) {
    if (wide[i] == L'\n' && (!i || wide[i - 1] != L'\r')) lines += L'\r';
    lines += wide[i];
  }
  const size_t size = (lines.size() + 1) * sizeof(wchar_t);
  const HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, size);
  if (!data) return;
  memcpy(GlobalLock(data), lines.c_str(), size);
  GlobalUnlock(data);
  if (open_clipboard()) {
    if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, data)) GlobalFree(data);
    CloseClipboard();
    g_seen = GetClipboardSequenceNumber();
  } else {
    GlobalFree(data);
  }
}

void to_phone() {
  const DWORD now = GetClipboardSequenceNumber();
  if (now == g_seen) return;
  g_seen = now;
  const std::string text = text_of_clipboard();
  if (text.empty()) return;
  const std::string identity = pasteboard::write(text);
  if (!identity.empty()) g_identity = identity;
}

void to_windows() {
  constexpr int kTries = 10;
  constexpr DWORD kBetween = 50;
  pasteboard::Content content;
  for (int i = 0; !pasteboard::read(&content); ++i) {
    if (i == kTries) return;
    Sleep(kBetween);
  }
  if (content.identity == g_identity) return;
  g_identity = content.identity;
  if (!content.text.empty()) put_on_clipboard(content.text);
}

LRESULT CALLBACK handle(HWND window, UINT message, WPARAM w, LPARAM l) {
  if (message == kGive) {
    const std::string identity = pasteboard::write(*reinterpret_cast<const std::string*>(l));
    if (!identity.empty()) g_identity = identity;
    return !identity.empty();
  }
  if (message == kInFront || (message == WM_CLIPBOARDUPDATE && GetForegroundWindow() == g_phone)) to_phone();
  return DefWindowProcW(window, message, w, l);
}

void* run(void* made) {
  constexpr DWORD kLookForFolder = 3000;
  constexpr DWORD kSettle = 100;  // a copy is several files
  WNDCLASSW kind{};
  kind.lpfnWndProc = handle;
  kind.hInstance = GetModuleHandleW(nullptr);
  kind.lpszClassName = L"iBolo64Clipboard";
  RegisterClassW(&kind);
  g_window = CreateWindowW(kind.lpszClassName, nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, kind.hInstance, nullptr);
  if (!g_window || !AddClipboardFormatListener(g_window)) logf("ikernel: no clipboard (error %lu)", GetLastError());
  SetEvent(made);
  // What was copied in an earlier session is no news.
  pasteboard::Content old;
  if (pasteboard::read(&old)) g_identity = old.identity;
  for (HANDLE changes = INVALID_HANDLE_VALUE;;) {
    if (changes == INVALID_HANDLE_VALUE) {
      changes = FindFirstChangeNotificationW(pasteboard::folder().c_str(), TRUE,
                                             FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
    }
    const bool watches = changes != INVALID_HANDLE_VALUE;
    const DWORD what = MsgWaitForMultipleObjects(watches, &changes, FALSE, watches ? INFINITE : kLookForFolder, QS_ALLINPUT);
    if (watches && what == WAIT_OBJECT_0) {
      Sleep(kSettle);
      if (!FindNextChangeNotification(changes)) {
        FindCloseChangeNotification(changes);
        changes = INVALID_HANDLE_VALUE;
      }
      to_windows();
    }
    for (MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&message);
  }
}

}  // namespace

bool start(HWND window) {
  g_phone = window;
  const HANDLE made = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!made || !idroid::start_kernel_thread(run, made)) return false;
  WaitForSingleObject(made, INFINITE);
  CloseHandle(made);
  return true;
}
void in_front() {
  if (g_window) PostMessageW(g_window, kInFront, 0, 0);
}
bool give(const std::string& text) { return g_window && SendMessageW(g_window, kGive, 0, reinterpret_cast<LPARAM>(&text)); }

}  // namespace idw::clipboard_host

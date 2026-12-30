#pragma once

#include "platform/windows.h"
#include <richedit.h>
#include <string>
#include <string_view>

namespace codeEditor {
void initialize(HWND editor);
std::wstring richText(HWND editor);
// Only for documents opened with embedded NULs. Keep the same mapping
// throughout the editing session so undo can restore a removed NUL.
void escapeBodyNuls(std::wstring& text);
void unescapeBodyNuls(std::wstring& text);
bool loadPlainText(HWND editor, const wchar_t* value);
// Insert at the end of a read-only response without moving the selection.
bool appendResponseText(HWND editor, std::wstring_view text);
void style(HWND editor, bool json, COLORREF foreground);
void restyleEditable(HWND editor, bool json, COLORREF foreground, int line);
bool jsonValueSelection(const std::wstring& text, size_t hit, CHARRANGE& range);
}

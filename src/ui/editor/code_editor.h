#pragma once

#include "platform/windows.h"
#include <richedit.h>
#include <string>

namespace codeEditor {
std::wstring richText(HWND editor);
bool loadPlainText(HWND editor, const wchar_t* value);
void style(HWND editor, bool json, COLORREF foreground);
void restyleEditable(HWND editor, bool json, COLORREF foreground, int line);
bool jsonValueSelection(const std::wstring& text, size_t hit, CHARRANGE& range);
}

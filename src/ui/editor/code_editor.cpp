#include "ui/editor/code_editor.h"
#include "ui/theme.h"
#include <richole.h>
#include <tom.h>
#include <algorithm>
#include <climits>
#include <cstring>

namespace codeEditor {
using std::wstring;

// Win32 text controls stop at NUL. Use its visible control picture, and
// quote literal control pictures with the ESC picture to keep them distinct.
static constexpr wchar_t nulPicture = L'\u2400', escapePicture = L'\u241B';

void escapeBodyNuls(wstring& text) {
    const auto extra = std::count_if(text.begin(), text.end(), [](wchar_t ch) {
        return ch == nulPicture || ch == escapePicture;
    });
    size_t src = text.size();
    text.resize(src + extra);
    size_t dst = text.size();
    while (src) {
        const auto ch = text[--src];
        text[--dst] = ch == L'\0' ? nulPicture : ch;
        if (ch == nulPicture || ch == escapePicture) text[--dst] = escapePicture;
    }
}

void unescapeBodyNuls(wstring& text) {
    size_t dst = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const auto ch = text[i];
        if (ch == escapePicture && i + 1 < text.size() &&
            (text[i + 1] == nulPicture || text[i + 1] == escapePicture))
            text[dst++] = text[++i];
        else
            text[dst++] = ch == nulPicture ? L'\0' : ch;
    }
    text.resize(dst);
}

void initialize(HWND editor) {
    SendMessageW(editor, EM_SETBKGNDCOLOR, 0, ui::theme::COLOR_EDITOR_FACE);
    SendMessageW(editor, EM_SETTARGETDEVICE, 0, 1);
    // Font fallback can make a single CJK line taller. Set the default on the
    // empty editor so even unstyled and incrementally loaded text inherits it.
    PARAFORMAT2 paragraph{};
    paragraph.cbSize = sizeof(paragraph);
    paragraph.dwMask = PFM_LINESPACING;
    paragraph.bLineSpacingRule = tomLineSpaceExactly;
    paragraph.dyLineSpacing = MulDiv(ui::theme::EDITOR_LINE_HEIGHT, 1440, 96); // DIPs to twips
    SendMessageW(editor, EM_SETPARAFORMAT, SPF_SETDEFAULT, (LPARAM)&paragraph);
}

// Rich Edit character positions use a single CR for each paragraph. Read that
// same representation for coloring, hit testing and search selection offsets.
wstring richText(HWND editor) {
    GETTEXTLENGTHEX length{GTL_NUMCHARS | GTL_PRECISE, 1200};
    auto count = (size_t)SendMessageW(editor, EM_GETTEXTLENGTHEX, (WPARAM)&length, 0);
    wstring value(count + 1, L'\0');
    GETTEXTEX get{};
    get.cb = (DWORD)(value.size() * sizeof(wchar_t));
    get.codepage = 1200;
    auto copied = SendMessageW(editor, EM_GETTEXTEX, (WPARAM)&get, (LPARAM)value.data());
    value.resize((size_t)copied);
    return value;
}

static void styleRange(HWND editor, bool json, COLORREF foreground, int line) {
    const auto startLine = line < 0 ? -1 : SendMessageW(editor, EM_LINEINDEX, line, 0);
    const auto endLine = startLine < 0 ? -1 : startLine + SendMessageW(editor, EM_LINELENGTH, startLine, 0);
    const bool partial = startLine >= 0 && endLine > startLine;
    CHARFORMAT2W format{};
    format.cbSize = sizeof(format);
    format.dwMask = CFM_COLOR | CFM_BOLD | CFM_BACKCOLOR;
    format.crTextColor = foreground;
    format.dwEffects = CFE_AUTOBACKCOLOR;
    if (partial) SendMessageW(editor, EM_SETSEL, startLine, endLine);
    SendMessageW(editor, EM_SETCHARFORMAT, partial ? SCF_SELECTION : SCF_ALL, (LPARAM)&format);
    format.dwMask = CFM_COLOR | CFM_BOLD;
    format.dwEffects = 0;
    // Bound per-token native messages for large request and response bodies.
    if (json && GetWindowTextLengthW(editor) <= 512 * 1024) {
        wstring text = richText(editor);
        size_t first = text.find_first_not_of(L" \t\r\n");
        if (first != wstring::npos && (text[first] == L'{' || text[first] == L'[')) {
            size_t spans = 0;
            const size_t limit = partial ? std::min(text.size(), (size_t)endLine) : text.size();
            for (size_t i = partial ? (size_t)startLine : 0; i < limit && spans < 20000;) {
                size_t start = i;
                COLORREF color = ui::theme::COLOR_JSON_PUNCTUATION;
                bool bold = false;
                if (text[i] == L'"') {
                    ++i;
                    while (i < text.size()) {
                        if (text[i] == L'\\') {
                            i = std::min(text.size(), i + 2);
                            continue;
                        }
                        if (text[i++] == L'"') break;
                    }
                    size_t next = text.find_first_not_of(L" \t\r\n", i);
                    bold = next != wstring::npos && text[next] == L':';
                    color = bold ? ui::theme::COLOR_JSON_KEY : ui::theme::COLOR_JSON_STRING;
                } else if (text[i] == L'-' || (text[i] >= L'0' && text[i] <= L'9')) {
                    ++i;
                    while (i < text.size() &&
                           ((text[i] >= L'0' && text[i] <= L'9') || text[i] == L'.' || text[i] == L'e' ||
                            text[i] == L'E' || text[i] == L'+' || text[i] == L'-'))
                        ++i;
                    color = ui::theme::COLOR_JSON_NUMBER;
                } else if (text.compare(i, 4, L"true") == 0 || text.compare(i, 4, L"null") == 0) {
                    i += 4;
                    color = ui::theme::COLOR_JSON_LITERAL;
                } else if (text.compare(i, 5, L"false") == 0) {
                    i += 5;
                    color = ui::theme::COLOR_JSON_LITERAL;
                } else {
                    ++i;
                    continue;
                }
                format.crTextColor = color;
                format.dwEffects = bold ? CFE_BOLD : 0;
                SendMessageW(editor, EM_SETSEL, (WPARAM)start, (LPARAM)i);
                SendMessageW(editor, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&format);
                ++spans;
            }
        }
    }
}

void style(HWND editor, bool json, COLORREF foreground) {
    styleRange(editor, json, foreground, -1);
}

static ITextDocument* textDocument(HWND editor) {
    IUnknown* richEdit = nullptr;
    ITextDocument* document = nullptr;
    SendMessageW(editor, EM_GETOLEINTERFACE, 0, (LPARAM)&richEdit);
    if (richEdit) {
        richEdit->QueryInterface(__uuidof(ITextDocument), (void**)&document);
        richEdit->Release();
    }
    return document;
}

bool appendResponseText(HWND editor, std::wstring_view text) {
    // A TOM range is independent of the user's selection. EM_REPLACESEL would
    // scroll to the tail and force layout of all preceding paragraphs.
    auto* document = textDocument(editor);
    if (!document) return false;
    ITextRange* tail = nullptr;
    document->Range(LONG_MAX, LONG_MAX, &tail);
    document->Release();
    if (!tail) return false;
    auto chunk = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
    bool ok = false;
    if (chunk) {
        SendMessageW(editor, EM_SETREADONLY, FALSE, 0);
        // CRLF is stored as one CR. Rich Edit returns S_FALSE for that
        // normalization even when every character has been inserted.
        ok = SUCCEEDED(tail->SetText(chunk));
        SendMessageW(editor, EM_SETREADONLY, TRUE, 0);
        SysFreeString(chunk);
    }
    tail->Release();
    return ok;
}

void restyleEditable(HWND editor, bool json, COLORREF foreground, int line) {
    auto* document = textDocument(editor);
    if (!document) return;
    // Syntax colors are presentation, not edits: keep the user's undo/redo history intact.
    if (FAILED(document->Undo(tomSuspend, nullptr))) {
        document->Release();
        return;
    }
    CHARRANGE selection{};
    POINT scroll{};
    SendMessageW(editor, EM_EXGETSEL, 0, (LPARAM)&selection);
    SendMessageW(editor, EM_GETSCROLLPOS, 0, (LPARAM)&scroll);
    const LRESULT modified = SendMessageW(editor, EM_GETMODIFY, 0, 0);
    const LRESULT eventMask = SendMessageW(editor, EM_SETEVENTMASK, 0, 0);
    const bool visible = (GetWindowLongPtrW(editor, GWL_STYLE) & WS_VISIBLE) != 0;
    if (visible) SendMessageW(editor, WM_SETREDRAW, FALSE, 0);
    styleRange(editor, json, foreground, line);
    SendMessageW(editor, EM_EXSETSEL, 0, (LPARAM)&selection);
    SendMessageW(editor, EM_SETSCROLLPOS, 0, (LPARAM)&scroll);
    SendMessageW(editor, EM_SETMODIFY, modified, 0);
    SendMessageW(editor, EM_SETEVENTMASK, 0, eventMask);
    document->Undo(tomResume, nullptr);
    document->Release();
    if (visible) {
        SendMessageW(editor, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(editor, nullptr, FALSE);
    }
}

struct PlainBodyStream {
    const char* data;
    size_t remaining;
};
DWORD CALLBACK readPlainBody(DWORD_PTR cookie, LPBYTE buffer, LONG count, LONG* copied) {
    auto& source = *(PlainBodyStream*)cookie;
    *copied = (LONG)std::min(source.remaining, (size_t)count);
    std::memcpy(buffer, source.data, (size_t)*copied);
    source.data += *copied;
    source.remaining -= (size_t)*copied;
    return 0;
}

bool loadPlainText(HWND h, const wchar_t* value) {
    const size_t length = wcslen(value);
    const LRESULT limit = SendMessageW(h, EM_GETLIMITTEXT, 0, 0);
    if (length > (size_t)limit) SendMessageW(h, EM_EXLIMITTEXT, 0, (LPARAM)length);
    // Streaming a long paragraph forces repeated layout as chunks arrive.
    // Use one UTF-16 replacement, except for prefixes Rich Edit may parse as RTF.
    SETTEXTEX options{ST_DEFAULT, 1200};
    const bool rtf = wcsncmp(value, L"{\\rtf", 5) == 0 || wcsncmp(value, L"{urtf", 5) == 0;
    bool loaded = !rtf && SendMessageW(h, EM_SETTEXTEX, (WPARAM)&options, (LPARAM)value) != 0;
    if (!loaded) {
        PlainBodyStream source{(const char*)value, length * sizeof(wchar_t)};
        EDITSTREAM stream{};
        stream.dwCookie = (DWORD_PTR)&source;
        stream.pfnCallback = readPlainBody;
        SendMessageW(h, EM_STREAMIN, SF_TEXT | SF_UNICODE, (LPARAM)&stream);
        loaded = stream.dwError == 0 && !source.remaining;
    }
    if (length > (size_t)limit) SendMessageW(h, EM_EXLIMITTEXT, 0, limit);
    SendMessageW(h, EM_SETSEL, 0, 0);
    SendMessageW(h, EM_EMPTYUNDOBUFFER, 0, 0);
    SendMessageW(h, EM_SETMODIFY, FALSE, 0);
    return loaded;
}

bool jsonValueSelection(const wstring& text, size_t hit, CHARRANGE& range) {
    size_t first = text.find_first_not_of(L" \t\r\n");
    if (first == wstring::npos || wstring(L"{[\"").find(text[first]) == wstring::npos) return false;
    // A JSON string cannot contain a literal line break.
    size_t cursor = text.find_last_of(L"\r\n", hit);
    cursor = cursor == wstring::npos ? 0 : cursor + 1;
    while (cursor <= hit) {
        size_t open = text.find(L'"', cursor);
        if (open == wstring::npos || open > hit) return false;
        size_t close = open + 1;
        while (close < text.size() && text[close] != L'"') {
            if (text[close] == L'\r' || text[close] == L'\n') return false;
            close += text[close] == L'\\' ? 2 : 1;
        }
        if (close >= text.size()) return false;
        if (hit <= close) {
            size_t next = text.find_first_not_of(L" \t\r\n", close + 1);
            if (next != wstring::npos && text[next] == L':') return false;
            range = {(LONG)(open + 1), (LONG)close};
            return true;
        }
        cursor = close + 1;
    }
    return false;
}

} // namespace codeEditor

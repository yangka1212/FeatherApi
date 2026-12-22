#include "ui/response/response_search.h"
#include "ui/theme.h"
#include "ui/editor/code_editor.h"
#include <algorithm>

using std::wstring;

void ResponseSearch::reset() {
    query_.clear();
    index_ = {};
    highlights_.clear();
    highlightLength_ = 0;
    highlightCurrent_ = wstring::npos;
}

void ResponseSearch::search(HWND editor, bool richEdit, const wstring& query) {
    if (query==query_) return;
    query_=query;
    if (query.empty()) {
        index_ = {};
        return;
    }
    if (!index_.indexed()) {
        if (richEdit)
            index_.setText(codeEditor::richText(editor));
        else {
            const int length = GetWindowTextLengthW(editor);
            wstring text(static_cast<size_t>(length) + 1, L'\0');
            text.resize(GetWindowTextW(editor, text.data(), length + 1));
            index_.setText(std::move(text));
        }
    }
    index_.search(query);
}

void ResponseSearch::paint(HWND editor, size_t queryLength, size_t current) {
    if (painting_) return;
    std::vector<size_t> visible;
    if (!index_.positions.empty()) {
        // Only decorate visible portions of lines. Even a multi-megabyte raw
        // line can have millions of matches outside the horizontal viewport.
        RECT viewport{};
        SendMessageW(editor, EM_GETRECT, 0, (LPARAM)&viewport);
        if (viewport.right > viewport.left && viewport.bottom > viewport.top) {
            POINTL bottom{viewport.right - 1, viewport.bottom - 1};
            LRESULT lastChar = SendMessageW(editor, EM_CHARFROMPOS, 0, (LPARAM)&bottom);
            int firstLine = (int)SendMessageW(editor, EM_GETFIRSTVISIBLELINE, 0, 0);
            int lastLine = (int)SendMessageW(editor, EM_EXLINEFROMCHAR, 0, lastChar);
            for (int line = firstLine; line <= lastLine; ++line) {
                LRESULT start = SendMessageW(editor, EM_LINEINDEX, line, 0);
                if (start < 0) break;
                POINTL origin{};
                SendMessageW(editor, EM_POSFROMCHAR, (WPARAM)&origin, start);
                LONG y = std::clamp(origin.y, viewport.top, viewport.bottom - 1);
                POINTL left{viewport.left, y}, right{viewport.right - 1, y};
                LRESULT begin = SendMessageW(editor, EM_CHARFROMPOS, 0, (LPARAM)&left);
                LRESULT end = SendMessageW(editor, EM_CHARFROMPOS, 0, (LPARAM)&right);
                if (begin < 0 || end < begin) continue;
                size_t earliest = (size_t)begin >= queryLength ? (size_t)begin - queryLength + 1 : 0;
                index_.positions.appendRange(earliest, static_cast<size_t>(end), visible);
            }
        }
        if (current != wstring::npos) visible.push_back(current);
        std::sort(visible.begin(), visible.end());
        visible.erase(std::unique(visible.begin(), visible.end()), visible.end());
    }
    if (visible.empty() && highlights_.empty()) return;
    if (visible == highlights_ && highlightLength_ == queryLength && highlightCurrent_ == current) return;
    painting_ = true;
    CHARRANGE selection{};
    POINT scroll{};
    SendMessageW(editor, EM_EXGETSEL, 0, (LPARAM)&selection);
    SendMessageW(editor, EM_GETSCROLLPOS, 0, (LPARAM)&scroll);
    LRESULT modified = SendMessageW(editor, EM_GETMODIFY, 0, 0);
    SendMessageW(editor, WM_SETREDRAW, FALSE, 0);
    CHARFORMAT2W format{};
    format.cbSize = sizeof(format);
    format.dwMask = CFM_BACKCOLOR;
    format.dwEffects = CFE_AUTOBACKCOLOR;
    // Adjacent hits of the same color can share a single Rich Edit range.
    // Split at the current hit to preserve the stronger selection color.
    auto paintRuns = [&](const std::vector<size_t>& hits, size_t length, bool clear) {
        for (size_t i = 0; i < hits.size();) {
            const size_t first = hits[i++];
            const bool active = !clear && first == current;
            size_t end = first + length;
            while (i < hits.size() && hits[i] == end && (clear || (!active && hits[i] != current))) {
                end += length;
                ++i;
            }
            format.crBackColor = active ? ui::theme::COLOR_MATCH_ACTIVE : ui::theme::COLOR_MATCH_OTHER;
            SendMessageW(editor, EM_SETSEL, first, end);
            SendMessageW(editor, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&format);
        }
    };
    paintRuns(highlights_, highlightLength_, true);
    format.dwEffects = 0;
    paintRuns(visible, queryLength, false);
    SendMessageW(editor, EM_EXSETSEL, 0, (LPARAM)&selection);
    SendMessageW(editor, EM_SETSCROLLPOS, 0, (LPARAM)&scroll);
    SendMessageW(editor, EM_SETMODIFY, modified, 0);
    SendMessageW(editor, WM_SETREDRAW, TRUE, 0);
    highlights_ = std::move(visible);
    highlightLength_ = queryLength;
    highlightCurrent_ = current;
    painting_ = false;
    // Formatting with redraw disabled invalidates Rich Edit's cached pixels.
    // Even inside WM_PAINT, repaint the full client: a scroll's
    // original dirty strip no longer covers everything that needs refreshing.
    InvalidateRect(editor, nullptr, TRUE);
}

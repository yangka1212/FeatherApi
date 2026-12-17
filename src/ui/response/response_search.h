#pragma once

#include "domain/interaction_state.h"
#include "platform/windows.h"

// One cache per response control. Tab state holds only the query and cursor.
class ResponseSearch {
public:
    void reset();
    void search(HWND editor, bool richEdit, const std::wstring& query);
    void paint(HWND editor, size_t queryLength, size_t current);
    const MatchPositions& matches() const { return index_.positions; }
    bool indexed() const { return index_.indexed(); }

private:
    ResponseMatches index_;
    std::wstring query_;
    std::vector<size_t> highlights_;
    size_t highlightLength_ = 0, highlightCurrent_ = std::wstring::npos;
    bool painting_ = false;
};

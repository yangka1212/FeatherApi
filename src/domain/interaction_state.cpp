#include "domain/interaction_state.h"
#include <algorithm>
#include <string_view>

void MatchPositions::build(std::wstring_view text, std::wstring_view query) {
    *this = {};
    if (query.empty()) return;

    // Stay sparse until storing the offsets would cost more than the bitmap.
    // Continue from the next non-overlapping match when changing formats.
    const size_t blocks = (text.size() + width - 1) / width;
    const size_t threshold = blocks * (sizeof(Block) / sizeof(uint32_t));
    size_t pos = text.find(query);
    while (pos != std::wstring_view::npos && pos <= UINT32_MAX && offsets_.size() < threshold) {
        offsets_.push_back(static_cast<uint32_t>(pos));
        pos = text.find(query, pos + query.size());
    }
    if (pos == std::wstring_view::npos) return;

    blocks_.resize(blocks);
    auto mark = [&](size_t offset) { blocks_[offset / width].hits[offset % width] = true; };
    for (auto offset : offsets_) mark(offset);
    std::vector<uint32_t>().swap(offsets_);
    if (query.size() == 1) {
        // Common one-character queries can hit nearly every character.
        for (; pos < text.size(); ++pos)
            if (text[pos] == query.front()) mark(pos);
    } else {
        for (; pos != std::wstring_view::npos; pos = text.find(query, pos + query.size())) mark(pos);
    }
    for (auto& block : blocks_) {
        block.before = total_;
        total_ += block.hits.count();
    }
}

size_t MatchPositions::indexOf(size_t position) const {
    if (blocks_.empty()) {
        const auto it = std::lower_bound(offsets_.begin(), offsets_.end(), position);
        return it != offsets_.end() && *it == position ? static_cast<size_t>(it - offsets_.begin())
                                                      : std::wstring::npos;
    }
    if (position / width >= blocks_.size()) return std::wstring::npos;
    const auto& block = blocks_[position / width];
    const size_t bit = position % width;
    if (!block.hits[bit]) return std::wstring::npos;
    // Keep only the bits strictly before the selected character.
    return block.before + (block.hits << (width - bit)).count();
}

size_t MatchPositions::operator[](size_t index) const {
    if (index >= size()) return std::wstring::npos;
    if (blocks_.empty()) return offsets_[index];
    // Empty blocks can share the next non-empty block's prefix count.
    const auto it = std::upper_bound(blocks_.begin(), blocks_.end(), index,
        [](size_t n, const Block& block) { return n < block.before; }) - 1;
    size_t remaining = index - it->before;
    for (size_t bit = 0; bit < width; ++bit) {
        if (!it->hits[bit]) continue;
        if (!remaining) return static_cast<size_t>(it - blocks_.begin()) * width + bit;
        --remaining;
    }
    return std::wstring::npos;
}

void MatchPositions::appendRange(size_t first, size_t last, std::vector<size_t>& output) const {
    if (blocks_.empty()) {
        for (auto it = std::lower_bound(offsets_.begin(), offsets_.end(), first);
             it != offsets_.end() && *it <= last; ++it) output.push_back(*it);
        return;
    }
    // Paint only the viewport. Avoid binary searching the index per character.
    last = std::min(last, blocks_.size() * width - 1);
    for (size_t pos = first; pos <= last; ++pos)
        if (blocks_[pos / width].hits[pos % width]) output.push_back(pos);
}

void ResponseMatches::setText(std::wstring content) {
    for (auto& ch : content) ch = static_cast<wchar_t>(std::towlower(ch));
    text_ = std::move(content);
    indexed_ = true;
    positions = {};
}

void ResponseMatches::search(std::wstring query) {
    for (auto& ch : query) ch = static_cast<wchar_t>(std::towlower(ch));
    positions.build(text_, query);
}

namespace {
// Walk the same ordered structure as WorkspaceContent::add, comparing in
// place. Read-only checks never allocate another copy of the request tree.
struct WorkspaceComparison {
    const WorkspaceContent& saved;
    size_t index = 0;

    bool consume(std::string_view value) {
        return index < saved.catalog.size() && saved.catalog[index++] == value;
    }

    bool matches(const ApiFolder& folder) {
        if (!consume("folder") || !consume(folder.id) || !consume(folder.name)) return false;
        for (const auto& child : folder.children)
            if (!matches(*child)) return false;
        for (const auto& request : folder.requests) {
            if (!consume("request") || !consume(request->id)) return false;
            const auto r = saved.requests.find(request->id);
            if (r == saved.requests.end() || !r->second.matches(*request)) return false;
            for (const auto& item : request->cases) {
                if (!consume("case") || !consume(item->id)) return false;
                const auto c = saved.cases.find(item->id);
                if (c == saved.cases.end() || !c->second.matches(*item)) return false;
            }
            if (!consume("end-request")) return false;
        }
        return consume("end-folder");
    }
};
}

bool WorkspaceContent::matches(const AppData& data) const {
    WorkspaceComparison comparison{*this};
    for (const auto& folder : data.folders)
        if (!comparison.matches(*folder)) return false;
    return comparison.index == catalog.size();
}

int tabSelectionAfterClose(int selectedIndex,int closedIndex,int tabCountBeforeClose) {
    if(tabCountBeforeClose<=1)return -1;
    if(closedIndex==selectedIndex)return std::min(closedIndex,tabCountBeforeClose-2);
    return closedIndex<selectedIndex?selectedIndex-1:selectedIndex;
}

bool listCheckboxStateChanged(unsigned oldState,unsigned newState) {
    constexpr unsigned stateImageMask=0xF000;
    const unsigned oldCheck=oldState&stateImageMask,newCheck=newState&stateImageMask;
    return oldCheck!=newCheck&&newCheck!=0;
}

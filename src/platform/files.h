#pragma once

#include <string>

namespace winFiles {
enum class State { Present, Missing, Error };
State state(const std::wstring& path);
bool ensureParentDirectory(const std::wstring& path);
}

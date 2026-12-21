#pragma once

#include <string>
#include <string_view>

std::wstring toWide(const std::string& value);
std::string toUtf8(std::wstring_view value);

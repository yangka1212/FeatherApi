#pragma once

#include <string>

// Limit expansion from indentation while keeping editor output compressible.
inline constexpr std::size_t JsonExpandedByteLimit = 8 * 1024 * 1024;
std::wstring formatJsonForEditor(const std::string& value, bool compact, std::string& formatted,
                                 std::size_t* errorOffset = nullptr);
std::string prettyJson(const std::string& value, bool compact = false);
// CRLF output, with the expansion limit measured before line ending conversion.
std::string formatJsonResponse(const std::string& value);
bool isValidJson(const std::string& value);
std::wstring jsonValidationMessage(const std::string& value, bool includeColumn = true, std::size_t* errorOffset = nullptr);

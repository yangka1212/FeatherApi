#pragma once

#include "domain/models.h"

// Internal record codecs shared by the original JSON format and SQLite.
// The database owns the hierarchy and stores large response bodies separately.
namespace workspace_codec {
std::string requestText(const ApiRequest& request);
std::string caseText(const ApiRequestCase& item);
std::unique_ptr<ApiRequest> parseRequest(const std::string& text);
std::unique_ptr<ApiRequestCase> parseCase(const std::string& text);
}

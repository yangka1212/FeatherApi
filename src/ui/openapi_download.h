#pragma once

#include "application/openapi_import.h"
#include "infrastructure/http_client.h"

// The worker keeps no pointers to live folders or controls.
struct ImportDownload {
    std::string targetId;
    OpenApiImportPlan plan;
    std::wstring error;
    bool cancelled = false;

    void prepare(const HttpResult& result, const std::string& sourceUrl, const std::atomic<bool>& cancel);
};

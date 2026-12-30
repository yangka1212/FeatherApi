#pragma once

#include "domain/interaction_state.h"
#include <atomic>
#include <unordered_set>

struct OpenApiImportSummary {
    int added = 0;
    int overwritten = 0;
    int skipped = 0;
    int skippedOperations = 0;
};

// A worker can prepare these values without touching a live workspace. An
// operation with multiple tags shares one request template across its groups.
struct OpenApiImportPlan {
    struct Group {
        std::string tag;
        std::vector<size_t> requestIndices;
    };
    std::vector<Group> groups;
    std::vector<RequestContent> requests;
    // An unresolved path reference counts once, as its methods are unknown.
    int skippedOperations = 0;
};

bool prepareOpenApiImport(const std::string& document, OpenApiImportPlan& plan, std::wstring& error,
                          const std::string& sourceUrl = {}, const std::atomic<bool>* cancel = nullptr);
OpenApiImportSummary previewOpenApiImport(const ApiFolder& target, const OpenApiImportPlan& plan);
OpenApiImportSummary applyOpenApiImport(ApiFolder& target, const OpenApiImportPlan& plan, bool overwrite,
                                        std::unordered_set<std::string>* changedRequests = nullptr);

bool importOpenApiJson(ApiFolder& target, const std::string& document, bool overwrite,
                       OpenApiImportSummary& summary, std::wstring& error,
                       const std::string& sourceUrl = {});

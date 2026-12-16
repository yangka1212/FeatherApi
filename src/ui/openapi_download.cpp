#include "ui/openapi_download.h"

void ImportDownload::prepare(const HttpResult& result, const std::string& sourceUrl,
                             const std::atomic<bool>& cancel) {
    cancelled = result.cancelled || cancel.load();
    if (cancelled) return;
    if (!result.transportSuccess) {
        error = result.errorMessage.empty() ? L"下载 Swagger/OpenAPI 文档失败。" : result.errorMessage;
    } else if (result.statusCode < 200 || result.statusCode >= 300) {
        error = L"下载 Swagger/OpenAPI 文档失败：HTTP " + std::to_wstring(result.statusCode) + L" " + result.statusText;
    } else if (result.truncated) {
        error = L"Swagger/OpenAPI 文档超过 5 MB，已取消导入。";
    } else {
        const auto& source = result.finalUrl.empty() ? sourceUrl : result.finalUrl;
        if (!prepareOpenApiImport(result.rawBody, plan, error, source, &cancel))
            cancelled = cancel.load();
    }
}

#pragma once
#include <atomic>
#include <string>

namespace deepsynth {

struct ApiResult {
    bool ok = false;
    long status = 0;
    std::string body;
    std::string error;
};

class DeepSynthApiClient {
public:
    explicit DeepSynthApiClient(std::string baseUrl = "");

    std::string baseUrl() const;
    void setBaseUrl(const std::string& url);
    bool isCustomerGateway() const;

    ApiResult health(const std::atomic<bool>* cancelFlag = nullptr) const;
    ApiResult generateRole(const std::string& prompt,
                           const std::string& role,
                           const std::string& tier = "lite",
                           const std::atomic<bool>* cancelFlag = nullptr) const;
    ApiResult editPatch(const std::string& feedbackText,
                        const std::string& currentPatchJson,
                        const std::string& sourcePatchId,
                        const std::string& originalPrompt,
                        const std::string& tier = "lite",
                        const std::atomic<bool>* cancelFlag = nullptr,
                        const std::string& sourcePatchReceipt = "") const;
    ApiResult generateArrangement(const std::string& prompt,
                                    double targetMinutes = 1.0,
                                    const std::string& tier = "lite",
                                    const std::atomic<bool>* cancelFlag = nullptr) const;
    ApiResult steerRackParamsLlm(const std::string& prompt,
                                 const std::string& rackInventoryJson,
                                 const std::atomic<bool>* cancelFlag = nullptr) const;

    ApiResult get(const std::string& path,
                  long timeoutSec = 5,
                  const std::atomic<bool>* cancelFlag = nullptr) const;
    ApiResult postJson(const std::string& path,
                       const std::string& jsonBody,
                       const std::string& tier = "",
                       long timeoutSec = 25,
                       const std::atomic<bool>* cancelFlag = nullptr) const;

private:
    std::string activeBaseUrl() const;

    std::string baseUrl_;
    bool explicitBaseUrl_ = false;
};

} // namespace deepsynth

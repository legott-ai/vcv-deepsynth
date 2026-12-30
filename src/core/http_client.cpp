#include "http_client.hpp"
#include "account_session.hpp"

#include <curl/curl.h>
#include <jansson.h>

#include <cstdlib>
#include <mutex>

namespace deepsynth {

namespace {

size_t writeCallback(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

int xferProgressCallback(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    const auto* cancelFlag = static_cast<const std::atomic<bool>*>(clientp);
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        return 1; // Non-zero aborts curl transfer immediately
    }
    return 0;
}

void ensureCurlGlobalInit() {
    static std::once_flag once;
    std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

std::string stripTrailingSlashes(std::string url) {
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    return url;
}

std::string extractGatewayErrorMessage(long status, const std::string& body) {
    if (status == 402) {
        return "Daily 50 credits used (resets 00:00 UTC)";
    }
    if (!body.empty()) {
        json_error_t err;
        json_t* root = json_loads(body.c_str(), 0, &err);
        if (root && json_is_object(root)) {
            if (status == 403) {
                if (json_t* c = json_object_get(root, "code"); c && json_is_string(c) &&
                    std::string(json_string_value(c)) == "email_not_verified") {
                    json_decref(root);
                    return "Verify email at deepsynth.ai";
                }
            }
            const char* msg = nullptr;
            if (json_t* e = json_object_get(root, "error"); e && json_is_string(e)) {
                msg = json_string_value(e);
            } else if (json_t* d = json_object_get(root, "detail"); d && json_is_string(d)) {
                msg = json_string_value(d);
            }
            if (msg && *msg) {
                std::string out(msg);
                json_decref(root);
                if (out.size() > 80) out.resize(80);
                return out;
            }
        }
        if (root) json_decref(root);
    }
    if (status == 401) return "Sign in at deepsynth.ai (50/day)";
    return "HTTP " + std::to_string(status);
}

} // namespace

DeepSynthApiClient::DeepSynthApiClient(std::string baseUrl) {
    setBaseUrl(baseUrl);
}

std::string DeepSynthApiClient::activeBaseUrl() const {
    if (explicitBaseUrl_) {
        return baseUrl_;
    }
    return stripTrailingSlashes(AccountSession::instance().effectiveBaseUrl());
}

std::string DeepSynthApiClient::baseUrl() const {
    return activeBaseUrl();
}

void DeepSynthApiClient::setBaseUrl(const std::string& url) {
    std::string trimmed = stripTrailingSlashes(url);
    if (!trimmed.empty()) {
        baseUrl_ = std::move(trimmed);
        explicitBaseUrl_ = true;
    } else {
        baseUrl_.clear();
        explicitBaseUrl_ = false;
    }
}

bool DeepSynthApiClient::isCustomerGateway() const {
    const std::string base = activeBaseUrl();
    return base == kCustomerApiBase || base == kLegacyCustomerApiBase;
}

ApiResult DeepSynthApiClient::get(const std::string& path,
                                   long timeoutSec,
                                   const std::atomic<bool>* cancelFlag) const {
    ensureCurlGlobalInit();
    ApiResult res;
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        res.error = "cancelled";
        return res;
    }
    CURL* curl = curl_easy_init();
    if (!curl) {
        res.error = "curl_easy_init failed";
        return res;
    }
    std::string url = activeBaseUrl() + path;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSec);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &res.body);
    if (cancelFlag) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferProgressCallback);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool>*>(cancelFlag));
    }

    CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.status);
    if (rc != CURLE_OK) {
        res.error = curl_easy_strerror(rc);
    } else if (res.status >= 200 && res.status < 300) {
        res.ok = true;
    } else {
        res.error = "HTTP " + std::to_string(res.status);
    }
    curl_easy_cleanup(curl);
    return res;
}

ApiResult DeepSynthApiClient::postJson(const std::string& path,
                                       const std::string& jsonBody,
                                       const std::string& tier,
                                       long timeoutSec,
                                       const std::atomic<bool>* cancelFlag) const {
    ensureCurlGlobalInit();
    ApiResult res;
    if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
        res.error = "cancelled";
        return res;
    }

    const std::string base = activeBaseUrl();
    const bool customer = (base == kCustomerApiBase || base == kLegacyCustomerApiBase);
    std::string bearer;
    if (customer) {
        bearer = AccountSession::instance().bearerToken();
        if (bearer.empty()) {
            res.status = 401;
            res.error = "Sign in at deepsynth.ai (50/day)";
            return res;
        }
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        res.error = "curl_easy_init failed";
        return res;
    }

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, "Accept: application/json");
    std::string authHeader;
    std::string tierHeader;
    if (customer) {
        authHeader = "Authorization: Bearer " + bearer;
        headers = curl_slist_append(headers, authHeader.c_str());
    } else if (!tier.empty()) {
        tierHeader = "X-DeepSynth-Tier: " + tier;
        headers = curl_slist_append(headers, tierHeader.c_str());
    }

    std::string url = base + path;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, jsonBody.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(jsonBody.size()));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, customer ? 10L : 3L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSec);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    if (customer) {
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    }
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &res.body);
    if (cancelFlag) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferProgressCallback);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool>*>(cancelFlag));
    }

    CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.status);
    if (rc != CURLE_OK) {
        res.error = curl_easy_strerror(rc);
    } else if (res.status >= 200 && res.status < 300) {
        res.ok = true;
        if (customer && path != "/session" && path != "/session/revoke") {
            AccountSession::instance().recordCreditUsed(res.body);
        }
    } else {
        if (customer) {
            if (res.status == 401) {
                AccountSession::instance().invalidateToken("Session expired");
            } else if (res.status == 402) {
                AccountSession::instance().markCreditsExhausted(res.body);
            }
            res.error = extractGatewayErrorMessage(res.status, res.body);
        } else {
            res.error = "HTTP " + std::to_string(res.status);
        }
    }

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return res;
}

ApiResult DeepSynthApiClient::health(const std::atomic<bool>* cancelFlag) const {
    if (isCustomerGateway()) {
        return postJson("/session", "{}", "", 8, cancelFlag);
    }
    return get("/greenfield/health", 3, cancelFlag);
}

ApiResult DeepSynthApiClient::generateRole(const std::string& prompt,
                                           const std::string& role,
                                           const std::string& tier,
                                           const std::atomic<bool>* cancelFlag) const {
    const bool customer = isCustomerGateway();
    json_t* root = json_object();
    json_object_set_new(root, "prompt", json_string(prompt.c_str()));
    if (!role.empty() && role != "auto") {
        json_object_set_new(root, "role", json_string(role.c_str()));
    }
    if (!customer && !tier.empty()) {
        json_object_set_new(root, "tier", json_string(tier.c_str()));
    }
    char* dumped = json_dumps(root, JSON_COMPACT);
    std::string payload = dumped ? dumped : "{}";
    if (dumped) std::free(dumped);
    json_decref(root);
    return postJson(customer ? "/rack/greenfield/shadow/generate" : "/greenfield/shadow/generate",
                    payload,
                    customer ? "" : tier,
                    customer ? 60 : 25,
                    cancelFlag);
}

ApiResult DeepSynthApiClient::editPatch(const std::string& feedbackText,
                                        const std::string& currentPatchJson,
                                        const std::string& sourcePatchId,
                                        const std::string& originalPrompt,
                                        const std::string& tier,
                                        const std::atomic<bool>* cancelFlag,
                                        const std::string& sourcePatchReceipt) const {
    const bool customer = isCustomerGateway();
    json_t* root = json_object();
    json_object_set_new(root, "feedback_text", json_string(feedbackText.c_str()));
    if (!sourcePatchId.empty()) {
        json_object_set_new(root, "source_patch_id", json_string(sourcePatchId.c_str()));
    }
    if (customer && !sourcePatchReceipt.empty()) {
        json_object_set_new(root, "source_patch_receipt", json_string(sourcePatchReceipt.c_str()));
    }
    if (!originalPrompt.empty()) {
        json_object_set_new(root, "command", json_string(originalPrompt.c_str()));
    }
    if (!customer && !tier.empty()) {
        json_object_set_new(root, "tier", json_string(tier.c_str()));
    }
    if (!currentPatchJson.empty()) {
        json_error_t jerr;
        json_t* patchObj = json_loads(currentPatchJson.c_str(), 0, &jerr);
        if (patchObj) {
            json_object_set_new(root, "current_patch", patchObj);
        }
    }
    char* dumped = json_dumps(root, JSON_COMPACT);
    std::string payload = dumped ? dumped : "{}";
    if (dumped) std::free(dumped);
    json_decref(root);
    return postJson(customer ? "/rack/greenfield/patch_edit" : "/greenfield/patch_edit",
                    payload,
                    customer ? "" : tier,
                    customer ? 60 : 25,
                    cancelFlag);
}

ApiResult DeepSynthApiClient::generateArrangement(const std::string& prompt,
                                                  double targetMinutes,
                                                  const std::string& tier,
                                                  const std::atomic<bool>* cancelFlag) const {
    const bool customer = isCustomerGateway();
    json_t* root = json_object();
    json_object_set_new(root, "command", json_string(prompt.c_str()));
    json_object_set_new(root, "target_minutes", json_real(targetMinutes));
    if (!customer && !tier.empty()) {
        json_object_set_new(root, "tier", json_string(tier.c_str()));
    }
    char* dumped = json_dumps(root, JSON_COMPACT);
    std::string payload = dumped ? dumped : "{}";
    if (dumped) std::free(dumped);
    json_decref(root);
    return postJson(customer ? "/rack/greenfield/arrangement" : "/greenfield/arrangement",
                    payload,
                    customer ? "" : tier,
                    customer ? 60 : 25,
                    cancelFlag);
}

ApiResult DeepSynthApiClient::steerRackParamsLlm(const std::string& prompt,
                                                 const std::string& rackInventoryJson,
                                                 const std::atomic<bool>* cancelFlag) const {
    if (isCustomerGateway()) {
        // Customer gateway has no raw /v1/chat/completions endpoint; PatchPilot falls back cleanly to local deterministic steering.
        ApiResult res;
        res.status = 404;
        res.error = "Local PatchPilot mode on Cloud";
        return res;
    }

    json_t* root = json_object();
    json_t* msgs = json_array();

    json_t* sysMsg = json_object();
    json_object_set_new(sysMsg, "role", json_string("system"));
    json_object_set_new(
        sysMsg,
        "content",
        json_string("You are a VCV Rack patch parameter steering assistant. Given a JSON list of module params and a user request, output ONLY JSON: {\"deltas\": [{\"moduleId\": int, \"paramId\": int, \"toVal\": float, \"reason\": string}]}."));
    json_array_append_new(msgs, sysMsg);

    std::string userContent = "Request: " + prompt + "\nParams: " + rackInventoryJson;
    json_t* usrMsg = json_object();
    json_object_set_new(usrMsg, "role", json_string("user"));
    json_object_set_new(usrMsg, "content", json_string(userContent.c_str()));
    json_array_append_new(msgs, usrMsg);

    json_object_set_new(root, "messages", msgs);
    json_object_set_new(root, "temperature", json_real(0.1));
    json_object_set_new(root, "max_tokens", json_integer(400));

    char* dumped = json_dumps(root, JSON_COMPACT);
    std::string payload = dumped ? dumped : "{}";
    if (dumped) std::free(dumped);
    json_decref(root);
    return postJson("/v1/chat/completions", payload, "", 4, cancelFlag);
}

} // namespace deepsynth

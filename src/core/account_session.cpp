#include "account_session.hpp"

#include <curl/curl.h>
#include <jansson.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>

#if defined(__APPLE__)
#include <stdlib.h>
#elif defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace deepsynth {

namespace {

int64_t nowUnixSec() {
    return static_cast<int64_t>(std::time(nullptr));
}

bool fillRandomBytes(uint8_t* dst, size_t len) {
#if defined(__APPLE__)
    arc4random_buf(dst, len);
    return true;
#elif defined(_WIN32)
    return BCryptGenRandom(nullptr, dst, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    std::ifstream urand("/dev/urandom", std::ios::binary);
    if (!urand.is_open()) return false;
    urand.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(len));
    return urand.good();
#endif
}

std::string toHexLower(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[2 * i] = kHex[(data[i] >> 4) & 0x0F];
        out[2 * i + 1] = kHex[data[i] & 0x0F];
    }
    return out;
}

std::string toUpperAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
    }
    return s;
}

std::string defaultAccountFilePath() {
    const char* home = std::getenv("HOME");
#if defined(_WIN32)
    if (!home || !*home) home = std::getenv("USERPROFILE");
    if (home && *home) return std::string(home) + "\\.deepsynth-vcv-account.json";
    return ".deepsynth-vcv-account.json";
#elif defined(__APPLE__)
    if (home && *home) {
        return std::string(home) + "/Library/Application Support/Rack2/DeepSynth-account.json";
    }
    return "/tmp/DeepSynth-account.json";
#else
    const char* xdg = std::getenv("XDG_DATA_HOME");
    if (xdg && *xdg) {
        return std::string(xdg) + "/Rack2/DeepSynth-account.json";
    }
    if (home && *home) {
        return std::string(home) + "/.local/share/Rack2/DeepSynth-account.json";
    }
    return "/tmp/DeepSynth-account.json";
#endif
}

size_t writeCallback(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

void ensureCurlInit() {
    static std::once_flag once;
    std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

long postBearerSessionEndpoint(const std::string& url,
                               const std::string& bearer,
                               std::string* outBody,
                               long timeoutSec = 10) {
    ensureCurlInit();
    CURL* curl = curl_easy_init();
    if (!curl) return 0;

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, "Accept: application/json");
    std::string auth = "Authorization: Bearer " + bearer;
    headers = curl_slist_append(headers, auth.c_str());

    std::string body = "{}";
    std::string resp;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSec);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp);

    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    if (rc == CURLE_OK) {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (outBody) *outBody = std::move(resp);
    return status;
}

} // namespace

std::string sha256Hex(const std::string& input) {
    static constexpr uint32_t K[64] = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
    };
    auto rotr = [](uint32_t x, uint32_t n) -> uint32_t { return (x >> n) | (x << (32 - n)); };

    uint32_t h[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    };

    const uint64_t bitLen = static_cast<uint64_t>(input.size()) * 8ULL;
    std::string padded = input;
    padded.push_back(static_cast<char>(0x80));
    while ((padded.size() % 64) != 56) {
        padded.push_back('\0');
    }
    for (int shift = 56; shift >= 0; shift -= 8) {
        padded.push_back(static_cast<char>((bitLen >> shift) & 0xFFU));
    }

    for (size_t offset = 0; offset < padded.size(); offset += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            const uint8_t* p = reinterpret_cast<const uint8_t*>(padded.data() + offset + i * 4);
            w[i] = (static_cast<uint32_t>(p[0]) << 24) |
                   (static_cast<uint32_t>(p[1]) << 16) |
                   (static_cast<uint32_t>(p[2]) << 8) |
                   static_cast<uint32_t>(p[3]);
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    uint8_t digest[32];
    for (int i = 0; i < 8; ++i) {
        digest[i * 4 + 0] = static_cast<uint8_t>((h[i] >> 24) & 0xFFU);
        digest[i * 4 + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xFFU);
        digest[i * 4 + 2] = static_cast<uint8_t>((h[i] >> 8) & 0xFFU);
        digest[i * 4 + 3] = static_cast<uint8_t>(h[i] & 0xFFU);
    }
    return toHexLower(digest, 32);
}

std::string currentUtcDayString(int64_t unixSec) {
    std::time_t t = static_cast<std::time_t>(unixSec > 0 ? unixSec : nowUnixSec());
    std::tm tmUtc{};
#if defined(_WIN32)
    gmtime_s(&tmUtc, &t);
#else
    gmtime_r(&t, &tmUtc);
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d",
                  tmUtc.tm_year + 1900, tmUtc.tm_mon + 1, tmUtc.tm_mday);
    return std::string(buf);
}

AccountSession& AccountSession::instance() {
    static AccountSession s;
    return s;
}

AccountSession::AccountSession()
    : storagePath_(defaultAccountFilePath()),
      utcDay_(currentUtcDayString()) {
    std::lock_guard<std::mutex> lk(mu_);
    loadFromDiskLocked();
    const int64_t now = nowUnixSec();
    ensureDayRolledLocked(now);
    expireTokensLocked(now);
}

AccountSession::~AccountSession() {
    pollerStop_.store(true, std::memory_order_release);
    if (pollerThread_.joinable()) {
        pollerThread_.join();
    }
}

void AccountSession::stopPollerLocked() {
    pollerStop_.store(true, std::memory_order_release);
    // Do not join under mu_ if poller can lock mu_: move thread out first.
    std::thread old;
    if (pollerThread_.joinable()) {
        old = std::move(pollerThread_);
    }
    mu_.unlock();
    if (old.joinable()) old.join();
    mu_.lock();
}

void AccountSession::ensureDayRolledLocked(int64_t nowSec) {
    std::string today = currentUtcDayString(nowSec);
    if (utcDay_ != today) {
        utcDay_ = today;
        dailyUsed_ = 0;
        serverRemaining_ = -1;
    }
}

void AccountSession::expireTokensLocked(int64_t nowSec) {
    if (!token_.empty() && expiresAtSec_ > 0 && expiresAtSec_ <= nowSec) {
        token_.clear();
        expiresAtSec_ = 0;
        saveToDiskLocked();
    }
    if (!pendingToken_.empty() && pendingStartedSec_ + kLoginApprovalWindowSec <= nowSec) {
        pendingToken_.clear();
        pendingCode_.clear();
        pendingUrl_.clear();
        pendingStartedSec_ = 0;
    }
}

void AccountSession::loadFromDiskLocked() {
    if (storagePath_.empty()) return;
    std::ifstream ifs(storagePath_);
    if (!ifs.is_open()) return;
    std::stringstream ss;
    ss << ifs.rdbuf();
    std::string raw = ss.str();
    if (raw.empty()) return;

    json_error_t err;
    json_t* root = json_loads(raw.c_str(), 0, &err);
    if (!root || !json_is_object(root)) {
        if (root) json_decref(root);
        return;
    }
    if (json_t* b = json_object_get(root, "backend"); b && json_is_string(b)) {
        std::string s = json_string_value(b);
        backend_ = (s == "local") ? ApiBackend::LOCAL : ApiBackend::CLOUD;
    }
    if (json_t* tok = json_object_get(root, "token"); tok && json_is_string(tok)) {
        token_ = json_string_value(tok);
    }
    if (json_t* exp = json_object_get(root, "expiresAtSec"); exp && json_is_integer(exp)) {
        expiresAtSec_ = static_cast<int64_t>(json_integer_value(exp));
    }
    if (json_t* day = json_object_get(root, "utcDay"); day && json_is_string(day)) {
        utcDay_ = json_string_value(day);
    }
    if (json_t* lim = json_object_get(root, "dailyLimit"); lim && json_is_integer(lim)) {
        dailyLimit_ = std::max(1, static_cast<int>(json_integer_value(lim)));
    }
    if (json_t* used = json_object_get(root, "dailyUsed"); used && json_is_integer(used)) {
        dailyUsed_ = std::max(0, static_cast<int>(json_integer_value(used)));
    }
    if (json_t* rem = json_object_get(root, "serverRemaining"); rem && json_is_integer(rem)) {
        serverRemaining_ = static_cast<int>(json_integer_value(rem));
    }
    json_decref(root);
}

void AccountSession::saveToDiskLocked() const {
    if (storagePath_.empty()) return;
    json_t* root = json_object();
    json_object_set_new(root, "backend", json_string(backend_ == ApiBackend::LOCAL ? "local" : "cloud"));
    if (!token_.empty() && expiresAtSec_ > 0) {
        json_object_set_new(root, "token", json_string(token_.c_str()));
        json_object_set_new(root, "expiresAtSec", json_integer(expiresAtSec_));
    }
    json_object_set_new(root, "utcDay", json_string(utcDay_.c_str()));
    json_object_set_new(root, "dailyLimit", json_integer(dailyLimit_));
    json_object_set_new(root, "dailyUsed", json_integer(dailyUsed_));
    if (serverRemaining_ >= 0) {
        json_object_set_new(root, "serverRemaining", json_integer(serverRemaining_));
    }
    char* dumped = json_dumps(root, JSON_INDENT(2));
    json_decref(root);
    if (!dumped) return;

    std::ofstream ofs(storagePath_, std::ios::trunc);
    if (ofs.is_open()) {
        ofs << dumped;
        ofs.flush();
    }
    std::free(dumped);
#if !defined(_WIN32)
    ::chmod(storagePath_.c_str(), 0600);
#endif
}

bool AccountSession::hasEnvUrlOverride() const {
    const char* env = std::getenv("DEEPSYNTH_API_URL");
    return env && *env;
}

ApiBackend AccountSession::apiBackend() const {
    std::lock_guard<std::mutex> lk(mu_);
    return backend_;
}

void AccountSession::setApiBackend(ApiBackend backend) {
    std::lock_guard<std::mutex> lk(mu_);
    backend_ = backend;
    saveToDiskLocked();
}

std::string AccountSession::effectiveBaseUrl() const {
    if (const char* env = std::getenv("DEEPSYNTH_API_URL"); env && *env) {
        std::string url(env);
        while (!url.empty() && url.back() == '/') url.pop_back();
        return url;
    }
    std::lock_guard<std::mutex> lk(mu_);
    return (backend_ == ApiBackend::LOCAL) ? kLocalDevApiBase : kCustomerApiBase;
}

std::string AccountSession::beginSignIn(std::string* outApprovalCode) {
    std::array<uint8_t, 32> secret{};
    if (!fillRandomBytes(secret.data(), secret.size())) {
        std::lock_guard<std::mutex> lk(mu_);
        lastError_ = "Could not create random challenge";
        return {};
    }
    const int64_t started = nowUnixSec();
    const std::string token = "dsn1." + std::to_string(started) + "." + toHexLower(secret.data(), secret.size());
    const std::string challenge = sha256Hex(token);
    const std::string code = toUpperAscii(challenge.substr(0, 8));
    const std::string url = std::string(kCustomerSignInUrl) + "?t=" + std::to_string(started) +
                            "#native=" + std::to_string(started) + "." + challenge;

    {
        std::lock_guard<std::mutex> lk(mu_);
        stopPollerLocked();
        pendingToken_ = token;
        pendingCode_ = code;
        pendingUrl_ = url;
        pendingStartedSec_ = started;
        lastError_.clear();
        backend_ = ApiBackend::CLOUD;
        saveToDiskLocked();
    }
    if (outApprovalCode) *outApprovalCode = code;
    pollSessionAsync();
    return url;
}

void AccountSession::pollSessionAsync() {
    std::lock_guard<std::mutex> lk(mu_);
    if (pendingToken_.empty()) return;
    stopPollerLocked();
    pollerStop_.store(false, std::memory_order_release);
    pollBusy_.store(true, std::memory_order_release);
    pollerThread_ = std::thread([this]() {
        // Poll every 2.5s up to 5 minutes until approved, cancelled, or window closes cleanly.
        for (int attempt = 0; attempt < 120; ++attempt) {
            if (pollerStop_.load(std::memory_order_acquire)) break;
            if (pollSessionOnce(nullptr)) break;
            {
                std::lock_guard<std::mutex> guard(mu_);
                if (pendingToken_.empty()) break;
            }
            for (int sl = 0; sl < 25; ++sl) {
                if (pollerStop_.load(std::memory_order_acquire)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        pollBusy_.store(false, std::memory_order_release);
    });
}

bool AccountSession::pollSessionOnce(std::string* outError) {
    std::string tok;
    {
        std::lock_guard<std::mutex> lk(mu_);
        expireTokensLocked(nowUnixSec());
        tok = pendingToken_;
    }
    if (tok.empty()) {
        if (outError) *outError = "No pending sign-in request";
        return false;
    }

    std::string body;
    long status = postBearerSessionEndpoint(std::string(kCustomerApiBase) + "/session", tok, &body, 8);
    if (status == 200) {
        json_error_t err;
        json_t* root = json_loads(body.c_str(), 0, &err);
        int64_t expSec = 0;
        if (root && json_is_object(root)) {
            if (json_t* ea = json_object_get(root, "expiresAt"); ea && json_is_integer(ea)) {
                expSec = static_cast<int64_t>(json_integer_value(ea)) / 1000LL;
            }
            json_decref(root);
        } else if (root) {
            json_decref(root);
        }
        const int64_t now = nowUnixSec();
        if (expSec > now) {
            std::lock_guard<std::mutex> lk(mu_);
            if (pendingToken_ == tok) {
                token_ = tok;
                expiresAtSec_ = expSec;
                pendingToken_.clear();
                pendingCode_.clear();
                pendingUrl_.clear();
                pendingStartedSec_ = 0;
                lastError_.clear();
                ensureDayRolledLocked(now);
                saveToDiskLocked();
            }
            return true;
        }
        std::lock_guard<std::mutex> lk(mu_);
        lastError_ = "Invalid session expiry";
        if (outError) *outError = lastError_;
        return false;
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (status == 401) {
        lastError_ = "Waiting for browser approval";
    } else if (status == 0) {
        lastError_ = "Network unreachable";
    } else {
        lastError_ = "HTTP " + std::to_string(status);
    }
    if (outError) *outError = lastError_;
    return false;
}

void AccountSession::cancelPendingSignIn() {
    std::lock_guard<std::mutex> lk(mu_);
    stopPollerLocked();
    pendingToken_.clear();
    pendingCode_.clear();
    pendingUrl_.clear();
    pendingStartedSec_ = 0;
    lastError_.clear();
}

void AccountSession::signOut(bool revokeRemote) {
    std::string tok;
    {
        std::lock_guard<std::mutex> lk(mu_);
        stopPollerLocked();
        tok = std::move(token_);
        token_.clear();
        expiresAtSec_ = 0;
        pendingToken_.clear();
        pendingCode_.clear();
        pendingUrl_.clear();
        pendingStartedSec_ = 0;
        lastError_.clear();
        saveToDiskLocked();
    }
    if (revokeRemote && !tok.empty()) {
        std::thread([tok]() {
            postBearerSessionEndpoint(std::string(kCustomerApiBase) + "/session/revoke", tok, nullptr, 5);
        }).detach();
    }
}

std::string AccountSession::bearerToken() const {
    std::lock_guard<std::mutex> lk(mu_);
    const int64_t now = nowUnixSec();
    if (!token_.empty() && (expiresAtSec_ == 0 || expiresAtSec_ > now)) {
        return token_;
    }
    return {};
}

bool AccountSession::isSignedIn() const {
    return !bearerToken().empty();
}

bool AccountSession::isPendingApproval() const {
    std::lock_guard<std::mutex> lk(mu_);
    return !pendingToken_.empty() &&
           (pendingStartedSec_ + kLoginApprovalWindowSec > nowUnixSec());
}

std::string AccountSession::approvalCode() const {
    std::lock_guard<std::mutex> lk(mu_);
    return pendingCode_;
}

std::string AccountSession::pendingSignInUrl() const {
    std::lock_guard<std::mutex> lk(mu_);
    return pendingUrl_;
}

void AccountSession::invalidateToken(const std::string& reason) {
    std::lock_guard<std::mutex> lk(mu_);
    token_.clear();
    expiresAtSec_ = 0;
    if (!reason.empty()) lastError_ = reason;
    saveToDiskLocked();
}

void AccountSession::syncQuotaFromJsonLocked(const std::string& responseJson) {
    if (responseJson.empty()) return;
    json_error_t err;
    json_t* root = json_loads(responseJson.c_str(), 0, &err);
    if (!root) return;
    if (json_is_object(root)) {
        if (json_t* q = json_object_get(root, "quota"); q && json_is_object(q)) {
            if (json_t* fl = json_object_get(q, "freeLimit"); fl && json_is_integer(fl)) {
                int lim = static_cast<int>(json_integer_value(fl));
                if (lim > 0) dailyLimit_ = lim;
            }
            if (json_t* fu = json_object_get(q, "freeUsed"); fu && json_is_integer(fu)) {
                dailyUsed_ = std::max(0, static_cast<int>(json_integer_value(fu)));
            }
            if (json_t* fr = json_object_get(q, "freeRemaining"); fr && json_is_integer(fr)) {
                serverRemaining_ = std::max(0, static_cast<int>(json_integer_value(fr)));
            }
        }
    }
    json_decref(root);
}

void AccountSession::syncQuotaFromJson(const std::string& responseJson) {
    std::lock_guard<std::mutex> lk(mu_);
    ensureDayRolledLocked(nowUnixSec());
    syncQuotaFromJsonLocked(responseJson);
    saveToDiskLocked();
}

void AccountSession::recordCreditUsed(const std::string& responseJson) {
    std::lock_guard<std::mutex> lk(mu_);
    ensureDayRolledLocked(nowUnixSec());
    ++dailyUsed_;
    if (serverRemaining_ > 0) {
        --serverRemaining_;
    }
    syncQuotaFromJsonLocked(responseJson);
    saveToDiskLocked();
}

void AccountSession::markCreditsExhausted(const std::string& responseJson) {
    std::lock_guard<std::mutex> lk(mu_);
    ensureDayRolledLocked(nowUnixSec());
    dailyUsed_ = std::max(dailyUsed_, dailyLimit_);
    serverRemaining_ = 0;
    syncQuotaFromJsonLocked(responseJson);
    saveToDiskLocked();
}

AccountSnapshot AccountSession::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    const int64_t now = nowUnixSec();
    AccountSnapshot snap;
    snap.backend = backend_;
    snap.envOverrideActive = hasEnvUrlOverride();
    if (const char* env = std::getenv("DEEPSYNTH_API_URL"); env && *env) {
        snap.effectiveBaseUrl = env;
    } else {
        snap.effectiveBaseUrl = (backend_ == ApiBackend::LOCAL) ? kLocalDevApiBase : kCustomerApiBase;
    }
    snap.signedIn = !token_.empty() && (expiresAtSec_ == 0 || expiresAtSec_ > now);
    snap.pendingApproval = !pendingToken_.empty() &&
                           (pendingStartedSec_ + kLoginApprovalWindowSec > now);
    snap.pollBusy = pollBusy_.load(std::memory_order_acquire);
    snap.approvalCode = pendingCode_;
    snap.lastError = lastError_;
    snap.expiresAtSec = expiresAtSec_;
    std::string today = currentUtcDayString(now);
    if (utcDay_ == today) {
        snap.utcDay = utcDay_;
        snap.dailyLimit = dailyLimit_;
        snap.dailyUsed = dailyUsed_;
        snap.dailyRemaining = (serverRemaining_ >= 0)
            ? serverRemaining_
            : std::max(0, dailyLimit_ - dailyUsed_);
    } else {
        snap.utcDay = today;
        snap.dailyLimit = dailyLimit_;
        snap.dailyUsed = 0;
        snap.dailyRemaining = dailyLimit_;
    }
    return snap;
}

std::string AccountSession::hudBadgeText() const {
    AccountSnapshot s = snapshot();
    if (s.envOverrideActive || s.backend == ApiBackend::LOCAL) {
        return "LOCAL";
    }
    if (s.pendingApproval && !s.approvalCode.empty()) {
        return "CODE:" + s.approvalCode;
    }
    if (s.signedIn) {
        return "CR " + std::to_string(s.dailyRemaining) + "/" + std::to_string(s.dailyLimit);
    }
    return "SIGN IN 50/D";
}

void AccountSession::setStoragePathForTest(const std::string& path) {
    std::lock_guard<std::mutex> lk(mu_);
    stopPollerLocked();
    storagePath_ = path;
}

void AccountSession::resetForTest() {
    std::lock_guard<std::mutex> lk(mu_);
    stopPollerLocked();
    backend_ = ApiBackend::CLOUD;
    token_.clear();
    expiresAtSec_ = 0;
    pendingToken_.clear();
    pendingCode_.clear();
    pendingStartedSec_ = 0;
    lastError_.clear();
    utcDay_ = currentUtcDayString();
    dailyLimit_ = kDefaultDailyCreditLimit;
    dailyUsed_ = 0;
    serverRemaining_ = -1;
}

void AccountSession::setSignedInForTest(const std::string& token, int64_t expiresAtSec) {
    std::lock_guard<std::mutex> lk(mu_);
    stopPollerLocked();
    token_ = token;
    expiresAtSec_ = expiresAtSec;
    pendingToken_.clear();
    pendingCode_.clear();
    pendingStartedSec_ = 0;
    lastError_.clear();
    ensureDayRolledLocked(nowUnixSec());
}

} // namespace deepsynth

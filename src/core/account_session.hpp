#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace deepsynth {

constexpr const char* kCustomerApiBase = "https://api.lsm.sh/api/native/v1";
constexpr const char* kLegacyCustomerApiBase = "https://deepsynth.ai/api/native/v1";
constexpr const char* kCustomerSignInUrl = "https://deepsynth.ai/signin";
constexpr const char* kLocalDevApiBase = "http://127.0.0.1:8888";
constexpr int kDefaultDailyCreditLimit = 50;
constexpr int64_t kLoginApprovalWindowSec = 5 * 60;

enum class ApiBackend {
    CLOUD = 0,
    LOCAL = 1,
};

struct AccountSnapshot {
    ApiBackend backend = ApiBackend::CLOUD;
    bool envOverrideActive = false;
    std::string effectiveBaseUrl;
    bool signedIn = false;
    bool pendingApproval = false;
    bool pollBusy = false;
    std::string approvalCode;
    std::string lastError;
    int64_t expiresAtSec = 0;
    std::string utcDay;
    int dailyLimit = kDefaultDailyCreditLimit;
    int dailyUsed = 0;
    int dailyRemaining = kDefaultDailyCreditLimit;
};

// Pure portable SHA-256 hex digest (no OpenSSL dependency).
std::string sha256Hex(const std::string& input);

// Returns current UTC date as "YYYYMMDD".
std::string currentUtcDayString(int64_t unixSec = 0);

// Thread-safe account & daily-50-credit manager shared across all DeepSynth modules.
class AccountSession {
public:
    static AccountSession& instance();

    ApiBackend apiBackend() const;
    void setApiBackend(ApiBackend backend);
    bool hasEnvUrlOverride() const;
    std::string effectiveBaseUrl() const;

    // Starts a new browser sign-in / sign-up flow at https://deepsynth.ai/signin#native=...
    // Returns the browser URL to open (empty on CSPRNG error).
    std::string beginSignIn(std::string* outApprovalCode = nullptr);
    void pollSessionAsync();
    // Synchronous check (used by UI poll thread and unit tests).
    bool pollSessionOnce(std::string* outError = nullptr);
    void cancelPendingSignIn();
    void signOut(bool revokeRemote = true);

    std::string bearerToken() const;
    bool isSignedIn() const;
    bool isPendingApproval() const;
    std::string approvalCode() const;
    std::string pendingSignInUrl() const;

    void invalidateToken(const std::string& reason = "");
    void recordCreditUsed(const std::string& responseJson = "");
    void markCreditsExhausted(const std::string& responseJson = "");
    void syncQuotaFromJson(const std::string& responseJson);

    AccountSnapshot snapshot() const;
    // Compact HUD label: "CR 49/50", "CODE A1B2C3D4", "SIGN IN", or "LOCAL".
    std::string hudBadgeText() const;

    // Test / headless helpers.
    void setStoragePathForTest(const std::string& path);
    void resetForTest();
    void setSignedInForTest(const std::string& token, int64_t expiresAtSec);

private:
    AccountSession();
    ~AccountSession();

    AccountSession(const AccountSession&) = delete;
    AccountSession& operator=(const AccountSession&) = delete;

    void ensureDayRolledLocked(int64_t nowSec);
    void expireTokensLocked(int64_t nowSec);
    void loadFromDiskLocked();
    void saveToDiskLocked() const;
    void syncQuotaFromJsonLocked(const std::string& responseJson);
    void stopPollerLocked();

    mutable std::mutex mu_;
    ApiBackend backend_ = ApiBackend::CLOUD;
    std::string storagePath_;

    std::string token_;
    int64_t expiresAtSec_ = 0;

    std::string pendingToken_;
    std::string pendingCode_;
    std::string pendingUrl_;
    int64_t pendingStartedSec_ = 0;
    std::string lastError_;

    std::string utcDay_;
    int dailyLimit_ = kDefaultDailyCreditLimit;
    int dailyUsed_ = 0;
    int serverRemaining_ = -1; // >= 0 when explicitly reported by server

    std::atomic<bool> pollBusy_{false};
    std::atomic<bool> pollerStop_{false};
    std::thread pollerThread_;
};

} // namespace deepsynth

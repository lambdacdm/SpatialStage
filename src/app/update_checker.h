#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace spatial {

enum class UpdateCheckStatus : int {
    Idle = 0,
    Checking = 1,
    UpToDate = 2,
    UpdateAvailable = 3,
    DevAhead = 4,
    NoReleases = 5,
    RateLimited = 6,
    Error = 7
};

struct UpdateCheckResult {
    UpdateCheckStatus status = UpdateCheckStatus::Idle;
    std::string currentVersion;
    std::string latestVersion;
    std::string releaseUrl;   // Strictly validated https://github.com/lambdacdm/SpatialStage/...
    std::string message;
};

// Manual-only asynchronous GitHub Releases update checker backed by native Windows WinHTTP.
// - Never fires automatically on startup (strictly user-initiated!).
// - Safe lifetime: worker holds shared_ptr<CheckState>, never raw `this`, and cancellation
//   aborts in-flight WinHTTP handles so app shutdown never hangs or UAF-crashes.
class UpdateChecker {
public:
    static constexpr const char* kRepoUrl = "https://github.com/lambdacdm/SpatialStage";
    static constexpr const char* kReleasesUrl = "https://github.com/lambdacdm/SpatialStage/releases";
    static constexpr const char* kLatestReleaseUrl = "https://github.com/lambdacdm/SpatialStage/releases/latest";
    static constexpr const char* kIssuesUrl = "https://github.com/lambdacdm/SpatialStage/issues";

    UpdateChecker();
    ~UpdateChecker();

    UpdateChecker(const UpdateChecker&) = delete;
    UpdateChecker& operator=(const UpdateChecker&) = delete;

    // Trigger an asynchronous check (no-op if a check is already in flight).
    void startCheck(const std::string& currentVersion);

    // Cancel any in-flight check cleanly without hanging app exit.
    void shutdown();

    UpdateCheckResult snapshot() const;

    // Pure testable helpers (SemVer 2.0.0 comparison, depth-1 JSON scanner, URL whitelist).
    // compareSemVer returns: -1 if a < b, 0 if a == b, +1 if a > b.
    static int compareSemVer(const std::string& a, const std::string& b);
    static bool parseLatestReleaseJson(const std::string& body,
                                       std::string& outTagName,
                                       std::string& outHtmlUrl);
    static std::string sanitizeReleaseUrl(const std::string& candidateUrl);

private:
    struct CheckState {
        mutable std::mutex mu;
        UpdateCheckResult result{};
        std::atomic<bool> inFlight{false};
        std::atomic<bool> cancel{false};
        void* activeRequest = nullptr; // HINTERNET guarded by mu
        void* activeConnect = nullptr;
        void* activeSession = nullptr;
    };

    std::shared_ptr<CheckState> state_;
    std::thread worker_;
};

}  // namespace spatial

#include "app/update_checker.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <vector>

namespace spatial {

namespace {

struct SemVerParts {
    uint64_t major = 0;
    uint64_t minor = 0;
    uint64_t patch = 0;
    std::vector<std::string> pre; // empty => stable release
    bool valid = false;
};

bool parseUint64Strict(const std::string& s, uint64_t& out) {
    if (s.empty()) return false;
    const char* first = s.data();
    const char* last = first + s.size();
    uint64_t val = 0;
    auto res = std::from_chars(first, last, val);
    if (res.ec != std::errc() || res.ptr != last) return false;
    out = val;
    return true;
}

SemVerParts parseSemVer(std::string s) {
    SemVerParts out{};
    // Trim whitespace
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
    if (!s.empty() && (s.front() == 'v' || s.front() == 'V')) s.erase(s.begin());
    if (s.empty()) return out;

    // Strip +build metadata
    if (const size_t plus = s.find('+'); plus != std::string::npos) {
        s.resize(plus);
    }

    // Split optional -prerelease
    std::string core = s;
    std::string preStr;
    if (const size_t dash = s.find('-'); dash != std::string::npos) {
        core = s.substr(0, dash);
        preStr = s.substr(dash + 1);
    }

    std::vector<std::string> nums;
    size_t pos = 0;
    while (pos <= core.size()) {
        size_t dot = core.find('.', pos);
        if (dot == std::string::npos) {
            nums.push_back(core.substr(pos));
            break;
        }
        nums.push_back(core.substr(pos, dot - pos));
        pos = dot + 1;
    }
    if (nums.empty() || nums.size() > 3) return out;
    if (!parseUint64Strict(nums[0], out.major)) return out;
    if (nums.size() >= 2 && !parseUint64Strict(nums[1], out.minor)) return out;
    if (nums.size() >= 3 && !parseUint64Strict(nums[2], out.patch)) return out;

    if (!preStr.empty()) {
        size_t p = 0;
        while (p <= preStr.size()) {
            size_t dot = preStr.find('.', p);
            if (dot == std::string::npos) {
                out.pre.push_back(preStr.substr(p));
                break;
            }
            out.pre.push_back(preStr.substr(p, dot - p));
            p = dot + 1;
        }
    }
    out.valid = true;
    return out;
}

bool readJsonString(const std::string& src, size_t& i, std::string& out) {
    out.clear();
    if (i >= src.size() || src[i] != '"') return false;
    ++i;
    while (i < src.size()) {
        const char c = src[i++];
        if (c == '"') return true;
        if (c == '\\') {
            if (i >= src.size()) return false;
            const char esc = src[i++];
            switch (esc) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'u':
                    if (i + 4 <= src.size()) i += 4;
                    break;
                default:
                    out.push_back(esc);
                    break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

void skipJsonWhitespace(const std::string& src, size_t& i) {
    while (i < src.size() && (src[i] == ' ' || src[i] == '\t' || src[i] == '\r' || src[i] == '\n')) {
        ++i;
    }
}

void skipJsonValue(const std::string& src, size_t& i) {
    skipJsonWhitespace(src, i);
    if (i >= src.size()) return;
    if (src[i] == '"') {
        std::string dummy;
        readJsonString(src, i, dummy);
        return;
    }
    if (src[i] == '{' || src[i] == '[') {
        const char openCh = src[i];
        const char closeCh = (openCh == '{') ? '}' : ']';
        int depth = 0;
        while (i < src.size()) {
            if (src[i] == '"') {
                std::string dummy;
                readJsonString(src, i, dummy);
                continue;
            }
            if (src[i] == openCh) ++depth;
            else if (src[i] == closeCh && --depth == 0) {
                ++i;
                return;
            }
            ++i;
        }
        return;
    }
    while (i < src.size() && src[i] != ',' && src[i] != '}' && src[i] != ']' &&
           src[i] != ' ' && src[i] != '\t' && src[i] != '\r' && src[i] != '\n') {
        ++i;
    }
}

}  // namespace

UpdateChecker::UpdateChecker() : state_(std::make_shared<CheckState>()) {}

UpdateChecker::~UpdateChecker() {
    shutdown();
}

int UpdateChecker::compareSemVer(const std::string& aStr, const std::string& bStr) {
    const SemVerParts a = parseSemVer(aStr);
    const SemVerParts b = parseSemVer(bStr);
    if (!a.valid || !b.valid) {
        if (aStr == bStr) return 0;
        return (aStr < bStr) ? -1 : 1;
    }
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;

    // SemVer 2.0.0 §11: stable release (empty pre) > any pre-release!
    if (a.pre.empty() && b.pre.empty()) return 0;
    if (a.pre.empty()) return 1;
    if (b.pre.empty()) return -1;

    const size_t n = std::min(a.pre.size(), b.pre.size());
    for (size_t i = 0; i < n; ++i) {
        if (a.pre[i] == b.pre[i]) continue;
        uint64_t na = 0, nb = 0;
        const bool aNum = parseUint64Strict(a.pre[i], na);
        const bool bNum = parseUint64Strict(b.pre[i], nb);
        if (aNum && bNum) return (na < nb) ? -1 : 1;
        if (aNum != bNum) return aNum ? -1 : 1; // numeric < non-numeric per SemVer §11.4.3
        return (a.pre[i] < b.pre[i]) ? -1 : 1;
    }
    if (a.pre.size() == b.pre.size()) return 0;
    return (a.pre.size() < b.pre.size()) ? -1 : 1;
}

bool UpdateChecker::parseLatestReleaseJson(const std::string& body,
                                           std::string& outTagName,
                                           std::string& outHtmlUrl) {
    outTagName.clear();
    outHtmlUrl.clear();
    size_t i = 0;
    skipJsonWhitespace(body, i);
    if (i >= body.size() || body[i] != '{') return false;
    ++i; // Enter root object (depth == 1)

    while (i < body.size()) {
        skipJsonWhitespace(body, i);
        if (i >= body.size() || body[i] == '}') break;
        if (body[i] == ',') { ++i; continue; }

        std::string key;
        if (!readJsonString(body, i, key)) return false;
        skipJsonWhitespace(body, i);
        if (i >= body.size() || body[i] != ':') return false;
        ++i;
        skipJsonWhitespace(body, i);

        if ((key == "tag_name" || key == "html_url") && i < body.size() && body[i] == '"') {
            std::string val;
            if (!readJsonString(body, i, val)) return false;
            if (key == "tag_name") outTagName = std::move(val);
            else outHtmlUrl = std::move(val);
        } else {
            skipJsonValue(body, i);
        }
    }
    return !outTagName.empty();
}

std::string UpdateChecker::sanitizeReleaseUrl(const std::string& candidateUrl) {
    static constexpr const char* kAllowedPrefix = "https://github.com/lambdacdm/SpatialStage/";
    constexpr size_t kPrefixLen = 42;
    if (candidateUrl.size() <= kPrefixLen || candidateUrl.size() > 256) {
        return kLatestReleaseUrl;
    }
    if (candidateUrl.compare(0, kPrefixLen, kAllowedPrefix) != 0) {
        return kLatestReleaseUrl;
    }
    if (candidateUrl.find("..") != std::string::npos || candidateUrl.find('@') != std::string::npos) {
        return kLatestReleaseUrl;
    }
    for (unsigned char c : candidateUrl) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == ':' || c == '/' || c == '.' || c == '-' || c == '_' || c == '~' || c == '%';
        if (!ok) return kLatestReleaseUrl;
    }
    return candidateUrl;
}

UpdateCheckResult UpdateChecker::snapshot() const {
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->result;
}

void UpdateChecker::shutdown() {
    state_->cancel.store(true, std::memory_order_release);
    // Abort any in-flight WinHTTP handles under lock so blocking calls unwind promptly
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->activeRequest) {
            WinHttpCloseHandle(static_cast<HINTERNET>(state_->activeRequest));
            state_->activeRequest = nullptr;
        }
        if (state_->activeConnect) {
            WinHttpCloseHandle(static_cast<HINTERNET>(state_->activeConnect));
            state_->activeConnect = nullptr;
        }
        if (state_->activeSession) {
            WinHttpCloseHandle(static_cast<HINTERNET>(state_->activeSession));
            state_->activeSession = nullptr;
        }
    }
    if (worker_.joinable()) {
        if (!state_->inFlight.load(std::memory_order_acquire)) {
            worker_.join();
        } else {
            // Detach safely: worker owns shared_ptr<CheckState> and NEVER touches `this`,
            // guaranteeing zero shutdown hang AND zero Use-After-Free!
            worker_.detach();
        }
    }
}

void UpdateChecker::startCheck(const std::string& currentVersion) {
    if (state_->inFlight.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    state_->cancel.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        state_->result = UpdateCheckResult{};
        state_->result.status = UpdateCheckStatus::Checking;
        state_->result.currentVersion = currentVersion;
        state_->result.releaseUrl = kLatestReleaseUrl;
        state_->result.message = "正在连接 GitHub 检查最新版本...";
    }

    auto st = state_;
    worker_ = std::thread([st, currentVersion]() {
        auto finish = [&](UpdateCheckStatus status, const std::string& latest,
                          const std::string& url, const std::string& msg) {
            std::lock_guard<std::mutex> lk(st->mu);
            st->result.status = status;
            st->result.currentVersion = currentVersion;
            st->result.latestVersion = latest;
            st->result.releaseUrl = url.empty() ? kLatestReleaseUrl : sanitizeReleaseUrl(url);
            st->result.message = msg;
            if (st->activeRequest) {
                WinHttpCloseHandle(static_cast<HINTERNET>(st->activeRequest));
                st->activeRequest = nullptr;
            }
            if (st->activeConnect) {
                WinHttpCloseHandle(static_cast<HINTERNET>(st->activeConnect));
                st->activeConnect = nullptr;
            }
            if (st->activeSession) {
                WinHttpCloseHandle(static_cast<HINTERNET>(st->activeSession));
                st->activeSession = nullptr;
            }
            st->inFlight.store(false, std::memory_order_release);
        };

        std::wstring ua = L"SpatialStage/";
        for (char c : currentVersion) ua.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));

        HINTERNET hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSession && GetLastError() == ERROR_INVALID_PARAMETER) {
            hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        }
        if (!hSession) {
            finish(UpdateCheckStatus::Error, "", kReleasesUrl, "无法初始化网络请求，请通过浏览器查看。");
            return;
        }
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->cancel.load(std::memory_order_acquire)) {
                WinHttpCloseHandle(hSession);
                st->inFlight.store(false, std::memory_order_release);
                return;
            }
            st->activeSession = hSession;
        }

        // Timeouts: 4s resolve, 5s connect, 5s send, 5s receive
        WinHttpSetTimeouts(hSession, 4000, 5000, 5000, 5000);
        // Prefer TLS 1.2 + 1.3; gracefully fall back to TLS 1.2 on older Windows 10 builds
        DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        if (!WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos))) {
            protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof(protos));
        }

        HINTERNET hConnect = WinHttpConnect(hSession, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
        if (!hConnect) {
            finish(UpdateCheckStatus::Error, "", kReleasesUrl, "暂时无法连接 GitHub，可点击下方按钮在浏览器查看。");
            return;
        }
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->cancel.load(std::memory_order_acquire)) {
                WinHttpCloseHandle(hConnect);
                finish(UpdateCheckStatus::Idle, "", kLatestReleaseUrl, "");
                return;
            }
            st->activeConnect = hConnect;
        }

        HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET",
                                                L"/repos/lambdacdm/SpatialStage/releases/latest",
                                                nullptr, WINHTTP_NO_REFERER,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                WINHTTP_FLAG_SECURE);
        if (!hRequest) {
            finish(UpdateCheckStatus::Error, "", kReleasesUrl, "无法创建更新请求，请稍后再试。");
            return;
        }
        {
            std::lock_guard<std::mutex> lk(st->mu);
            if (st->cancel.load(std::memory_order_acquire)) {
                WinHttpCloseHandle(hRequest);
                finish(UpdateCheckStatus::Idle, "", kLatestReleaseUrl, "");
                return;
            }
            st->activeRequest = hRequest;
        }

        DWORD redirPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirPolicy, sizeof(redirPolicy));

        const wchar_t* headers = L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
        if (!WinHttpSendRequest(hRequest, headers, static_cast<DWORD>(-1L),
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(hRequest, nullptr)) {
            if (st->cancel.load(std::memory_order_acquire)) {
                finish(UpdateCheckStatus::Idle, "", kLatestReleaseUrl, "");
                return;
            }
            finish(UpdateCheckStatus::Error, "", kReleasesUrl, "网络受限或连接超时，请通过浏览器手动查看更新。");
            return;
        }

        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

        if (statusCode == 404) {
            finish(UpdateCheckStatus::NoReleases, currentVersion, kReleasesUrl, "暂未检测到正式 Release，当前为开发/测试版本。");
            return;
        }
        if (statusCode == 403 || statusCode == 429) {
            finish(UpdateCheckStatus::RateLimited, "", kReleasesUrl, "GitHub API 访问次数达上限，请直接点下方按钮查看。");
            return;
        }
        if (statusCode != 200) {
            finish(UpdateCheckStatus::Error, "", kReleasesUrl, "检查更新返回状态 " + std::to_string(statusCode) + "，请通过浏览器查看。");
            return;
        }

        // Fixed 8 KB chunked read capped at 256 KB (DoS protection)
        constexpr size_t kMaxBodyBytes = 256 * 1024;
        std::string body;
        body.reserve(8192);
        char chunk[8192];
        while (!st->cancel.load(std::memory_order_acquire)) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
            DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(chunk)));
            DWORD got = 0;
            if (!WinHttpReadData(hRequest, chunk, toRead, &got) || got == 0) break;
            if (body.size() + got > kMaxBodyBytes) {
                finish(UpdateCheckStatus::Error, "", kReleasesUrl, "响应数据异常，请通过浏览器查看更新。");
                return;
            }
            body.append(chunk, got);
        }

        if (st->cancel.load(std::memory_order_acquire)) {
            finish(UpdateCheckStatus::Idle, "", kLatestReleaseUrl, "");
            return;
        }

        std::string tag, htmlUrl;
        if (!parseLatestReleaseJson(body, tag, htmlUrl)) {
            finish(UpdateCheckStatus::Error, "", kReleasesUrl, "未能解析版本信息，请通过浏览器查看更新。");
            return;
        }

        const std::string safeUrl = sanitizeReleaseUrl(htmlUrl);
        const int cmp = compareSemVer(currentVersion, tag);
        if (cmp < 0) {
            finish(UpdateCheckStatus::UpdateAvailable, tag, safeUrl,
                   "发现新版本 " + tag + "，可前往 GitHub 下载更新！");
        } else if (cmp == 0) {
            finish(UpdateCheckStatus::UpToDate, tag, safeUrl,
                   "当前已是最新版本 (" + tag + ")");
        } else {
            finish(UpdateCheckStatus::DevAhead, tag, safeUrl,
                   "当前为开发/内测版（高于 GitHub 最新正式版 " + tag + "）");
        }
    });
}

}  // namespace spatial

#include "dsp/sofa_loader.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <numeric>

#include "mysofa.h"
#include "obr/ambisonic_binaural_decoder/resampler.h"

namespace spatial {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr size_t kMaxSofaFileBytes = 64u * 1024u * 1024u;

bool asciiIEquals(const char* a, const char* b) noexcept {
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) !=
            std::tolower(static_cast<unsigned char>(*b))) {
            return false;
        }
        ++a; ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool asciiIContains(const char* hay, const char* needle) noexcept {
    if (!hay || !needle || !*needle) return false;
    const size_t nLen = std::strlen(needle);
    for (const char* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nLen && p[i] &&
               std::tolower(static_cast<unsigned char>(p[i])) ==
                   std::tolower(static_cast<unsigned char>(needle[i]))) {
            ++i;
        }
        if (i == nLen) return true;
    }
    return false;
}

const char* findAttr(const MYSOFA_ATTRIBUTE* attr, const char* name) noexcept {
    for (const MYSOFA_ATTRIBUTE* a = attr; a != nullptr; a = a->next) {
        if (a->name && std::strcmp(a->name, name) == 0) {
            return a->value ? a->value : "";
        }
    }
    return nullptr;
}

double lengthUnitScale(const char* units) noexcept {
    if (!units || !*units) return 1.0;
    if (asciiIContains(units, "millimetre") || asciiIContains(units, "millimeter")) return 0.001;
    if (asciiIContains(units, "centimetre") || asciiIContains(units, "centimeter")) return 0.01;
    if (asciiIEquals(units, "mm")) return 0.001;
    if (asciiIEquals(units, "cm")) return 0.01;
    return 1.0;
}

bool parseVec3Array(const MYSOFA_ARRAY& arr, size_t expectedCount,
                    bool requireExplicitType,
                    std::vector<std::array<double, 3>>& out) {
    if (!arr.values || static_cast<size_t>(arr.elements) != expectedCount * 3u) return false;
    const char* typeStr = findAttr(arr.attributes, "Type");
    const char* unitsStr = findAttr(arr.attributes, "Units");

    bool isSpherical = false;
    if (typeStr && *typeStr) {
        if (asciiIEquals(typeStr, "spherical")) {
            isSpherical = true;
        } else if (asciiIEquals(typeStr, "cartesian")) {
            isSpherical = false;
        } else {
            return false;
        }
    } else if (requireExplicitType) {
        return false;
    }

    const bool isRadian = isSpherical && unitsStr && asciiIContains(unitsStr, "radian");
    const double angScale = isRadian ? 1.0 : (kPi / 180.0);
    const double lenScale = lengthUnitScale(unitsStr);

    out.resize(expectedCount);
    for (size_t i = 0; i < expectedCount; ++i) {
        const double v0 = static_cast<double>(arr.values[i * 3u + 0u]);
        const double v1 = static_cast<double>(arr.values[i * 3u + 1u]);
        const double v2 = static_cast<double>(arr.values[i * 3u + 2u]);
        if (!std::isfinite(v0) || !std::isfinite(v1) || !std::isfinite(v2)) return false;

        if (isSpherical) {
            const double az = v0 * angScale;
            const double el = v1 * angScale;
            const double r  = v2 * lenScale;
            const double ce = std::cos(el);
            out[i] = { r * ce * std::cos(az), r * ce * std::sin(az), r * std::sin(el) };
        } else {
            out[i] = { v0 * lenScale, v1 * lenScale, v2 * lenScale };
        }
    }
    return true;
}

inline double dot3(const std::array<double, 3>& a, const std::array<double, 3>& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline std::array<double, 3> cross3(const std::array<double, 3>& a,
                                    const std::array<double, 3>& b) noexcept {
    return {
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0]
    };
}

inline bool normalize3(std::array<double, 3>& v) noexcept {
    const double n = std::sqrt(dot3(v, v));
    if (!std::isfinite(n) || n < 1e-9) return false;
    v[0] /= n; v[1] /= n; v[2] /= n;
    return true;
}

inline double wrapDeg(double deg) noexcept {
    double a = std::fmod(deg, 360.0);
    if (a <= -180.0) a += 360.0;
    if (a > 180.0)   a -= 360.0;
    return a;
}

}  // namespace

void ParsedSofaData::HrtfDeleter::operator()(MYSOFA_HRTF* p) const noexcept {
    if (p) mysofa_free(p);
}

double ParsedSofaData::readEarDelay(size_t mIdx, int ear) const noexcept {
    if (!hrtf || !hrtf->DataDelay.values) return 0.0;
    double d = 0.0;
    if (delayMode == 1) {
        d = static_cast<double>(hrtf->DataDelay.values[static_cast<size_t>(ear)]);
    } else if (delayMode == 2) {
        d = static_cast<double>(hrtf->DataDelay.values[mIdx * 2u + static_cast<size_t>(ear)]);
    }
    return std::isfinite(d) ? d : 0.0;
}

const float* ParsedSofaData::earIrPtr(size_t mIdx, int ear) const noexcept {
    const size_t offset = (mIdx * 2u + static_cast<size_t>(ear)) * N;
    return hrtf->DataIR.values + offset;
}

int snapSofaSampleRate(double rawSr) noexcept {
    int origSrInt = static_cast<int>(std::lround(rawSr));
    constexpr int kStdRates[9] = { 22050, 24000, 32000, 44100, 48000, 88200, 96000, 176400, 192000 };
    for (int sr : kStdRates) {
        if (std::abs(rawSr - static_cast<double>(sr)) <= 2.0) {
            origSrInt = sr;
            break;
        }
    }
    return origSrInt;
}

int sanitizeResampleSourceRate(int origSrInt, int targetSr) noexcept {
    if (origSrInt == targetSr) return origSrInt;
    const int g = std::gcd(origSrInt, targetSr);
    if (!obr::Resampler::AreSampleRatesSupported(origSrInt, targetSr) ||
        (targetSr / std::max(1, g)) > 1024) {
        return std::clamp(((origSrInt + 50) / 100) * 100, 22000, 192000);
    }
    return origSrInt;
}

ParsedSofaData parseSofaFromMemory(const uint8_t* bytes, size_t size) {
    ParsedSofaData out{};
    if (!bytes || size < 64 || size > kMaxSofaFileBytes) {
        out.errorMsg = "无效的 SOFA 文件数据";
        return out;
    }
    if (std::memcmp(bytes, "\211HDF\r\n\032\n", 8) != 0) {
        out.errorMsg = "不是有效的 HDF5 / AES69 SOFA 文件";
        return out;
    }

    int loadErr = MYSOFA_OK;
    out.hrtf.reset(mysofa_load_data(reinterpret_cast<const char*>(bytes), size, &loadErr));
    if (!out.hrtf) {
        out.errorMsg = (loadErr == MYSOFA_NO_MEMORY)
                           ? "SOFA 文件内存超出安全上限"
                           : ("SOFA 文件解析失败：文件可能已损坏或格式不受支持（错误码 " + std::to_string(loadErr) + "）");
        return out;
    }
    const MYSOFA_HRTF* hrtf = out.hrtf.get();

    // Explicit AES69 convention & dimension validation
    const char* convAttr = findAttr(hrtf->attributes, "Conventions");
    const char* sofaConv = findAttr(hrtf->attributes, "SOFAConventions");
    const char* dataType = findAttr(hrtf->attributes, "DataType");
    if (!convAttr || !asciiIEquals(convAttr, "SOFA")) {
        out.errorMsg = "缺少标准 SOFA 文件标识";
        return out;
    }
    if (!sofaConv || !asciiIEquals(sofaConv, "SimpleFreeFieldHRIR")) {
        if (sofaConv && *sofaConv) {
            out.errorMsg = std::string("暂不支持 ") + sofaConv + " 规范（请使用标准 SimpleFreeFieldHRIR .sofa）";
        } else {
            out.errorMsg = "仅支持标准 SimpleFreeFieldHRIR 规范的 .sofa 文件";
        }
        return out;
    }
    if (!dataType || !asciiIEquals(dataType, "FIR")) {
        out.errorMsg = "仅支持时域 FIR 类型的 SOFA 脉冲文件";
        return out;
    }

    const size_t M = static_cast<size_t>(hrtf->M);
    const size_t R = static_cast<size_t>(hrtf->R);
    const size_t E = static_cast<size_t>(hrtf->E);
    const size_t N = static_cast<size_t>(hrtf->N);
    const size_t C = static_cast<size_t>(hrtf->C);
    if (hrtf->I != 1 || C != 3 || R != 2 || E != 1 ||
        M == 0 || M > 200000u || N < 16u || N > 65536u) {
        out.errorMsg = "SOFA 维度不符合双耳耳模要求（需 R=2, E=1, N∈[16..65536]）";
        return out;
    }

    const uint64_t expectedIrElems = static_cast<uint64_t>(M) * static_cast<uint64_t>(R) * static_cast<uint64_t>(N);
    const uint64_t expectedSrcElems = static_cast<uint64_t>(M) * 3ULL;
    if (!hrtf->DataIR.values || static_cast<uint64_t>(hrtf->DataIR.elements) != expectedIrElems) {
        out.errorMsg = "SOFA 缺少完整的 Data.IR 脉冲数组";
        return out;
    }
    const char* irDimList = findAttr(hrtf->DataIR.attributes, "DIMENSION_LIST");
    if (irDimList && *irDimList && !asciiIEquals(irDimList, "M,R,N")) {
        out.errorMsg = "SOFA Data.IR 维度序必须为 M,R,N";
        return out;
    }
    if (!hrtf->SourcePosition.values || static_cast<uint64_t>(hrtf->SourcePosition.elements) != expectedSrcElems) {
        out.errorMsg = "SOFA 缺少有效的 SourcePosition 声源坐标";
        return out;
    }
    const char* srcDimList = findAttr(hrtf->SourcePosition.attributes, "DIMENSION_LIST");
    if (srcDimList && *srcDimList && !asciiIEquals(srcDimList, "M,C")) {
        out.errorMsg = "SOFA SourcePosition 维度序必须为 M,C";
        return out;
    }

    if (!hrtf->DataSamplingRate.values || hrtf->DataSamplingRate.elements < 1) {
        out.errorMsg = "SOFA 缺少有效的 Data.SamplingRate";
        return out;
    }
    const char* srDimList = findAttr(hrtf->DataSamplingRate.attributes, "DIMENSION_LIST");
    if (srDimList && *srDimList && !asciiIEquals(srDimList, "I")) {
        out.errorMsg = "仅支持全局统一采样率的 SOFA 文件";
        return out;
    }
    const char* srUnits = findAttr(hrtf->DataSamplingRate.attributes, "Units");
    if (srUnits && *srUnits && !asciiIEquals(srUnits, "hertz") && !asciiIEquals(srUnits, "hz")) {
        out.errorMsg = "不支持的 SOFA 采样率单位";
        return out;
    }
    const double rawSr = static_cast<double>(hrtf->DataSamplingRate.values[0]);
    if (!std::isfinite(rawSr) || rawSr < 22050.0 || rawSr > 192000.0) {
        out.errorMsg = "不支持的 SOFA 采样率";
        return out;
    }

    int delayMode = 0;
    if (hrtf->DataDelay.values && hrtf->DataDelay.elements > 0) {
        if (static_cast<size_t>(hrtf->DataDelay.elements) == 2u) {
            delayMode = 1;
        } else if (static_cast<size_t>(hrtf->DataDelay.elements) == M * 2u) {
            delayMode = 2;
        } else {
            out.errorMsg = "SOFA Data.Delay 维度不受支持（仅支持 I,R 或 M,R）";
            return out;
        }
    }

    // Parse SourcePosition + Listener orthonormal frame (radians, cm/mm, room-frame ListenerPosition)
    std::vector<std::array<double, 3>> srcPos;
    if (!parseVec3Array(hrtf->SourcePosition, M, /*requireExplicitType=*/true, srcPos)) {
        out.errorMsg = "SOFA 声源坐标类型或数值无效";
        return out;
    }

    std::vector<std::array<double, 3>> listPos(1, { 0.0, 0.0, 0.0 });
    if (hrtf->ListenerPosition.values && hrtf->ListenerPosition.elements > 0) {
        const size_t lpCnt = static_cast<size_t>(hrtf->ListenerPosition.elements) / 3u;
        if ((lpCnt != 1u && lpCnt != M) || !parseVec3Array(hrtf->ListenerPosition, lpCnt, false, listPos)) {
            out.errorMsg = "SOFA ListenerPosition 坐标无效";
            return out;
        }
    }

    std::vector<std::array<double, 3>> listView(1, { 1.0, 0.0, 0.0 });
    if (hrtf->ListenerView.values && hrtf->ListenerView.elements > 0) {
        const size_t lvCnt = static_cast<size_t>(hrtf->ListenerView.elements) / 3u;
        if ((lvCnt != 1u && lvCnt != M) || !parseVec3Array(hrtf->ListenerView, lvCnt, false, listView)) {
            out.errorMsg = "SOFA ListenerView 朝向无效";
            return out;
        }
    }

    std::vector<std::array<double, 3>> listUp(1, { 0.0, 0.0, 1.0 });
    if (hrtf->ListenerUp.values && hrtf->ListenerUp.elements > 0) {
        const size_t luCnt = static_cast<size_t>(hrtf->ListenerUp.elements) / 3u;
        if ((luCnt != 1u && luCnt != M) || !parseVec3Array(hrtf->ListenerUp, luCnt, false, listUp)) {
            out.errorMsg = "SOFA ListenerUp 方向无效";
            return out;
        }
    }

    out.validMeas.reserve(M);
    double rMin = 1e30, rMax = 0.0;
    for (size_t m = 0; m < M; ++m) {
        const auto& lp = (listPos.size() == M) ? listPos[m] : listPos[0];
        auto fwd = (listView.size() == M) ? listView[m] : listView[0];
        auto up  = (listUp.size() == M) ? listUp[m] : listUp[0];
        if (!normalize3(fwd)) { fwd = { 1.0, 0.0, 0.0 }; }
        auto left = cross3(up, fwd);
        if (!normalize3(left)) {
            up = (std::abs(fwd[2]) < 0.9) ? std::array<double, 3>{ 0.0, 0.0, 1.0 }
                                          : std::array<double, 3>{ 0.0, 1.0, 0.0 };
            left = cross3(up, fwd);
            if (!normalize3(left)) continue;
        }
        const auto upOrtho = cross3(fwd, left);

        const std::array<double, 3> rel = {
            srcPos[m][0] - lp[0],
            srcPos[m][1] - lp[1],
            srcPos[m][2] - lp[2]
        };
        const double xL = dot3(rel, fwd);
        const double yL = dot3(rel, left);
        const double zL = dot3(rel, upOrtho);
        const double r = std::sqrt(xL * xL + yL * yL + zL * zL);
        if (!std::isfinite(r) || r <= 1e-4) continue;

        SofaMeasGeom g{};
        g.idx = m;
        g.r = r;
        g.unit = { xL / r, yL / r, zL / r };
        g.azDeg = wrapDeg(std::atan2(yL, xL) * (180.0 / kPi));
        g.elDeg = std::atan2(zL, std::hypot(xL, yL)) * (180.0 / kPi);
        out.validMeas.push_back(g);
        rMin = std::min(rMin, r);
        rMax = std::max(rMax, r);
    }

    if (out.validMeas.empty() || !std::isfinite(rMax) || rMax <= 1e-4) {
        out.errorMsg = "SOFA 声源空间坐标退化或半径为零";
        return out;
    }

    const double targetR = std::clamp(2.0, rMin, rMax);
    double rShell = out.validMeas[0].r;
    double bestRDiff = std::abs(rShell - targetR);
    for (const auto& g : out.validMeas) {
        const double rd = std::abs(g.r - targetR);
        if (rd < bestRDiff) { bestRDiff = rd; rShell = g.r; }
    }
    const double rTol = std::max(0.02, 0.05 * rShell);
    out.shellMeas.reserve(out.validMeas.size());
    for (const auto& g : out.validMeas) {
        if (std::abs(g.r - rShell) <= rTol) {
            out.shellMeas.push_back(&g);
        }
    }
    if (out.shellMeas.empty()) {
        for (const auto& g : out.validMeas) out.shellMeas.push_back(&g);
    }

    out.M = M;
    out.N = N;
    out.rawSr = rawSr;
    out.origSrInt = snapSofaSampleRate(rawSr);
    out.delayMode = delayMode;
    out.rShell = rShell;
    out.ok = true;
    return out;
}

}  // namespace spatial

// SpatialStage — Frameless Apple / B&O-Style Automated Hearing Test Wizard Modal
// Strictly implements ISO 8253-1 Modified Hughson-Westlake Automated Staircase.

#include "app/gui_app.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

#include "app/ui_typography.h"
#include "app/ui_widgets.h"
#include "imgui.h"

namespace spatial {

using namespace ui;

namespace {

static const char* kFreqFullLabels[kHearingBands] = {
    "250 Hz", "500 Hz", "1 kHz", "2 kHz", "4 kHz", "8 kHz"
};

}  // namespace

// =============================================================================
// APPLE / B&O-STYLE FRAMELESS ACOUSTIC HEARING TEST MODAL
// Strictly uses ISO 8253-1 Modified Hughson-Westlake Automated Staircase:
//  - Zero manual slider fallback, zero trial-count / dB / stimulus-state leaks!
//  - Custom frameless dark-glass container + circular acoustic listening pad
// =============================================================================
void SpatialStageApp::renderHearingTestWizardModal() {
    if (earUi_.openWizardRequested) {
        earUi_.openWizardRequested = false;
        earUi_.auditionPreviewOn = false;
        earUi_.wizardOpen = true;
        ImGui::OpenPopup("##hearing_cal_modal");
    }

    const ImVec2 vpSz = ImGui::GetMainViewport()->Size;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    const float modalW = std::clamp(dp(548.0f), dp(460.0f), vpSz.x - dp(40.0f));
    const float modalH = std::clamp(dp(468.0f), dp(400.0f), vpSz.y - dp(40.0f));
    ImGui::SetNextWindowSize(ImVec2(modalW, modalH), ImGuiCond_Always);

    const bool isRightStep = (earUi_.wizardStep == 2);
    const ImU32 stageAccentU32 = isRightStep ? kColEarRight : kColEarLeft;
    const ImVec4 stageBorder = isRightStep ? ImVec4(0.98f, 0.58f, 0.24f, 0.42f)
                                           : ImVec4(0.15f, 0.85f, 0.96f, 0.40f);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, dp(16.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(16.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.25f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.25f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.055f, 0.075f, 0.122f, 0.99f));
    ImGui::PushStyleColor(ImGuiCol_Border, stageBorder);
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0.020f, 0.028f, 0.055f, 0.72f));

    bool openFlag = earUi_.wizardOpen;
    if (ImGui::BeginPopupModal("##hearing_cal_modal", &openFlag,
                               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                               ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        if (!openFlag || config_.params.outputTarget != OutputTarget::Headphones || uiSnap_.preferredPhysicalUnplugged ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            abortHearingTest();
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar(5);
            return;
        }

        const ImVec2 winP0 = ImGui::GetWindowPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float padX = dp(28.0f);
        const float innerW = modalW - padX * 2.0f;
        const float timeSec = static_cast<float>(ImGui::GetTime());
        const float dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.10f);

        if (earUi_.wizardInterludeGuardSec > 0.0f) {
            earUi_.wizardInterludeGuardSec = std::max(0.0f, earUi_.wizardInterludeGuardSec - dt);
        }
        if (earUi_.wizardBandGuardSec > 0.0f) {
            earUi_.wizardBandGuardSec = std::max(0.0f, earUi_.wizardBandGuardSec - dt);
        }

        // Subtle ambient top aura inside the frameless dark-glass modal
        const bool showRightAccent = (earUi_.wizardStep == 2) && !earUi_.wizardEarInterlude;
        const ImU32 auraTop = earUi_.wizardEarInterlude ? IM_COL32(52, 211, 153, 28)
                            : (showRightAccent ? IM_COL32(251, 146, 60, 26) : IM_COL32(38, 216, 246, 26));
        const ImU32 auraBot = IM_COL32(14, 19, 31, 0);
        dl->AddRectFilledMultiColor(winP0, ImVec2(winP0.x + modalW, winP0.y + dp(128.0f)),
                                    auraTop, auraTop, auraBot, auraBot);

        // Per-ear adjacent-band clinical anchor calculator (1k -> 2k -> 4k -> 8k -> 500 -> 250 Hz!)
        auto computeClinicalStartDb = [&](int step, int seqIdx) noexcept -> float {
            const int freqIdx = kHearingClinicalOrder[std::clamp(seqIdx, 0, kHearingBands - 1)];
            const auto& arr = (step == 1) ? earUi_.draftThreshL : earUi_.draftThreshR;
            const auto& meas = (step == 1) ? earUi_.draftMeasuredL : earUi_.draftMeasuredR;
            if (seqIdx == 0) {
                // 1 kHz familiarization (~45-50 dB HL = -30 dBFS peak = -33 dBFS RMS, clearly audible yet gentle!):
                // Right ear anchors safely to Left 1k + 20 dB (capped <= -25 dBFS for ear safety!).
                if (step == 2 && earUi_.draftMeasuredL[2]) {
                    return std::clamp(earUi_.draftThreshL[2] + 20.0f, -65.0f, -25.0f);
                }
                return std::clamp(-30.0f + earUi_.testRefOffsetDb, -75.0f, -20.0f);
            }
            // Adjacent parent along clinical branching tree: 2k<-1k, 4k<-2k, 8k<-4k, 500<-1k, 250<-500
            static constexpr int kParentBand[kHearingBands] = { 1, 2, 2, 2, 3, 4 };
            const int parentIdx = kParentBand[freqIdx];
            if (meas[parentIdx]) {
                return arr[parentIdx] + 20.0f + 0.5f * (kHearingIso226RefDb[freqIdx] - kHearingIso226RefDb[parentIdx]);
            }
            return -30.0f + earUi_.testRefOffsetDb + 0.5f * kHearingIso226RefDb[freqIdx];
        };

        auto startStaircaseForCurrentBand = [&]() {
            const int seqIdx = std::clamp(earUi_.wizardBandIdx, 0, kHearingBands - 1);
            const int freqIdx = kHearingClinicalOrder[seqIdx];
            const float startDb = computeClinicalStartDb(earUi_.wizardStep, seqIdx);
            earUi_.staircaseSeed = earUi_.staircaseSeed * 1664525u + 1013904223u;
            earUi_.staircase.startBand(freqIdx,
                                       earUi_.staircaseSeed ^ static_cast<uint32_t>(earUi_.wizardStep * 37 + freqIdx * 131),
                                       startDb);
            earUi_.wizardBandGuardSec = 0.35f; // Prevent accidental Space double-tap on band lock!
        };

        auto advanceBand = [&](bool saveStaircaseResult) {
            const int seqIdx = std::clamp(earUi_.wizardBandIdx, 0, kHearingBands - 1);
            const int freqIdx = kHearingClinicalOrder[seqIdx];
            earUi_.wizardTotalFalseAlarms += earUi_.staircase.falseAlarmCount();
            if (saveStaircaseResult) {
                if (earUi_.wizardStep == 1) {
                    earUi_.draftThreshL[freqIdx] = earUi_.staircase.lockedThresholdDbfs();
                    earUi_.draftMeasuredL[freqIdx] = true;
                } else if (earUi_.wizardStep == 2) {
                    earUi_.draftThreshR[freqIdx] = earUi_.staircase.lockedThresholdDbfs();
                    earUi_.draftMeasuredR[freqIdx] = true;
                }
            }
            if (earUi_.wizardBandIdx + 1 < kHearingBands) {
                ++earUi_.wizardBandIdx;
                startStaircaseForCurrentBand();
            } else if (earUi_.wizardStep == 1) {
                // Enter calm Ear Transition Interlude before Right ear (keep external audio muted!)
                earUi_.wizardEarInterlude = true;
                earUi_.wizardInterludeGuardSec = 0.65f;
                engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, 3, 1000.0f, kHearingFloorDbfs, 0.0f);
            } else {
                earUi_.wizardStep = 3;
                earUi_.wizardBandIdx = 0;
            }
        };

        // Tick Modified Hughson-Westlake automated staircase BEFORE driving RT keepAlive!
        if ((earUi_.wizardStep == 1 || earUi_.wizardStep == 2) && !earUi_.wizardEarInterlude && !earUi_.wizardMuted) {
            const int seqIdx = std::clamp(earUi_.wizardBandIdx, 0, kHearingBands - 1);
            const int freqIdx = kHearingClinicalOrder[seqIdx];
            if (earUi_.staircase.phase() == StaircasePhase::Idle || earUi_.staircase.bandIndex() != freqIdx) {
                startStaircaseForCurrentBand();
            }
            if (earUi_.staircase.tick(dt) || earUi_.staircase.phase() == StaircasePhase::BandLocked) {
                advanceBand(true);
            }
        }

        // Refresh 240 ms RT watchdog lease EVERY rendered frame while modal is active!
        // Keep external program audio muted (SilentHold) throughout Pause, Ear Interlude,
        // and Step 4 Report so background music never jumpscares the user mid-calibration;
        // closing/applying/canceling calls abortHearingTest() for a smooth 20 ms restore.
        if (!earUi_.wizardMuted && !earUi_.wizardEarInterlude && earUi_.wizardStep <= 3) {
            if (earUi_.wizardStep == 0) {
                // True BS.1770-4 -19.0 LUFS (= Spotify Quiet/Low) + in-app slider [-18, +6] dB!
                engine_.hearingTestMut().keepAlive(HearingTestMode::ReferenceNoise, 3, 1000.0f,
                                                   -19.0f + earUi_.testRefOffsetDb, 0.0f);
            } else if (earUi_.wizardStep == 1 || earUi_.wizardStep == 2) {
                const int earMask = (earUi_.wizardStep == 1) ? 1 : 2;
                const int seqIdx = std::clamp(earUi_.wizardBandIdx, 0, kHearingBands - 1);
                const int freqIdx = kHearingClinicalOrder[seqIdx];
                if (earUi_.staircase.isStimulusSounding()) {
                    engine_.hearingTestMut().keepAlive(HearingTestMode::PulsedWarble, earMask,
                                                       kHearingFreqsHz[freqIdx], earUi_.staircase.currentLevelDbfs(), 0.0f);
                } else {
                    engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, earMask,
                                                       kHearingFreqsHz[freqIdx], kHearingFloorDbfs, 0.0f);
                }
            } else if (earUi_.wizardStep == 3) {
                const int idx = std::clamp(earUi_.wizardBandIdx, 0, kCenterAlignBands - 1);
                const float centerLvl = std::clamp(-32.0f + earUi_.testRefOffsetDb, -56.0f, -20.0f);
                engine_.hearingTestMut().keepAlive(HearingTestMode::CenterNoise, 3,
                                                   kCenterAlignFreqsHz[idx], centerLvl, earUi_.draftCenterBal[idx]);
            }
        } else {
            engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, 3, 1000.0f, kHearingFloorDbfs, 0.0f);
        }

        // ---- CUSTOM FRAMELESS HEADER (Icon + Title + Stage Badge + Clean Close [X]) ----
        const ImU32 hdrAccentU32 = earUi_.wizardEarInterlude ? kColGreen : stageAccentU32;
        const float hdrY = dp(20.0f);
        const float hdrCy = winP0.y + hdrY + dp(15.0f);
        DrawVectorIcon(dl, VectorIcon::Headphones, ImVec2(winP0.x + padX + dp(9.0f), hdrCy),
                       dp(9.0f), hdrAccentU32, dpiScale_);
        ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
        const char* modalTitle = "听音校准";
        const ImVec2 mtTs = ImGui::CalcTextSize(modalTitle);
        dl->AddText(ImVec2(winP0.x + padX + dp(26.0f), hdrCy - mtTs.y * 0.5f), kColTextPrimary, modalTitle);
        ImGui::PopFont();

        const char* stageName = earUi_.wizardEarInterlude ? "准备右耳"
                              : (earUi_.wizardStep == 0) ? "基准音量"
                              : (earUi_.wizardStep == 1) ? "左耳测听"
                              : (earUi_.wizardStep == 2) ? "右耳测听"
                              : (earUi_.wizardStep == 3) ? "声像居中"
                                                         : "校准报告";
        ImGui::PushFont(fonts_.regular, typo::kCaption);
        const ImVec2 snTs = ImGui::CalcTextSize(stageName);
        const float pillX = winP0.x + padX + dp(26.0f) + mtTs.x + dp(12.0f);
        const float pillW = snTs.x + dp(16.0f);
        const float pillH = dp(22.0f);
        dl->AddRectFilled(ImVec2(pillX, hdrCy - pillH * 0.5f), ImVec2(pillX + pillW, hdrCy + pillH * 0.5f),
                          (hdrAccentU32 & 0x00FFFFFFu) | (30u << 24), pillH * 0.5f);
        dl->AddText(ImVec2(pillX + (pillW - snTs.x) * 0.5f, hdrCy - snTs.y * 0.5f), hdrAccentU32, stageName);
        ImGui::PopFont();

        const float closeSz = dp(30.0f);
        ImGui::SetCursorPos(ImVec2(modalW - padX - closeSz, hdrY));
        if (DolbyIconButton("##wiz_close_x", VectorIcon::CloseX, ImVec2(closeSz, closeSz), dpiScale_)) {
            abortHearingTest();
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar(5);
            return;
        }

        // ---- SLEEK 4-SEGMENT PROGRESS TRACK ----
        const float progY = winP0.y + dp(62.0f);
        const float segGap = dp(6.0f);
        const float segW = (innerW - segGap * 3.0f) * 0.25f;
        const float segH = dp(4.0f);
        for (int s = 0; s < 4; ++s) {
            const float sx = winP0.x + padX + s * (segW + segGap);
            dl->AddRectFilled(ImVec2(sx, progY), ImVec2(sx + segW, progY + segH),
                              IM_COL32(255, 255, 255, 22), segH * 0.5f);
            float fillFrac = 0.0f;
            ImU32 fillCol = kColCyan;
            if (earUi_.wizardEarInterlude) {
                if (s <= 1) { fillFrac = 1.0f; fillCol = kColGreen; }
            } else if (earUi_.wizardStep > s) {
                fillFrac = 1.0f;
                fillCol = (earUi_.wizardStep == 4) ? kColCyanBright : kColGreen;
            } else if (earUi_.wizardStep == s) {
                if (s == 1 || s == 2) {
                    fillFrac = std::clamp((static_cast<float>(earUi_.wizardBandIdx) + 0.5f) / static_cast<float>(kHearingBands), 0.12f, 0.96f);
                    fillCol = (s == 2) ? kColEarRight : kColEarLeft;
                } else if (s == 3) {
                    fillFrac = std::clamp((static_cast<float>(earUi_.wizardBandIdx) + 0.5f) / static_cast<float>(kCenterAlignBands), 0.20f, 0.95f);
                    fillCol = kColCyan;
                } else {
                    fillFrac = 1.0f;
                    fillCol = kColCyan;
                }
            }
            if (fillFrac > 0.0f) {
                dl->AddRectFilled(ImVec2(sx, progY), ImVec2(sx + segW * fillFrac, progY + segH),
                                  fillCol, segH * 0.5f);
            }
        }

        const float bodyTopY = dp(82.0f);
        const float footerY = modalH - dp(60.0f);
        const float footerH = dp(38.0f);

        // =====================================================================
        // STEP 0: -19 LUFS Reference Chord + In-App Test Volume Slider (0px overflow!)
        // =====================================================================
        if (earUi_.wizardStep == 0) {
            const float cx = winP0.x + modalW * 0.5f;
            const float cy = winP0.y + bodyTopY + dp(56.0f);
            const float breath = earUi_.wizardMuted ? 0.0f : (0.5f + 0.5f * std::sin(timeSec * 2.4f));

            dl->AddCircle(ImVec2(cx, cy), dp(48.0f) + dp(6.0f) * breath,
                          IM_COL32(38, 216, 246, static_cast<int>(24 + 22 * (1.0f - breath))), 48, dp(1.2f));
            dl->AddCircle(ImVec2(cx, cy), dp(39.0f) + dp(3.0f) * breath,
                          IM_COL32(38, 216, 246, 54), 48, dp(1.3f));
            dl->AddCircleFilled(ImVec2(cx, cy), dp(32.0f), IM_COL32(18, 42, 64, 215), 48);
            dl->AddCircle(ImVec2(cx, cy), dp(32.0f), IM_COL32(38, 216, 246, 170), 48, dp(1.6f));
            DrawVectorIcon(dl, VectorIcon::Headphones, ImVec2(cx, cy), dp(14.0f),
                           earUi_.wizardMuted ? kColTextMuted : kColCyanBright, dpiScale_);

            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
            const char* h0 = "确认舒适的测听基准音量";
            const ImVec2 h0Ts = ImGui::CalcTextSize(h0);
            dl->AddText(ImVec2(cx - h0Ts.x * 0.5f, winP0.y + bodyTopY + dp(116.0f)), kColTextPrimary, h0);
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, typo::kBody);
            const char* s0 = "当前播放轻柔参考和弦 · 若接近平时听歌音量直接开始即可";
            const ImVec2 s0Ts = ImGui::CalcTextSize(s0);
            dl->AddText(ImVec2(cx - s0Ts.x * 0.5f, winP0.y + bodyTopY + dp(146.0f)), kColTextSecondary, s0);
            ImGui::PopFont();

            // Clean glass slider card for in-app test volume (-18 .. +6 dB, 0 dB = -19 LUFS)
            const float cardY = winP0.y + bodyTopY + dp(178.0f);
            const float cardH = dp(88.0f);
            const float cPad = dp(16.0f);
            dl->AddRectFilled(ImVec2(winP0.x + padX, cardY), ImVec2(winP0.x + modalW - padX, cardY + cardH),
                              IM_COL32(10, 15, 26, 185), dp(12.0f));
            dl->AddRect(ImVec2(winP0.x + padX, cardY), ImVec2(winP0.x + modalW - padX, cardY + cardH),
                        kColHairline, dp(12.0f));

            ImGui::PushFont(fonts_.regular, typo::kBody);
            dl->AddText(ImVec2(winP0.x + padX + cPad, cardY + dp(10.0f)), kColTextPrimary, "测试基准音量");
            ImGui::PopFont();

            char refVal[36];
            if (std::abs(earUi_.testRefOffsetDb) < 0.25f) {
                std::snprintf(refVal, sizeof(refVal), "标准 (-19 LUFS)");
            } else {
                std::snprintf(refVal, sizeof(refVal), "%+.0f dB (%.0f LUFS)",
                              earUi_.testRefOffsetDb, -19.0f + earUi_.testRefOffsetDb);
            }
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kAxisTick);
            const ImVec2 rvTs = ImGui::CalcTextSize(refVal);
            dl->AddText(ImVec2(winP0.x + modalW - padX - cPad - rvTs.x, cardY + dp(11.0f)), kColCyanBright, refVal);
            ImGui::PopFont();

            const float slW = innerW - cPad * 2.0f;
            const float slLocalY = bodyTopY + dp(212.0f);
            // Subtle 0 dB center notch at (0 - (-18)) / 24 = 0.75 of track
            const float zeroNotchX = winP0.x + padX + cPad + slW * (18.0f / 24.0f);
            dl->AddLine(ImVec2(zeroNotchX, winP0.y + slLocalY + dp(5.0f)),
                        ImVec2(zeroNotchX, winP0.y + slLocalY + dp(21.0f)), IM_COL32(255, 255, 255, 52), dp(1.2f));
            ImGui::SetCursorPos(ImVec2(padX + cPad, slLocalY));
            if (DolbyHSlider("##wiz_ref_vol", slW, &earUi_.testRefOffsetDb, -18.0f, 6.0f, 0.0f, dpiScale_)) {
                earUi_.testRefOffsetDb = std::clamp(std::round(earUi_.testRefOffsetDb), -18.0f, 6.0f);
                earUi_.wizardMuted = false; // Instant audition feedback when dragging!
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                DolbyTooltip("双击恢复标准 (-19 LUFS)", dpiScale_);
            }

            ImGui::PushFont(fonts_.regular, typo::kAxisTick);
            const float tickY = cardY + dp(62.0f);
            dl->AddText(ImVec2(winP0.x + padX + cPad, tickY), kColTextMuted, "更轻 (-18 dB)");
            const char* midLbl = "标准";
            const ImVec2 mlTs = ImGui::CalcTextSize(midLbl);
            dl->AddText(ImVec2(zeroNotchX - mlTs.x * 0.5f, tickY), kColTextMuted, midLbl);
            const char* hiLbl = "更响 (+6 dB)";
            const ImVec2 hlTs = ImGui::CalcTextSize(hiLbl);
            dl->AddText(ImVec2(winP0.x + modalW - padX - cPad - hlTs.x, tickY), kColTextMuted, hiLbl);
            ImGui::PopFont();

            // Gentle 1-line extreme DAC/amp hint
            ImGui::PushFont(fonts_.regular, typo::kAxisTick);
            const char* dacHint = "若拉到头仍偏轻或偏响，再微调耳放或系统音量 · 测听中请保持音量不变";
            const ImVec2 dhTs = ImGui::CalcTextSize(dacHint);
            dl->AddText(ImVec2(cx - dhTs.x * 0.5f, cardY + cardH + dp(14.0f)), kColTextMuted, dacHint);
            ImGui::PopFont();

            // Clean footer: [取消] [暂停/恢复] ... [开始左耳测听]
            ImGui::SetCursorPos(ImVec2(padX, footerY));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            if (DolbyOutlineButton("取消##wiz_c0", ImVec2(dp(84.0f), footerH), dpiScale_)) {
                abortHearingTest();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine(0, dp(10.0f));
            if (DolbyOutlineButton(earUi_.wizardMuted ? "恢复试听##wiz_mute" : "暂停试听##wiz_mute",
                                   ImVec2(dp(104.0f), footerH), dpiScale_, earUi_.wizardMuted)) {
                earUi_.wizardMuted = !earUi_.wizardMuted;
            }
            const float goW = dp(164.0f);
            ImGui::SameLine(0, std::max(dp(10.0f), innerW - dp(84.0f) - dp(10.0f) - dp(104.0f) - goW));
            if (DolbyOutlineButton("开始左耳测听##wiz_n0", ImVec2(goW, footerH), dpiScale_, true)) {
                earUi_.wizardStep = 1;
                earUi_.wizardBandIdx = 0;
                earUi_.wizardMuted = false;
                earUi_.wizardEarInterlude = false;
                earUi_.wizardTotalFalseAlarms = 0;
                earUi_.draftMeasuredL.fill(false);
                earUi_.draftMeasuredR.fill(false);
                startStaircaseForCurrentBand();
            }
            ImGui::PopFont();
        }
        // =====================================================================
        // EAR TRANSITION INTERLUDE (Calm 0.65s-guarded rest between Left & Right)
        // =====================================================================
        else if (earUi_.wizardEarInterlude) {
            const float cx = winP0.x + modalW * 0.5f;
            const float cy = winP0.y + bodyTopY + dp(108.0f);

            dl->AddCircleFilled(ImVec2(cx, cy), dp(46.0f), IM_COL32(20, 74, 62, 195), 48);
            dl->AddCircle(ImVec2(cx, cy), dp(46.0f), kColGreen, 48, dp(2.0f));
            DrawVectorIcon(dl, VectorIcon::Check, ImVec2(cx, cy), dp(18.0f), kColGreen, dpiScale_);

            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kPageTitleCompact);
            const char* itH = "左耳测听已完成";
            const ImVec2 ihTs = ImGui::CalcTextSize(itH);
            dl->AddText(ImVec2(cx - ihTs.x * 0.5f, cy + dp(68.0f)), kColTextPrimary, itH);
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, typo::kBody);
            const char* itS = "放松片刻，接下来将用相同方式测试右耳（按空格或点击开始）";
            const ImVec2 isTs = ImGui::CalcTextSize(itS);
            dl->AddText(ImVec2(cx - isTs.x * 0.5f, cy + dp(108.0f)), kColTextSecondary, itS);
            ImGui::PopFont();

            const bool guardReady = (earUi_.wizardInterludeGuardSec <= 0.0f);
            auto enterRightEar = [&]() {
                earUi_.wizardEarInterlude = false;
                earUi_.wizardStep = 2;
                earUi_.wizardBandIdx = 0;
                earUi_.wizardMuted = false;
                startStaircaseForCurrentBand();
            };
            if (guardReady && (ImGui::IsKeyPressed(ImGuiKey_Space, false) || ImGui::IsKeyPressed(ImGuiKey_Enter, false))) {
                enterRightEar();
            }

            ImGui::SetCursorPos(ImVec2(padX, footerY));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            if (DolbyOutlineButton("重测左耳末点##wiz_back_l", ImVec2(dp(136.0f), footerH), dpiScale_)) {
                earUi_.wizardEarInterlude = false;
                earUi_.wizardStep = 1;
                earUi_.wizardBandIdx = kHearingBands - 1;
                startStaircaseForCurrentBand();
            }
            const float rGoW = dp(168.0f);
            ImGui::SameLine(0, innerW - dp(136.0f) - rGoW);
            if (!guardReady) ImGui::BeginDisabled();
            if (DolbyOutlineButton("开始右耳测听##wiz_go_r", ImVec2(rGoW, footerH), dpiScale_, true)) {
                enterRightEar();
            }
            if (!guardReady) ImGui::EndDisabled();
            ImGui::PopFont();
        }
        // =====================================================================
        // STEP 1 & 2: Left / Right Ear — Clinical Order (1k->2k->4k->8k->500->250)
        // Clean circular tactile listening pad (ZERO round count / dB / cue leaks!)
        // =====================================================================
        else if (earUi_.wizardStep == 1 || earUi_.wizardStep == 2) {
            const bool isLeft = (earUi_.wizardStep == 1);
            const int seqIdx = std::clamp(earUi_.wizardBandIdx, 0, kHearingBands - 1);
            const int freqIdx = kHearingClinicalOrder[seqIdx];
            const ImU32 earCol = isLeft ? kColEarLeft : kColEarRight;

            // Top sub-bar: Left [Frequency + "· X / 6"] | Right [6 Clean Progress Dots]
            const float infoY = winP0.y + bodyTopY + dp(4.0f);
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
            const char* fLbl = kFreqFullLabels[freqIdx];
            const ImVec2 fTs = ImGui::CalcTextSize(fLbl);
            dl->AddText(ImVec2(winP0.x + padX, infoY), earCol, fLbl);
            ImGui::PopFont();

            char seqTag[24];
            std::snprintf(seqTag, sizeof(seqTag), "·  %d / %d", seqIdx + 1, kHearingBands);
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const ImVec2 sqTs = ImGui::CalcTextSize(seqTag);
            dl->AddText(ImVec2(winP0.x + padX + fTs.x + dp(10.0f), infoY + (fTs.y - sqTs.y) * 0.55f),
                        kColTextMuted, seqTag);
            ImGui::PopFont();

            const float dotGap = dp(14.0f);
            const float dotsStartX = winP0.x + modalW - padX - (kHearingBands - 1) * dotGap - dp(5.0f);
            const float dotCy = infoY + fTs.y * 0.5f;
            for (int b = 0; b < kHearingBands; ++b) {
                const float dx = dotsStartX + b * dotGap;
                if (b < seqIdx) {
                    dl->AddCircleFilled(ImVec2(dx, dotCy), dp(4.2f), kColGreen, 16);
                } else if (b == seqIdx) {
                    dl->AddCircleFilled(ImVec2(dx, dotCy), dp(8.5f), (earCol & 0x00FFFFFFu) | (46u << 24), 18);
                    dl->AddCircleFilled(ImVec2(dx, dotCy), dp(4.8f), earCol, 18);
                } else {
                    dl->AddCircle(ImVec2(dx, dotCy), dp(3.8f), IM_COL32(255, 255, 255, 48), 16, dp(1.2f));
                }
            }

            // Centerpiece: Large Circular Tactile Acoustic Listening Pad
            // Ambient breathing is strictly continuous sine (NEVER synced to tone playback!)
            const float padR = dp(82.0f);
            const float padDia = padR * 2.0f;
            const float padCx = winP0.x + modalW * 0.5f;
            const float padCy = winP0.y + bodyTopY + dp(148.0f);

            ImGui::SetCursorScreenPos(ImVec2(padCx - padR, padCy - padR));
            const bool rawClick = ImGui::InvisibleButton("##wiz_heard_circle", ImVec2(padDia, padDia));
            const ImVec2 mp = ImGui::GetIO().MousePos;
            const bool insideCircle = (std::hypot(mp.x - padCx, mp.y - padCy) <= padR + dp(6.0f));
            const bool padHov = ImGui::IsItemHovered() && insideCircle;
            const bool padAct = ImGui::IsItemActive() && insideCircle;

            const bool inputReady = !earUi_.wizardMuted && (earUi_.wizardBandGuardSec <= 0.0f);
            const bool spaceHit = inputReady && ImGui::IsKeyPressed(ImGuiKey_Space, false);
            if (((rawClick && insideCircle) || spaceHit) && inputReady) {
                earUi_.staircase.onUserHeard();
                if (earUi_.staircase.phase() == StaircasePhase::BandLocked) {
                    advanceBand(true);
                }
            }

            const float hitRem = earUi_.staircase.hitFlashSec();
            const float faRem = earUi_.staircase.falseAlarmFlashSec();
            const bool hitFlash = (hitRem > 0.0f);
            const bool faFlash = (faRem > 0.0f);

            if (!earUi_.wizardMuted) {
                const float breath = 0.5f + 0.5f * std::sin(timeSec * 2.0f);
                dl->AddCircle(ImVec2(padCx, padCy), padR + dp(16.0f) + dp(5.0f) * breath,
                              (earCol & 0x00FFFFFFu) | (static_cast<ImU32>(18 + 14 * (1.0f - breath)) << 24), 64, dp(1.1f));
                dl->AddCircle(ImVec2(padCx, padCy), padR + dp(7.0f),
                              (earCol & 0x00FFFFFFu) | (46u << 24), 64, dp(1.2f));
            }
            if (hitFlash) {
                const float prog = 1.0f - std::clamp(hitRem / 0.35f, 0.0f, 1.0f);
                const float ripR = padR + dp(6.0f) + dp(26.0f) * prog;
                const int ripA = static_cast<int>(180.0f * (1.0f - prog));
                dl->AddCircle(ImVec2(padCx, padCy), ripR,
                              (kColGreen & 0x00FFFFFFu) | (static_cast<ImU32>(ripA) << 24), 64, dp(2.2f));
            }

            const ImU32 discFill = earUi_.wizardMuted
                                       ? IM_COL32(20, 26, 40, 195)
                                       : (hitFlash ? IM_COL32(20, 74, 62, 230)
                                                   : (faFlash ? IM_COL32(66, 46, 22, 215)
                                                              : (padAct ? (isLeft ? IM_COL32(22, 86, 114, 235) : IM_COL32(102, 56, 26, 235))
                                                                        : (padHov ? (isLeft ? IM_COL32(20, 62, 86, 230) : IM_COL32(82, 46, 24, 230))
                                                                                  : (isLeft ? IM_COL32(15, 38, 58, 225) : IM_COL32(52, 32, 22, 225))))));
            const ImU32 discEdge = earUi_.wizardMuted
                                       ? kColHairlineMid
                                       : (hitFlash ? kColGreen : (faFlash ? kColAmber : earCol));
            dl->AddCircleFilled(ImVec2(padCx, padCy), padR, discFill, 64);
            dl->AddCircle(ImVec2(padCx, padCy), padR - dp(6.0f),
                          IM_COL32(255, 255, 255, earUi_.wizardMuted ? 10 : 20), 64, dp(1.0f));
            dl->AddCircle(ImVec2(padCx, padCy), padR, discEdge, 64, dp(padHov || hitFlash ? 2.4f : 1.8f));

            const char* mainTxt = earUi_.wizardMuted ? "已暂停" : "听到了";
            const char* subTxt  = earUi_.wizardMuted ? "点击下方继续" : "点击或按空格";
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kPageTitleCompact);
            const ImVec2 mTs = ImGui::CalcTextSize(mainTxt);
            dl->AddText(ImVec2(padCx - mTs.x * 0.5f, padCy - mTs.y * 0.68f),
                        earUi_.wizardMuted ? kColTextMuted : kColTextPrimary, mainTxt);
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const ImVec2 sTs = ImGui::CalcTextSize(subTxt);
            dl->AddText(ImVec2(padCx - sTs.x * 0.5f, padCy + dp(18.0f)),
                        earUi_.wizardMuted ? kColTextMuted : kColTextSecondary, subTxt);
            ImGui::PopFont();

            // Single calm whisper line below the circle (STRICTLY zero round/dB/stimulus info!)
            const char* whisper = earUi_.wizardMuted
                                      ? "测听已暂停"
                                      : (faFlash
                                             ? (earUi_.staircase.falseAlarmCount() >= 3
                                                    ? "提示音很轻，请放松耐心等待「滴-滴-滴」再按"
                                                    : "未发声，请听到轻微「滴-滴-滴」后再按")
                                             : (isLeft ? "专注聆听左耳，隐约听到「滴-滴-滴」即刻按下"
                                                       : "专注聆听右耳，隐约听到「滴-滴-滴」即刻按下"));
            const ImU32 whisperCol = earUi_.wizardMuted ? kColTextMuted
                                   : (faFlash ? kColAmber : kColTextSecondary);
            ImGui::PushFont(fonts_.regular, typo::kBody);
            const ImVec2 wTs = ImGui::CalcTextSize(whisper);
            dl->AddText(ImVec2(padCx - wTs.x * 0.5f, padCy + padR + dp(30.0f)), whisperCol, whisper);
            ImGui::PopFont();

            // Clean minimal footer bar
            ImGui::SetCursorPos(ImVec2(padX, footerY));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            if (DolbyOutlineButton("返回##wiz_prev", ImVec2(dp(84.0f), footerH), dpiScale_)) {
                if (earUi_.wizardBandIdx > 0) {
                    --earUi_.wizardBandIdx;
                    startStaircaseForCurrentBand();
                } else if (earUi_.wizardStep == 2) {
                    // Return cleanly to the Ear Transition Interlude (keep external audio muted!)
                    earUi_.wizardEarInterlude = true;
                    earUi_.wizardInterludeGuardSec = 0.25f;
                    engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, 3, 1000.0f, kHearingFloorDbfs, 0.0f);
                } else {
                    earUi_.wizardStep = 0;
                }
            }
            ImGui::SameLine(0, dp(10.0f));
            if (DolbyOutlineButton(earUi_.wizardMuted ? "继续##wiz_pause" : "暂停##wiz_pause",
                                   ImVec2(dp(84.0f), footerH), dpiScale_, earUi_.wizardMuted)) {
                earUi_.wizardMuted = !earUi_.wizardMuted;
                if (!earUi_.wizardMuted) startStaircaseForCurrentBand();
            }
            const float skipW = dp(112.0f);
            ImGui::SameLine(0, std::max(dp(10.0f), innerW - dp(84.0f) - dp(10.0f) - dp(84.0f) - skipW));
            if (DolbyOutlineButton("跳过频点##wiz_skip_b", ImVec2(skipW, footerH), dpiScale_)) {
                // Smart skip: if skipped before staircase converged, fill ISO 226 neutral anchored to this ear's 1 kHz!
                float skipVal = earUi_.staircase.currentLevelDbfs();
                if (earUi_.staircase.trialCount() < 2) {
                    const float ear1k = isLeft
                                            ? (earUi_.draftMeasuredL[2] ? earUi_.draftThreshL[2] : (-65.0f + earUi_.testRefOffsetDb))
                                            : (earUi_.draftMeasuredR[2] ? earUi_.draftThreshR[2] : (-65.0f + earUi_.testRefOffsetDb));
                    skipVal = std::clamp(ear1k + kHearingIso226RefDb[freqIdx],
                                         kHearingFloorDbfs, kHearingCeilingDbfs[freqIdx]);
                }
                if (isLeft) earUi_.draftThreshL[freqIdx] = skipVal;
                else        earUi_.draftThreshR[freqIdx] = skipVal;
                advanceBand(false);
            }
            ImGui::PopFont();
        }
        // =====================================================================
        // STEP 3: Optional Center-Imaging Alignment (Visual L --- ● --- R Gauge)
        // =====================================================================
        else if (earUi_.wizardStep == 3) {
            const int idx = std::clamp(earUi_.wizardBandIdx, 0, kCenterAlignBands - 1);
            float& bal = earUi_.draftCenterBal[idx];
            const float cx = winP0.x + modalW * 0.5f;

            // 3 sleek frequency pills
            ImGui::SetCursorPos(ImVec2(padX, bodyTopY + dp(8.0f)));
            ImGui::PushFont(fonts_.regular, typo::kCaption);
            const char* cLbls[3] = { "500 Hz · 人声", "2 kHz · 辅音", "6 kHz · 空间" };
            int cIdx = idx;
            if (DolbySegmented("##wiz_center_seg", cLbls, 3, &cIdx, innerW, dp(32.0f), dpiScale_)) {
                earUi_.wizardBandIdx = cIdx;
            }
            ImGui::PopFont();

            // Visual head-center stereo imaging gauge card
            const float gaugeY = winP0.y + bodyTopY + dp(62.0f);
            const float gaugeH = dp(84.0f);
            dl->AddRectFilled(ImVec2(winP0.x + padX, gaugeY), ImVec2(winP0.x + modalW - padX, gaugeY + gaugeH),
                              IM_COL32(10, 15, 26, 185), dp(12.0f));
            dl->AddRect(ImVec2(winP0.x + padX, gaugeY), ImVec2(winP0.x + modalW - padX, gaugeY + gaugeH),
                        kColHairline, dp(12.0f));

            const float trackX0 = winP0.x + padX + dp(46.0f);
            const float trackX1 = winP0.x + modalW - padX - dp(46.0f);
            const float trackY = gaugeY + gaugeH * 0.5f;
            dl->AddLine(ImVec2(trackX0, trackY), ImVec2(trackX1, trackY), IM_COL32(255, 255, 255, 36), dp(2.0f));
            dl->AddLine(ImVec2(cx, trackY - dp(12.0f)), ImVec2(cx, trackY + dp(12.0f)), IM_COL32(255, 255, 255, 65), dp(1.2f));

            const float normPos = std::clamp((bal + 6.0f) / 12.0f, 0.0f, 1.0f);
            const float orbX = trackX0 + normPos * (trackX1 - trackX0);
            dl->AddCircleFilled(ImVec2(orbX, trackY), dp(15.0f), IM_COL32(38, 216, 246, 38), 24);
            dl->AddCircleFilled(ImVec2(orbX, trackY), dp(7.5f), kColCyanBright, 24);

            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kControl);
            dl->AddText(ImVec2(winP0.x + padX + dp(20.0f), trackY - dp(9.0f)), kColEarLeft, "L");
            dl->AddText(ImVec2(winP0.x + modalW - padX - dp(30.0f), trackY - dp(9.0f)), kColEarRight, "R");
            ImGui::PopFont();

            // Clean slider + guidance
            ImGui::PushFont(fonts_.regular, typo::kBody);
            const char* cHint = "微调滑块，使声音恰好稳稳停在眉心正中央（可选）";
            const ImVec2 chTs = ImGui::CalcTextSize(cHint);
            dl->AddText(ImVec2(cx - chTs.x * 0.5f, gaugeY + gaugeH + dp(20.0f)), kColTextSecondary, cHint);
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(padX, bodyTopY + dp(196.0f)));
            DolbyHSlider("##wiz_bal", innerW, &bal, -6.0f, 6.0f, 0.0f, dpiScale_);

            char bRead[32];
            if (std::abs(bal) < 0.05f) std::snprintf(bRead, sizeof(bRead), "正中 0.0 dB");
            else std::snprintf(bRead, sizeof(bRead), "%s %.1f dB", bal < 0.0f ? "偏左" : "偏右", std::abs(bal));
            ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.regular, typo::kCaption);
            const ImVec2 brTs = ImGui::CalcTextSize(bRead);
            dl->AddText(ImVec2(cx - brTs.x * 0.5f, winP0.y + bodyTopY + dp(232.0f)), kColCyanBright, bRead);
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(padX, footerY));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            if (DolbyOutlineButton("跳过看报告##wiz_skip", ImVec2(dp(124.0f), footerH), dpiScale_)) {
                earUi_.draftHasCenter = false;
                earUi_.wizardStep = 4;
                engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, 3, 1000.0f, kHearingFloorDbfs, 0.0f);
            }
            const float cnW = dp(156.0f);
            ImGui::SameLine(0, innerW - dp(124.0f) - cnW);
            const char* cNext = (idx + 1 < kCenterAlignBands) ? "下一频段##wiz_cn" : "生成专属报告##wiz_cn";
            if (DolbyOutlineButton(cNext, ImVec2(cnW, footerH), dpiScale_, true)) {
                earUi_.draftHasCenter = true;
                if (idx + 1 < kCenterAlignBands) ++earUi_.wizardBandIdx;
                else {
                    earUi_.wizardStep = 4;
                    engine_.hearingTestMut().keepAlive(HearingTestMode::SilentHold, 3, 1000.0f, kHearingFloorDbfs, 0.0f);
                }
            }
            ImGui::PopFont();
        }
        // =====================================================================
        // STEP 4: Hero Circular Score Gauge Report + Apply
        // =====================================================================
        else {
            const HearingScoreResult res = computeHearingScore(
                earUi_.draftThreshL.data(), earUi_.draftThreshR.data(), true);
            const float cx = winP0.x + modalW * 0.5f;
            const float gaugeCy = winP0.y + bodyTopY + dp(62.0f);
            const float gaugeR = dp(50.0f);

            const bool isValid = (res.validity == HearingScoreValidity::Valid);
            const ImU32 ringCol = !isValid ? kColAmber
                                : (res.score >= 90 ? kColCyanBright : (res.score >= 78 ? kColGreen : kColAmber));

            // Glowing circular score arc
            dl->AddCircle(ImVec2(cx, gaugeCy), gaugeR, IM_COL32(255, 255, 255, 20), 64, dp(5.5f));
            if (isValid) {
                const float frac = std::clamp(static_cast<float>(res.score) / 100.0f, 0.05f, 1.0f);
                const float a0 = -3.14159265f * 0.5f;
                const float a1 = a0 + frac * 6.28318530f;
                dl->PathArcTo(ImVec2(cx, gaugeCy), gaugeR, a0, a1, 56);
                dl->PathStroke(ringCol, ImDrawFlags_None, dp(5.5f));
            }
            dl->AddCircleFilled(ImVec2(cx, gaugeCy), gaugeR - dp(5.5f), IM_COL32(12, 18, 32, 220), 56);

            if (isValid) {
                char numBuf[16];
                std::snprintf(numBuf, sizeof(numBuf), "%d", res.score);
                ImGui::PushFont(fonts_.mono ? fonts_.mono : fonts_.bold, 34.0f);
                const ImVec2 nTs = ImGui::CalcTextSize(numBuf);
                dl->AddText(ImVec2(cx - nTs.x * 0.5f, gaugeCy - nTs.y * 0.64f), ringCol, numBuf);
                ImGui::PopFont();
                ImGui::PushFont(fonts_.regular, typo::kCaption);
                const ImVec2 uTs = ImGui::CalcTextSize("/ 100");
                dl->AddText(ImVec2(cx - uTs.x * 0.5f, gaugeCy + dp(14.0f)), kColTextMuted, "/ 100");
                ImGui::PopFont();
            } else {
                ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kCardTitle);
                const ImVec2 uTs = ImGui::CalcTextSize("--");
                dl->AddText(ImVec2(cx - uTs.x * 0.5f, gaugeCy - uTs.y * 0.5f), kColAmber, "--");
                ImGui::PopFont();
            }

            // Rank pill directly below ring
            ImGui::PushFont(fonts_.bold ? fonts_.bold : fonts_.regular, typo::kBody);
            const ImVec2 rTs = ImGui::CalcTextSize(res.rankTitle);
            const float rPillW = rTs.x + dp(24.0f);
            const float rPillH = dp(24.0f);
            const float rPillY = gaugeCy + gaugeR + dp(12.0f);
            dl->AddRectFilled(ImVec2(cx - rPillW * 0.5f, rPillY), ImVec2(cx + rPillW * 0.5f, rPillY + rPillH),
                              (ringCol & 0x00FFFFFFu) | (32u << 24), rPillH * 0.5f);
            dl->AddRect(ImVec2(cx - rPillW * 0.5f, rPillY), ImVec2(cx + rPillW * 0.5f, rPillY + rPillH),
                        (ringCol & 0x00FFFFFFu) | (130u << 24), rPillH * 0.5f);
            dl->AddText(ImVec2(cx - rTs.x * 0.5f, rPillY + (rPillH - rTs.y) * 0.5f), ringCol, res.rankTitle);
            ImGui::PopFont();

            // 2x2 sleek 4-metric chip grid when valid
            float nextY = rPillY + rPillH + dp(12.0f);
            if (isValid) {
                char ms[4][36];
                std::snprintf(ms[0], sizeof(ms[0]), "双耳对称  %d/100", res.symmetryPct);
                std::snprintf(ms[1], sizeof(ms[1]), "高频延伸  %d/100", res.hfClarityPct);
                std::snprintf(ms[2], sizeof(ms[2]), "人声中频  %d/100", res.vocalMidPct);
                std::snprintf(ms[3], sizeof(ms[3]), "全频均衡  %d/100", res.flatnessPct);
                const float statW = dp(176.0f);
                const float statH = dp(28.0f);
                const float statGapX = dp(12.0f);
                const float statGapY = dp(8.0f);
                ImGui::PushFont(fonts_.regular, typo::kCaption);
                for (int k = 0; k < 4; ++k) {
                    const int r = k / 2;
                    const int c = k % 2;
                    const float sx = cx + (c == 0 ? (-statW - statGapX * 0.5f) : (statGapX * 0.5f));
                    const float sy = nextY + r * (statH + statGapY);
                    dl->AddRectFilled(ImVec2(sx, sy), ImVec2(sx + statW, sy + statH),
                                      IM_COL32(255, 255, 255, 10), dp(7.0f));
                    dl->AddRect(ImVec2(sx, sy), ImVec2(sx + statW, sy + statH), kColHairline, dp(7.0f));
                    const ImVec2 ts = ImGui::CalcTextSize(ms[k]);
                    dl->AddText(ImVec2(sx + (statW - ts.x) * 0.5f, sy + (statH - ts.y) * 0.5f),
                                kColTextPrimary, ms[k]);
                }
                ImGui::PopFont();
                nextY += statH * 2.0f + statGapY + dp(10.0f);
            }

            // Concise commentary (+ gentle false-alarm reliability note if needed)
            ImGui::PushFont(fonts_.regular, typo::kBody);
            std::string bodyMsg = !res.vocalBiasHint.empty()
                                      ? (std::string(res.comment) + " " + res.vocalBiasHint)
                                      : std::string(res.comment);
            if (isValid && earUi_.wizardTotalFalseAlarms >= 8) {
                bodyMsg += "（静默期误触稍多，若想更精准可在安静环境复测）";
            }
            const float msgW = ImGui::CalcTextSize(bodyMsg.c_str()).x;
            if (msgW <= innerW) {
                dl->AddText(ImVec2(cx - msgW * 0.5f, nextY), IM_COL32(214, 227, 245, 255), bodyMsg.c_str());
            } else {
                ImGui::SetCursorScreenPos(ImVec2(winP0.x + padX, nextY));
                DrawWrappedTextUtf8(bodyMsg.c_str(), innerW, ImVec4(0.84f, 0.89f, 0.96f, 1.0f), 2.0f);
            }
            ImGui::PopFont();

            ImGui::PushFont(fonts_.regular, typo::kAxisTick);
            const char* discShort = "结果仅用于个人耳机听感微调，不构成医疗诊断建议。";
            const ImVec2 dTs = ImGui::CalcTextSize(discShort);
            dl->AddText(ImVec2(cx - dTs.x * 0.5f, winP0.y + footerY - dp(24.0f)), kColTextMuted, discShort);
            ImGui::PopFont();

            ImGui::SetCursorPos(ImVec2(padX, footerY));
            ImGui::PushFont(fonts_.regular, typo::kAction);
            if (DolbyOutlineButton("重新测试##wiz_retry", ImVec2(dp(112.0f), footerH), dpiScale_)) {
                earUi_.wizardStep = 0;
                earUi_.wizardBandIdx = 0;
                earUi_.wizardMuted = false;
                earUi_.wizardEarInterlude = false;
                earUi_.wizardTotalFalseAlarms = 0;
                earUi_.draftMeasuredL.fill(false);
                earUi_.draftMeasuredR.fill(false);
            }
            const float appW = dp(172.0f);
            ImGui::SameLine(0, innerW - dp(112.0f) - appW);
            if (!isValid) ImGui::BeginDisabled();
            if (DolbyOutlineButton("应用专属曲线##wiz_apply", ImVec2(appW, footerH), dpiScale_, true)) {
                config_.hearingProfile.hasMeasurement = true;
                config_.hearingProfile.rawThreshLDbfs = earUi_.draftThreshL;
                config_.hearingProfile.rawThreshRDbfs = earUi_.draftThreshR;
                config_.hearingProfile.hasCenterAlign = earUi_.draftHasCenter;
                config_.hearingProfile.centerBalanceDb = earUi_.draftCenterBal;
                config_.hearingProfile.boundHpKey = config_.hpCalSelectedKey;
                config_.hearingProfile.boundHpName = config_.hpCalSelectedName;
                config_.hearingProfile.boundHpWasEnabled = config_.params.hpCalEqEnabled;
                config_.hearingProfile.boundPhysicalId = uiSnap_.activePhysicalId;
                recomputePersonalHearingFromProfile(true, true);
                abortHearingTest();
                setEarToast("已保存你的专属左右耳补偿曲线", kColGreen);
                ImGui::CloseCurrentPopup();
            }
            if (!isValid) ImGui::EndDisabled();
            ImGui::PopFont();
        }

        ImGui::EndPopup();
    } else if (earUi_.wizardOpen) {
        abortHearingTest();
    }
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(5);
}

}  // namespace spatial

# SpatialStage v1.1 第 1 步最终工程规划（P0 底座修补 + 蓝/绿平行 4 场景 UI 重构 + 工程防崩与限幅体检）

> **定稿日期**：2026-12-25  
> **前置基线**：`v1.0.0 / FP11.3`（`commit 1a50023`）  
> **红队审查状态**：已通过 **3 路独立对抗性红队审查**（DSP 实时安全 / Win32-COM-网络 / 状态机-持久化-UI 架构），全部关键与重要隐患已纳入下方最终方案。

---

## 一、硬性红线（绝不妥协）

1. **音乐核心零改动**：`src/dsp/upmixer_widestage_3oa.h/.cpp`（FP11.3）**0 行逻辑变更**；默认音乐听感与回归指标 100% 保持不变。
2. **不打断运行中进程**：全程在独立构建目录 `build_step1/` 编译与验收，绝不强杀用户正在听歌的 `build/SpatialStage.exe`。
3. **实时音频线程纪律**：`0` RT 堆分配、`0` 锁、`0` NaN、单核 CPU `< 10%`。
4. **大响度限幅器问题只体检不偷改**：Step 1 仅实测并输出详细体检报告，绝不擅自改动音乐响度或限幅行为。

---

## 二、红队吸收后的最终技术设计

### 模块 A：DSP P0 底座修补与末级 2ch 耳机校音槽位
- **`src/dsp/spatial_types.h`**：
  - 新增原生 5.1/7.1 控制：`nativeLfeDryBypass = true`（行业标准干声低通直出）、`nativeLfeGainDb = 0.0f` (`[-6, +6]`)、`nativeSurroundTrimDb = 0.0f` (`[-3, +6]`)；
  - 新增末级 2ch 耳机硬件校音 EQ 参数槽位：`hpCalEqEnabled = false`、`hpCalEqStrength = 1.0f`、`hpCalPeqCount = 0`、`hpCalPeqPreampDb = 0.0f`、`hpCalPeq[16]`（默认关闭，零听感变化）；
  - `SpatialMeters` 新增 `hpCalAutoPreampDb`（不覆盖用户 EQ 的 `eqAutoPreampDb`）。
- **`src/dsp/obr_pool.h/.cpp`**：
  - `encodeWindowsSurroundTo3OA(..., bool skipLfe = false)` 支持跳过 LFE（ch3）绕过房间混响；
  - 新增 `measuredLowFreqDelay()`（基于 Direct 房间 20–100 Hz 实测相位群延迟，48 kHz 下约 79 采样），确保 LFE 延迟对齐不重复叠加 120 Hz 低通群延迟。
- **`src/dsp/eq_bank.h/.cpp`**：
  - 新增 `updateFromHpCalParams(const SpatialParams&)`：无 HF Q 限制（完整保留 AutoEq 5–9 kHz 窄带修补）、逐字段 FNV-1a 哈希（消除 `PeqBandSpec` 填充字节 UB）、`computeAutoPreamp()` 额外扫描所有启用频段中心频率（消除高 Q 峰漏扫）、采样率无关 10 ms `smoothPreamp_` 淡回 1.0（消除关 EQ 爆音且默认关闭时位级零开销直返）、开关跳变时清理 SVF 状态防历史状态串音。
- **`src/dsp/spatial_engine.h/.cpp`**：
  - 重命名 `nativeSurroundTrimDb_[3]` → `nativeRoomCalDb_[3]` 消除命名冲突；
  - **修复 `detectedIs51_` 抖动**：引入粘性锁存 `seen71SideCh_`（一旦 8ch 的 SL/SR 有信号，整个多声道会话锁定 7.1 绝不误切 5.1）；
  - **输入测表与 `updateInputDetector()` 顺序修正**：先判定原生多声道，再计算 `inPeakL/R` 与 `inRmsAcc_`（多声道下采用下混/全通道能量，修复纯中置/纯环绕下 `inRmsDb = -96 dB` 导致回环误判的 Bug）；
  - **修复原生 5.1/7.1 `Win+Alt+V` Bypass 漏声道 Bug**：`preObrDryL_/R_` 执行统一无分支 ITU-R BS.775 下混（`L = FL + 0.7071*C + 0.7071*ch4 + 0.7071*ch6 + 0.5*LFE`，右侧对称），同时修好 `VolumeLeveler` 侧链静音门限与 Hard Bypass 2ch 输出；
  - **修复 7.1 热爆炸误触发限幅器永久静音**：在 `detectedNativeSurround_` 下，仅当合并前单输入通道 `max_c |workIn_[c]| > 0.966f` 时才允许反馈保护计数（保留 100% 真实声卡自激保护，彻底免疫 7.1 下混或 `+6 dB` 重低音爆炸误静音）；
  - **原生 5.1/7.1 LFE 干声直出 + 环绕微调 + 电影对白增强（红队关键补洞！）**：
    - 复用 `earyWin8_` 零增栈空间作为 `nativeWork`；对 `ch 4..nIn-1` 施加 10 ms 平滑 `nativeSurroundTrimDb`；
    - 对 `ch 2 (C)` 支持 `vocalDirectMix`（柔和 `0..+3.5 dB` 中置对白提亮 + 非 Direct 房间下将对白直达分量分流至 `RoomProfile::Direct`，让电影「清晰对白 / 人声对白增强」在绿色 5.1/7.1 电影下同样真实生效！）；
    - LFE 干声支路经零分配 2 阶 Butterworth 120 Hz LPF + 扣除 LPF 群延迟（`2.207 ms`）后的对齐延迟 `clamp(measuredLowFreqDelay - lpfGd, 0, 1023)` + 10 ms 平滑 `nativeLfeGainDb`，以恒定 `1/sqrt(2)`（`-3.01 dB/ear`，独立于 `nativeRoomCalDb_[rIdx]` 防 Reverberant 掉 2 dB）合入双耳湿声，并在 `nativeLfeDryBypass` 切换时做平滑过渡；
  - **末级 2ch `hpCalEq_`**：挂载在 `Win+Alt+V` 交叉淡变与 `leveler_` 之后、`TruePeakSafetyLimiter` 之前，仅耳机模式运行（传入 `std::min(nOut, 2)` 防单声道双重滤波），家庭影院与硬直通自动绕过。

### 模块 B：Win32 幽灵 `Tab` 卡键根治、`AppRouter` 防崩降级、精准软件分类与检查更新
- **`src/app/main.cpp`**：
  - `WndProc` 内严禁在 `ImGui::GetCurrentContext() == nullptr` 时访问 ImGui；`WM_SETFOCUS` / `WM_KILLFOCUS` / `WM_ACTIVATE(WA_INACTIVE)` / `WM_CANCELMODE` / `WM_EXITMENULOOP` 设置 `g_needKeyboardResync = true`（不丢点击聚焦事件）；
  - 每帧 `ImGui_ImplWin32_NewFrame()` 之后、`ImGui::NewFrame()` 之前，以 `isFg && (GetAsyncKeyState(vk) & 0x8000)` 校验 `ImGuiKey_Tab`、所有修饰键 **以及 Dear ImGui 1.93.2 的 `ImGuiMod_Alt/Ctrl/Shift/Super`**；窗口失焦时清零所有残留键盘键位；
  - 同步把 `--page=` CLI 参数钳位上限更新为 `0..4` 支持 5 标签冒烟测试。
- **`src/audio/policy_config_seh.h` + `src/audio/app_router.h/.cpp` + `tools/spatial_watchdog.cpp`**：
  - 抽取共享纯 POD `__declspec(noinline)` SEH 辅助头 `policy_config_seh.h`（`/EHsc` 下零 C++ 析构冲突，HSTRING 读取与释放均包裹在 `__try/__except` 内），同时保护主程序与看门狗进程；
  - 进程级原子熔断器 `s_policyFaulted` + `std::atomic<bool> factoryReady_ / policyDegraded_`；`initialize()` 阶段执行只读自检（允许 `S_OK` 与 `ERROR_NOT_FOUND` 为正常），异常立即熔断降级并通过 `UiAudioSnapshot` 提示使用「全局接管」（并诚实告知单应用/语音直通暂不可用）。
- **`src/audio/process_sentinel.h/.cpp`**：
  - 新增 `AppCategory`（`Unknown / Music / Movie / Game / Voice`），`enumerateSessions` 接收 `userGameProfiles`；
  - 新增零 `OpenProcess` 路径启发式识别游戏（`\steamapps\common\`、`\epic games\`、`-win64-shipping.exe` 等），严格优先级：`Voice > userGameProfiles > VideoPlayer > MusicPlayer > Browser > GameConfigStore/GamePath > Unknown`（防止 `Win+G` 误把 Chrome/VLC 标成游戏）；修复多 PID 活跃流 `e.pid` 未更新 Bug；
  - 绿色 5.1/7.1 分类时，浏览器（Edge/Chrome/WebView2）与 `Microsoft.Media.Player.exe` 按原生 5.1 影音归入 `Movie`。
- **`src/app/update_checker.h/.cpp` + `CMakeLists.txt`**：
  - 注入 `SPATIALSTAGE_VERSION_STR="${PROJECT_VERSION}"`，链接原生 `winhttp`；
  - 手动触发异步检查 `https://api.github.com/repos/lambdacdm/SpatialStage/releases/latest`：支持 `shared_ptr<CheckState>` 安全生命周期（关软件不挂死、重复点击不 `std::terminate`）、Win10 TLS 1.3→1.2 降级、自动代理回退、256 KB 响应上限、深度=1 安全 JSON 扫描、SemVer 2.0 预发布比较，以及严格 `https://github.com/lambdacdm/SpatialStage/` 前缀白名单防 `ShellExecuteW` 注入。

### 模块 C：UI 拆分模块化、5 顶栏、蓝/绿平行 8 槽记忆与 4 场景差异化界面
- **文件拆分**（消除 3545 行巨石 `gui_app.cpp`，同时顺手删除 `controlWorkerMain` L280–297 的历史跨线程数据竞争）：
  - `src/app/gui_app.h` + `src/app/gui_app.cpp`（生命周期、控制线程、蓝/绿平行状态机、顶栏、输出条、横幅、底栏、设备选择弹窗、主外壳）
  - `src/app/gui_radar.cpp`（`drawSpatialRadar` + `drawCombinedEqPlot`）
  - `src/app/gui_soundstage_pages.cpp`（左侧栏 + 4 场景差异化主面板 + 实时软件胶囊 + 杜比 `[ 默认 ]` 按钮）
  - `src/app/gui_tools_pages.cpp`（均衡器 / 应用 / 高级调音 / 新增「设置」页）
  - `src/app/update_checker.h/.cpp`（检查更新）
- **蓝（2.0）/ 绿（5.1/7.1）平行 8 槽记忆（`config_store.h/.cpp`, `dspTuningVersion=9`）**：
  - `SceneSlot`（`Music / Movie / Game / Custom`），`blueScenes[4]` 与 `greenScenes[4]` 独立保存与恢复（每槽独立记住 `levelerStrength` 与 `eqEnabled`，全局保留设备/EQ曲线/硬件校音/输出目标/热键等）；
  - 完整无损迁移旧版 `dspTuningVersion <= 8` 配置（保留用户现有自定义宽度/氛围、EQ 与设备）；启动恒以蓝轨初始化；
  - 蓝↔绿状态机运行于 `tickPeriodic()`（最小化到托盘同样生效）：进入绿轨时立即触发会话刷新并开启 `2.5 s` 宽限期重分类（游戏 > 电影 > 音乐 > 自定义，绝不把临时试探槽位写脏），记录 `lastGreenPrimaryExe_` 防止 20 s 暂停恢复后覆盖用户手动选择；
  - 同步更新托盘右键菜单为 `音乐 / 电影 / 游戏 / 自定义`（作用于当前激活轨）；
  - 修复 `DolbyNumberCapsule` `activeMap` 跨帧残留并通过 `capsuleEpoch_` 防止点击 `[ 默认 ]` 或切场景时把旧输入文本写回新场景；修复雷达双击与胶囊右键复位始终使用当前场景出厂默认值。
- **视觉定稿全部落地**：
  - 顶栏 5 标签居中：`空间声场 | 均衡器 | 应用 | 高级调音 | 设置`（移除右上角齿轮）；
  - 主面板右上角放杜比同款 `[ 默认 ]` 按钮（未改灰态禁用，改动任意项亮起，按蓝/绿轨精确判定）；
  - `全局接管` 去掉 `开/关` 下移与 `环绕声虚拟` 平级，移除 `快捷键 Win+Alt+V` 文字（改为悬停提示），提示语精简为 `🎧 开启时必须佩戴耳机聆听`；
  - `DolbyRoomCard` 新增 `bool showIcon = true`（保留全部图标绘制代码以备日后恢复），主界面传 `false` 渲染 ~46dp 纯文字紧凑卡片且「推荐」胶囊行内排版防重叠；
  - 4 场景卡片：
    - **♫ 音乐**：当前音乐播放器单行胶囊（未开全局接管支持一键接管）+ `虚拟声场` + 纯文字 `虚拟听音室`；
    - **🎬 电影**：当前视频/播放器单行胶囊 + `观影风格（标准影院 | 清晰对白 | 深夜模式）` + `人声对白增强` 滑块（蓝/绿双轨皆生效），隐藏环绕细节；
    - **🎮 游戏**：当前开启的游戏单行胶囊（附语音隔离提示）+ `游戏模式（竞技定位 | 3A 沉浸）` + **仅绿 7.1 时并排展开 `重低音音量` 与 `侧后方音量`**（蓝 2.0 隐藏），隐藏环绕细节；
    - **🎛 自定义**：蓝 2.0 下完整展示 `虚拟声场` + 纯文字 `虚拟听音室` + `延迟模式`；绿 7.1 下收起不可用的 `虚拟声场`/`延迟模式` 为清爽绿标提示，并展开 `虚拟听音室` + 并排 `重低音音量` / `侧后方音量`（彻底杜绝 670dp 最小窗口高度溢出！）；
  - **⚙ 设置（第 5 页）**：左栏完整常规与快捷键设置 + 安全退出；右上新手 3 步开声指南（实时检测虚拟驱动徽章 + VB-Cable 下载 + 系统声音面板）；右下自动版本号 + 手动异步 `检查更新` + GitHub（`https://github.com/lambdacdm/SpatialStage`）/ Releases / Issues 链接。

---

## 三、验收门槛与限幅器专项体检

1. `build_step1/` 独立全量零警告编译通过（不触碰运行中的 `build/SpatialStage.exe`）。
2. `dsp_tests.exe` 原 9 项 + 新增 P0 单元测试全绿：
   - Test 10：原生 5.1/7.1 Bypass ITU-R BS.775 下混无声道丢失 + 500 ms 热 7.1 爆炸不误触限幅器永久静音；
   - Test 11：原生 7.1 LFE 干声 120 Hz LPF 滚降 + 三房间跨采样率 `C + LFE` 同相叠加平直（`|err| < 0.5 dB`）+ `±6 dB` 精度；
   - Test 12：原生 7.1 侧/后环绕微调（仅 SL/SR/RL/RR 变、FL/FR/C 不变）+ 绿 7.1 `vocalDirectMix` 对白增益验证；
   - Test 13：末级 2ch `hpCalEq_`（仅耳机模式生效、高 Q AutoEq 不误砍、0 RT 堆分配、关闭时 `WideStage3OA` 比特级零漂移）。
3. `audio_bridge_tests.exe`（含 `AppRouter` SEH 自检与 `UpdateChecker` SemVer/JSON 单元测试）全绿。
4. `calibrate_modes.exe` 与 10 首真曲音乐零漂移回归 + 大响度流行歌限幅前后专项体检报告（记录 pre/post TP、GR、hard-clamp 采样数与 LUFS 差）。
5. `SpatialStage.exe --smoke-test --page=0..4` 全部 5 个主页面正常渲染并干净退出（exit code 0）。

---

## 四、Step 1 实测验收与限幅器体检报告（已全部通过）

### 4.1 自动化回归结果（`build_step1/` 独立 Release 编译，零编译错误/新增警告）

| 验收项 | 结果 | 关键指标 |
|---|---|---|
| `src/dsp/upmixer_widestage_3oa.h/.cpp` 零触碰 | **PASS** | `git diff` 严格为空 |
| `dsp_tests.exe`（Test 1–13） | **PASS（13/13）** | 0 RT 堆分配；CPU 占用 8.32%（<10%）；7.1 BS.775 Bypass 完整保声道且 500ms 爆炸 `feedbackTripped=0`；LFE 120 Hz LPF 滚降精确、三房间 60 Hz 响度差 `0.00 dB`、`C+LFE` 40/60/80 Hz 同相叠加误差 `-0.01 / -0.02 / -0.05 dB`；侧后方 `+6 dB` 精确；绿 7.1 对白增强 `+4.19 dB`；`hpCalEq` 高 Q（7 kHz Q=6 +6 dB）无误砍、0 RT 分配、关闭态 `maxDiff=0.000e+00` |
| `audio_bridge_tests.exe` | **PASS（0 失败）** | 漂移重采样 ±200 ppm 锁相通过；家庭影院 7.1 声道映射通过；`ProcessSentinel` 零 `OpenProcess` 分类优先级与游戏路径启发式通过；`AppRouter` 死 PID 注册表清理通过；`UpdateChecker` SemVer 2.0 + Depth-1 JSON + URL 白名单净化通过；`ConfigStore` 蓝/绿 8 槽默认与脏状态判定通过；`AppRouter` Win11 Build 26100 SEH 自检通过（`ready=1, faulted=0`，实测发现无活跃 `IAudioClient` 进程在 Win11 26100 下返回 `E_INVALIDARG 0x80070057` 已精准适配） |
| `calibrate_modes.exe` | **PASS** | 拉伸等响跨度 `0.18 LUFS`；15 点网格跨度 `0.42 LUFS`（≤0.80）；原生 7.1 三房间响度 `-12.71 / -12.71 / -12.71 LUFS`（跨度 `0.00 dB`） |
| 10 首真曲 × 5 引擎模式零漂移回归 | **PASS（50/50 比特级一致）** | `build/render_wav_bench.exe`（v1.0.0）vs `build_step1/render_wav_bench.exe`（v1.1 Step 1）全 10 首真曲 × 5 模式 `globalMaxDiff = 0.000e+00`（`bitExact = True`） |
| GUI 5 页冒烟 + 1650×1050 视觉核查 | **PASS（5/5）** | `--smoke-test --page=0..4` 全部 exit code 0（已隔离单实例互斥与音频路由，不干扰前台播放）；全屏截图核查并修复了「设置」页重复引导条及第 3 步编号换行细节 |

### 4.2 限幅器余量专项体检报告（纯诊断，Step 1 未改动任何音乐 DSP）

使用编译后的 `spatial_dsp.lib` 对 10 首 48 kHz 真曲（覆盖 `-35.3` 至 `-6.2 LUFS` 动态范围）在默认音乐配置（`WideStage3OA 135° Ambient`）下对比**限幅前精确信号（-18 dB 净空还原）**与**限幅后实出信号**（`-1.0 dBTP` 阈值、`1.0 ms` 前瞻）：

#### A. 当前默认音乐配置（`+1.15 dB` 补偿，135° Ambient）

| 曲目 | Dry LUFS | Dry TP | 限幅前 PreTP | 限幅后 PostTP | 响度损失 dLUFS | 最大压限 GR | 触发比例 | 硬削波采样数 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `01_CafeMaison_MonoVocal` | -17.21 | -8.10 | -7.73 | -7.73 | +0.000 | 0.00 dB | 0.0% | 0 |
| `02_SophieWorld_CommPop` | -15.01 | -3.46 | -0.61 | -0.98 | -0.003 | -0.37 dB | 0.6% | 0 |
| `03_Comxxpuda_CommPan` | -9.66 | +0.29 | **+7.82** | -0.90 | **-1.956** | **-8.72 dB** | **85.8%** | **373** |
| `04_DreamReal_OrigWarm` | -15.74 | -2.86 | -1.09 | -1.09 | +0.000 | 0.00 dB | 0.0% | 0 |
| `05_RunwayShow_OrigBright` | -9.77 | +0.17 | **+6.67** | -0.92 | **-1.476** | **-7.57 dB** | **62.1%** | **395** |
| `06_WakeUp_OrigLossless` | -6.20 | +0.17 | **+7.17** | -0.87 | **-4.083** | **-8.02 dB** | **99.9%** | **938** |
| `07_Cosmic_SunoAI_AntiPh` | -15.62 | -2.88 | -1.75 | -1.75 | +0.000 | 0.00 dB | 0.0% | 0 |
| `08_UserPop_RefClip` | -12.64 | -1.87 | **+1.42** | -0.95 | -0.229 | -2.36 dB | 41.9% | **27** |
| `09_UPZhu_Narrator_Dry` | -20.17 | -2.96 | -3.20 | -3.20 | +0.000 | 0.00 dB | 0.0% | 0 |
| `10_PinkFloyd_Money_Intro` | -35.30 | -18.89 | -15.98 | -15.98 | +0.000 | 0.00 dB | 0.0% | 0 |

- **汇总（+1.15 dB 默认）**：**5/10** 首触发限幅；最重 `PreTP = +7.82 dBTP`、最大压限 `-8.72 dB`、累计硬削波采样 **`1,733`** 个。
- **对照（+0.00 dB 补偿）**：**4/10** 首触发限幅；最重 `PreTP = +6.67 dBTP`、最大压限 `-7.57 dB`、累计硬削波采样 **`1,318`** 个（其中 `08_UserPop` 触发率从 `41.9%` 降至 `10.6%`，硬削波从 `27` 降至 `4`）。

#### B. 体检结论与 Phase 2 优化建议
1. **普通规范化流媒体（-15 LUFS 及以下，如开启 Spotify 音量标准化）**：几乎零限幅、零削波，动态完全透明。
2. **未标准化大响度商业母带（-10 ~ -6 LUFS）**：经空间化相位重组 + HRIR 滤波后，峰值相对干声可再抬高 `+5.5 ~ +7.5 dB`；同时当前 `TruePeakSafetyLimiter` 实际仅初始化了 `1.0 ms` 前瞻且使用指数平滑起音（`attackCoeff_`），导致超快瞬态在包络跟上前撞上末级硬限幅（`if (y > ceiling_) y = ceiling_`），产生总计 `1,733` 个硬削波采样与高达 `-4.08 LUFS` 的压缩。
3. **Phase 2 精准修复方向（已定位根因，待用户确认后再动音乐链）**：
   - 将 `TruePeakSafetyLimiter` 升级为真正的 **2–3 ms 前瞻滑动最小增益窗 + 平滑起音/双时间常数释放（Lookahead True-Peak Limiter）**，在不降低 `-15 LUFS` 正常曲目响度的前提下，彻底消除超快瞬态撞硬削波的毛刺；
   - 可选评估在大动态/未标准化场景下是否提供更柔和的防过载余量策略。

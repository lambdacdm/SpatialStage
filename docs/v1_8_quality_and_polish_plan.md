# SpatialStage v1.8 战略评估记录与四步迭代工程规划

> **基线提交**：`a271a68`（含隔壁 AI 刚合入的 `bf8d320` 5-state `Win+Alt+V` 低延迟直通、`e09179d` 与 `a271a68` 游戏提示优化；工作区干净，`dsp_tests` 与 `audio_bridge_tests` 全绿；48 kHz 黄金对比 WAV 已落盘至会话 `scratch/golden_a271a68/`）。
> **硬红线**：
> 1. 默认常规听音路径（`OBR KU100` 听音室 `1.5 m`、工坊关闭、EQ 关闭、个人听觉关闭，以及 `bf8d320` 的 5-state `Win+Alt+V` 低延迟直通）在每一步完成后必须保持 **`0.000e+00` 比特精确不变**。
> 2. 全部步骤完成后仅执行本地 `git commit`，**未经用户明确许可严禁 `git push` 到 GitHub 远程**。
> 3. 严禁强制结束正在运行的 `SpatialStage.exe` 进程；唯一构建目录固定为 `build/`。

---

## 第一部分：4 子代理全面战略评估记录（归档）

基于 `c1d761a` 代码库逐行取证（架构审计、性能画像、技术路线与音质天花板、论文与文档核对），四项战略议题核心结论如下：

### 一句话总览

| 议题 | 结论 |
|---|---|
| **1. 简化重构** | **不做大拆大改**（Wave 1/2 已拿走 70% 架构红利，大重构风险极高）；但极值得做 **1–2 天外科手术式清理 + 顺手修掉本次审计抓出的 4 个真实潜伏 Bug**。 |
| **2. 性能优化** | 实时音频 CPU 与常规 UI 渲染已进入边际递减区（不必盲目微优化）；但 **冷启动耗时、默认空载 RAM、12.5 MB EXE 体积、创意工坊静音 60 FPS 空转** 存在 4 个低风险“捡钱级”优化点。 |
| **3. 下一阶段方向** | **🥇 环绕声音质精准破局（4 个真实短板） ＞ 🥈 头动追踪（仅克制做 OpenTrack UDP/OSC） ＞ 🥉 系统级纯端点 APO（强烈不建议直做，建议短期 VST3/CLAP + 远期签名虚拟驱动）**。 |
| **4. 论文 Update** | **现在不必大改重写**（FP12 核心与全套数据仍 100% 比特有效）；当前真正急需更新的是停在 `v1.1.0` 的 `README.md`，论文仅需发版时做 15 分钟 §7 勘误，新算法留作独立第二篇论文。 |

### 一、简化重构评估（拒绝大重构，只做精准排雷 + 局部去重）
- 仓库手写代码 ~54.7k 行（`src/app/` 23.9k、`src/dsp/` 22.6k、`src/audio/` 8.3k，另含两份自动生成房间表），`CMakeLists.txt` 分层健康（`spatial_dsp` 零 OS/UI 依赖、`IAudioTransport` + `AudioControlWorker` 已解耦 STA/MTA）。强拆 `SpatialStageApp` 为 MVC/MVVM 或把 `SpatialEngine` 改写为多态树几乎零用户收益且极易破坏 `0.000e+00` 旁路一致性。
- **4 个已实证的真实潜伏 Bug（在 `a271a68` 上再次核对确认全部依然存在）**：
  1. `src/app/config_store.cpp:1590–1645`：旧配置迁移时的 `saveToPath` 写在 `ensureStarterTenBand` / `clampListeningDistanceM` / `mirrorLiveHeadphoneToAllScenes` / 空 HP 清理**之前**，老用户升级时可能把未同步的空 `hp0..hp4` 块写盘污染下次启动。
  2. `src/dsp/spatial_engine.cpp:326–358` & `1995–2013`：`computePublishedAlgoLatency()` 漏掉了 `useAdjustableRoom`；且 `Workshop + AdjustableRoom`（如山谷回音/教堂穹顶）分支漏接雷达点击试听 `audCh` 注入（点击虚拟音箱无声）。
  3. `src/app/gui_app.cpp:749–763`：`updateBlueGreenStateMachine()` 中 Green 模式延迟重分类切场景后漏调 `syncPinnaRoomIfNeeded(config_.params.roomProfile)`。
  4. `src/audio/audio_control_worker.cpp:702` + `wasapi_bridge.cpp`：运行中用户在 `mmsys.cpl` 更改虚拟声卡通道数（`2.0 ↔ 7.1`）或物理 DAC 格式/采样率时，`workerRefreshEndpoints` 仅对比设备 ID 与 `isRunning()`，不会重启桥接，导致 `spscRing_` 卡在 2ch 静默截断 `C/LFE/SL/SR/RL/RR`。
- **局部去重与测试拆分**：
  - `SpatialEngine::processBlock` 局部提取私有内联助手（合并完全重复的双组渐变 EQ 执行器 `applyUnifiedEq` / `applyFlavorEq`、雷达试听 3OA 注入、`<80 Hz` 低音重组、末尾限幅与表头汇报），零 RT 开销、零破坏 `bf8d320` 5-state 旁路。
  - `tests/dsp_tests.cpp`（合入 `bf8d320` 后已达 7,430 行）按模块拆分为 5 个 `.cpp` 编译单元并支持 `--filter <子串>`。
- **明确延后**：不拆 `SpatialStageApp` 状态机、不删 `v<12` 历史迁移链路与旧耳机字段。

### 二、性能优化评估（不卷 RT CPU，专攻 4 个高 ROI 低风险点）
- 核心 DSP（WideStage 3OA AVX2+FMA + 无序 PFFFT、EqBank SSE2、两级房间卷积）已在 1–3% 单核且 `0 RT 堆分配`；静态页面已实现 `0 FPS` 睡眠。
- **4 个高回报低风险优化点**：
  1. **冷启动阻塞消除**：`SpatialEngine::prepare()` 在 `ShowWindow()` 之前同步执行 1,136 次 OBR 解码 + 96 次 16384 点 FFT（仅为了测 3 个确定性常量 `ref3OAEnergy[3]`），且 `Obr3OAPool::prepare()` 每次启动执行 312 次 8192 点 FFT 推导确定性常量，外加启动即构造未使用的 `Discrete71Convolver` KEMAR 槽与 `WorkshopEngine` Lua 槽。改为确定性常量表（44.1/48/96/192 kHz 校验匹配）+ 按需懒初始化，冷启动开窗速度显著提升。
  2. **默认空载内存瘦身**：默认启动基线 `~35–45 MiB` 中，未开启的 `Discrete71Convolver`（`7.88 MiB`）与未进入的 `WorkshopEngine`（`6.3 MiB`）常驻占 ~14.2 MiB；加载 `.sofa` 时 `CustomSofa3OADecoder` 硬按 `128 parts` 预分配 ~37 MiB。全部改为按需懒分配 / 按实际 `roomParts` 分配。
  3. **创意工坊静音 60–90 FPS GPU 空转 Bug**：`gui_app.cpp:1174` 中 `if (isWorkshop) return true;` 导致停留在工坊页面且系统静音时仍锁死 60–90 FPS。增加音频活动 / 有效运动门控即可恢复静音低功耗待机。
  4. **EXE 体积与全量编译速度**：`SpatialStage.exe`（12.52 MB）中 Cinema + Concert Hall 两份未压缩块浮点 int16 资产（`cinema_room_asset.cpp` 8.45 MB + `concert_room_asset.cpp` 14.7 MB 源码文本，二进制 8.14 MB）占了大头。采用无损差分+字节平面拆分 + `zlib` 压缩为紧凑二进制资源，彻底消除 23.2 MB 生成文本源码编译，同时保证解压后的浮点房间脉冲与原版 **`0.000e+00` 逐样本完全一致**。

### 三、下一阶段技术方向优先级
1. **🥇 环绕声音质精准破局（4 个短板）**：
   - **(1) 真实开源实测多耳模（3OA MagLS + 14ch 离散）** 取代 `discrete_pinna.cpp` 里的 4-biquad 假耳模；
   - *(2) 修复 FP12 复协方差虚部盲区（古典/爵士/Live）* — 留待下一轮（不在本次 `1+4` 范围内，避免改变默认听歌波形）；
   - *(3) 瞬态/稳态分离 + 真 `.4` 顶置穹顶* — 留待下一轮；
   - **(4) 打通 `.sofa` 与内置真实耳模的物理影院/音乐厅（含距离滑块）+ 解除 WASAPI 桥接 `48 kHz` 硬编码**。
2. **🥈 头动追踪（克制版）**：仅接 OpenTrack UDP/OSC（利用已编译进 `obr.lib` 的 `obr::AmbisonicRotator`，且只旋直达球谐、晚尾不旋）；不做高延迟摄像头/无 API 的 Windows AirPods。
3. **🥉 系统级 APO**：强烈不建议直做 Equalizer APO 式纯端点 APO（会摧毁 2.0 DAC 跑原生 7.1 游戏与单应用语音隔离两大护城河）；远期路线应为短期 VST3/CLAP + 远期 WHQL 签名极简虚拟 WaveRT 驱动。

### 四、论文与文档评估
- `paper/spatialstage_fp12.tex` 核心 FP12 上混与表 3–7 全部指标仍 100% 比特有效，不重写；仅在发版前做 15 分钟极简勘误（Abstract 范围说明 + §7 第 2、3 条括号注明低延迟 WASAPI 桥接与 `.sofa` 3OA MagLS 已在主干落地）。
- 当前最急需更新的是停在 `v1.1.0` 的 `README.md` 与 `CMakeLists.txt` / `gui_app.cpp` 的版本号同步。

### 五、经用户批准的四步推进流程
> **Step 1 小重构与 4 个 Bug 修复**（过 `0.000e+00` 闸门）
> → **Step 2 第一优先 1+4**（真开源实测 3OA+14ch 多耳模 + `.sofa`/多耳模打通真物理影院/音乐厅 + 解除 `48 kHz` 桥接硬编码，过闸门）
> → **Step 3 低风险性能/代码收尾**（冷启动、空载 RAM、工坊静音 0 FPS、房间资产无损压缩、超长 UI 函数安全切片，过闸门）
> → **Step 4 更新 README / 版本号 / 论文极简勘误 + 全量测试、DX11 冒烟与 `a271a68` 黄金 WAV 比特校验**
> → **本地 `git commit`（严禁 `git push`）**

---

## 第二部分：Step 1–4 详细工程规划（待对抗性审查）

### Step 1：4 个真实 Bug 修复 + `SpatialEngine` 零开销去重 + `dsp_tests` 拆分

1. **Bug 1 修复（`src/app/config_store.cpp`）**：
   - 将 `if (migrated && persistMigration) { saveToPath(path, cfg); }` 下移到 `ensureStarterTenBand`、`clampListeningDistanceM`、`applySceneProfile`、`mirrorLiveHeadphoneToAllScenes` 与空 HP 校准清理之后（`cfg.launchAtLogin = isLaunchAtLoginEnabled();` 之前），避免迁移写盘落入半初始化状态。
   - 新增回归单测于 `tests/audio_bridge_tests.cpp`：模拟老版本 `v11/v15` 迁移加载并重新读盘，验证 `hp0..hp4` 完整一致且无空激活残留。
2. **Bug 2 修复（`src/dsp/spatial_engine.cpp`）**：
   - `computePublishedAlgoLatency(const SpatialParams& p)`：显式考虑 `useAdjustableRoom`（当 `outputTarget == Headphones && pinnaProfileId == 0 && !isNativeObrRoomPath(...)` 时，若 `adjustableRoom_` 已就绪则取其 `activeMetricsRt().peakDelaySamples`，否则回退 `obrPool_.measuredDirectPeakDelay()`；Step 2 接入自定义/内置 3OA 耳模后统一使用实际激活渲染器的 `peakDelaySamples`）。
   - `Workshop + useAdjustableRoom` 分支（`spatial_engine.cpp:1995`）：补齐雷达点击试听 `audCh` 注入（`audCh == 3` 直加 LFE 到 `wetL_/wetR_`，其余 `0..7` 投影至 3OA `shDir_` 或 `shAmb_` 并更新 `radar16`），与 OBR/Custom3OA 分支完全一致。
3. **Bug 3 修复（`src/app/gui_app.cpp:749–763`）**：
   - 在 `updateBlueGreenStateMachine()` 的延迟重分类切场景分支内，在 `++capsuleEpoch_;` 之后、`engine_.publishParams(config_.params);` 之前补上 `syncPinnaRoomIfNeeded(config_.params.roomProfile);`。
4. **Bug 4 修复（`src/audio/audio_control_worker.h/.cpp`）**：
   - 在 `AudioControlWorker` 记录 `wActiveVirtualCh_`、`wActivePhysicalCh_`、`wActivePhysicalSr_`（来自当前枚举到的 `AudioEndpointInfo`）。
   - 在 `workerRefreshEndpoints` 中将 `changed` 扩展为检测虚拟声卡通道数变化或物理输出通道数/采样率变化，触发干净重启 `transport_.start(...)`（配合防抖避免无效反复重启）。
   - 在 `tests/audio_bridge_tests.cpp` 补充 headless mock 测试验证 2.0 ↔ 7.1 通道热变更时触发重启。
5. **`SpatialEngine::processBlock` 内部零开销去重（`src/dsp/spatial_engine.h/.cpp`）**：
   - **严格原则**：绝不改变任何浮点求值顺序（保护 `0.000e+00` 0-ULP 一致性！）与 `bf8d320` 的 5-state `Win+Alt+V` 状态机。
   - 提取 4 个 `private` 内联/成员辅助函数：
     - `runDualBankEq(...)`：统一 `applyUnifiedEq` 与 `applyFlavorEq` 中完全相同的 100 行双组 10 ms 交叉渐变 + 零拷贝快速路径（仅通过极小回调/配置区分 `updateFromHpCalParams` vs `updateFromPeqSlots`）；
     - `injectRadarAudition3OA(int audCh, float* const* shDst, float* radar16)`：统一 5 处重复的 3OA 球谐试听注入；
     - `mixStereoLowBass(float gMid, float gSide, float* wetL, float* wetR, bool updateRadar, float* radar16)`：统一多处 `<80 Hz` 低音重组；
     - `publishBlockMetersAndLatency(...)`：统一 3 处重复的峰值/RMS/限幅/雷达/延迟原子写入。
6. **拆分 `tests/dsp_tests.cpp`（7,430 行）**：
   - 保留 `dsp_tests` 单一可执行目标，引入 `tests/dsp_test_common.h`（共享断言宏 `CHECK`、全局 `g_failures`、RT 堆分配计数器钩子、滤波器/测试信号辅助与 `--filter` 匹配器）。
   - 拆分为 5 个清晰 `.cpp`：
     1. `tests/dsp_tests_main.cpp`（入口、`--filter <substr>` 解析、汇总报告、基础 FP12 Tests 1–12）；
     2. `tests/dsp_tests_eq_hearing.cpp`（EQ / AutoEq / Pro-Q / PersonalHearing Tests 13–24）；
     3. `tests/dsp_tests_pinna_rooms.cpp`（Pinna / SOFA / 3OA MagLS / Cinema / Concert / AdjustableRoom Tests 25–30）；
     4. `tests/dsp_tests_workshop.cpp`（Spatial Workshop Lua / Play-B / Beat / ASMR 专项测试）；
     5. `tests/dsp_tests_bypass.cpp`（`bf8d320` 5-state 低延迟直通测试 + 新增 Step 1–3 回归测试）。

---

### Step 2：第一优先 1+4（真实开源实测多耳模 + 真物理影院/音乐厅打通 + 解除 48 kHz 桥接硬编码）

#### 2A. 真实开源实测多耳模（同时支持 3OA MagLS + 14ch 离散，彻底淘汰 4-biquad 假耳模）
- **经过许可证逐文件实证的 3 套真实声学实测开源 HRTF（零假耳模、零 CC-BY-SA、零非商业限制）**：
  - `PinnaProfileId::ObrDefault (0)`：**KU100 默认（OBR 3OA 原生 · 推荐）** — AOMedia OBR KU100（BSD-3 Clear），路径**完全不动，严格 `0.000e+00`**。
  - `PinnaProfileId::Kemar (1)`：**MIT KEMAR · 锐利定位** — 真实实测 `MIT_KEMAR_normal_pinna.sofa`（MIT Media Lab Gardner & Martin 1994，710 点全 3D，MIT 无限制开源许可）。
  - `PinnaProfileId::SadieII (2)`：**SADIE II H20 · 自然真人** — 真实实测 University of York SADIE II 真人受试者 `H20`（2,818 点全 3D，官方 **Apache License 2.0**）。
  - `PinnaProfileId::Sonicom (3)`（保留枚举值 `3` 保证 100% `config.ini` 兼容；UI 名称诚实更新，绝不挂羊头卖狗肉！）：**SADIE II D2 · 开阔头躯** — 真实实测 University of York SADIE II `D2`（KEMAR 头+躯干模型，8,802 点 48 kHz 全 3D，**Apache License 2.0**）或 `MIT_KEMAR_large_pinna.sofa`（实施前对比二者与 H20/Normal KEMAR 的 ITD/ILD/耳廓凹谷差异度，选差异最鲜明、听感互补度最高的一套并如实标注出处与协议）。
- **离线烘焙格式与极小体积（< 100 KB 覆盖全部 3 套双引擎！）**：
  - 编写一次性离线工具 `tools/bake_builtin_hrirs.cpp`（复用我们已验证的 `CustomSofa3OADecoder` 3OA MagLS 编译器 + `Discrete71Convolver` 7.1 提取器），为每套真实实测 `.sofa` 在 48 kHz 生成：
    1. 干声 **3OA MagLS 核**：`16 SH × 512 taps × 2 ears`（块浮点 int16，~32 KB/套，zlib 后 ~23 KB）；
    2. 干声 **14ch 离散 7.1 HRIR**：`14 ch × 256 taps`（块浮点 int16，~7 KB/套，zlib 后 ~5 KB）；
    3. 精确 BS.1770 能量与直达延迟元数据。
  - 全部 3 套打包进压缩资产 `builtin_pinna_assets`（总计 **< 90 KB**），支持非 48 kHz 时通过 `obr::Resampler` 按需重采样并应用精确 `48000 / targetSr` 增益补偿！
  - 运行时切换到任意内置实测耳模：
    - **2.0 `WideStage3OA` / `Spatial Workshop`**：直接走 **3OA MagLS 全景声**（告别此前“仅 7.1 / 2.0”的降级限制！）；
    - **原生 5.1/7.1 游戏 & `WideStage71OBR` / `VirtualStereo20`**：走 **14ch 真实实测离散 HRIR**（保留原生 7.1 零上混延迟优势 + 真实耳廓前后分离！）。
  - 完整记录 MIT Media Lab (1994) 与 University of York SADIE II (Apache-2.0) 署名于 `THIRD_PARTY_LICENSES.txt`。

#### 2B. 内置实测 3OA 耳模 & 用户导入 3D `.sofa` 全面打通真实物理影院 / 音乐厅（含距离滑块！）
- **核心声学设计（高保真、零数十 MB 矩阵膨胀、零 RT 分配）**：
  - 现状痛点：`CustomSofa3OADecoder::buildAndPublishSlot()` 遇到 `CinemaHall` / `ConcertHall` 时退化为 12 个硬编码早反射抽头 + 短合成天鹅绒尾（上限 0.68 s），且在 `spatial_engine.cpp` 里 `useCustom3OA` 走单级 512-FFT（最多 128 parts = 0.68 s），无法承载 1.71 秒音乐厅。
  - **新统一架构 — 让 `AdjustableRoom3OADecoder`（已验证的零延迟两级分区卷积 `B_head=256` + `B_tail=2048`）支持任意 3OA 干声耳模 `(dEarL[16], dEarR[16])`！**：
    - **当 `pinnaProfileId == ObrDefault (0)`**：**100% 沿用现有 KU100 `obrDirTimeL_/R_` + `cinema_asset` / `concert_asset` + `OBR Ambient/Reverberant`（默认听音室 `1.5m` 依旧走原生 `Obr3OAPool` -> `0.000e+00` 比特不变！）**。
    - **当使用任意内置实测 3OA 耳模（MIT KEMAR / SADIE II H20 / SADIE II D2）或用户导入 3D `.sofa`**：
      1. **直达声（0..512 samples）**：100% 使用目标耳模的干声 3OA MagLS `(dEarL, dEarR)`（保留 100% 个性化 ITD/ILD/耳廓凹谷/前后高度线索！）；
      2. **物理早反射（7..85 ms，Cinema 21.8×15.8×11.6 m / Concert 28.0×18.0×14.5 m）**：从 `scripts/bake_room_3oa.py` 的真实 Pyroomacoustics ISM 模拟中导出 **物理早反射表**（每房间 32–48 个主要真实墙面/顶棚/地面镜像反射：精确延迟、频带吸收、3D O(3) 镜像方向几何，每房间 < 4 KB），离线卷积目标耳模自己的 `(dEarL, dEarR)`，零 KU100 串色！
      3. **物理晚混响尾（85 ms .. 940 ms Cinema / 1707 ms Concert）**：复用已烘焙的真实 120 方向光线追踪 3OA 物理晚尾（`cinema_asset` / `concert_asset` `t >= 4096`，具备精确 Beranek/IMAX RT60(f)、Schroeder HPF 与 <0.15 IACC），施加 **目标耳模相对 KU100 的最小相位漫射场耳廓频谱传递滤波器**：
         $$W_{\text{DF}}(f) = \mathrm{clamp}\!\left(\sqrt{\frac{P_{\text{DF, Ear}}(f)}{P_{\text{DF, KU100}}(f)}},\; 0.5,\; 2.0\right)$$
         零额外资产体积，与全量 $T_{\text{room}} * d_{\text{Ear}}$ 的 RT60(f)/C80/EDT/漫射频谱误差极小（实施前用 Python 对 MIT KEMAR 跑定量对比验证！）；
      4. **统一管线支持**：
         - 支持 `ListeningRoom`（Ambient / Reverberant / Direct）、`CinemaHall`（0.8..6.5 m）、`ConcertHall`（0.8..10.0 m）全部真实物理声学 + 实时距离滑块 + `pinnaDecayPct` 尾长裁剪 + BS.1770 精确等响度锁 + `Workshop` 兼容！
         - 运行时完全复用两级分区卷积（零额外延迟、~1.5% 单核 CPU、0 RT 堆分配）！
      5. **干声 14ch 离散路径**（原生 5.1/7.1 游戏使用真实耳模或 2D `.sofa` 时）：同样支持将物理影院/音乐厅的真实早反射表 + 漫射尾接入 `Discrete71Convolver`（或原生 5.1/7.1 走 3OA 耳模 + `AdjustableRoom3OADecoder` 供电影/3A 大作选择，待对抗审查敲定最优路由！）。

#### 2C. 解除 `WasapiBridge` 48 kHz 硬编码（原生支持 44.1 / 48 / 96 / 192 kHz DAC）
- **当前问题**：`src/audio/wasapi_bridge.cpp:25` 硬编码 `constexpr int kInternalSampleRate = 48000;`，导致：
  - 44.1 kHz / 96 kHz / 192 kHz DAC 在 Shared 模式无法走 `IAudioClient3` 最小周期（被迫退回 `AUTOCONVERTPCM` + Windows SRC，增加延迟与二次重采样失真）；
  - Exclusive Mode 在仅支持 44.1/96/192 kHz 或系统设为非 48 kHz 的 DAC 上被 `classifyDeviceFormat48k` 拒载。
- **动态采样率协商设计**：
  1. 在 `WasapiBridge::start()` 中先探测物理 DAC 的当前 Mix Format 采样率 `physSr`（来自 `IAudioClient::GetMixFormat` 或 `AudioEndpointInfo::sampleRate`）：
     - 若 `physSr` 属于受支持的原生标准速率集合 `{44100, 48000, 88200, 96000, 176400, 192000}` 且 `obr::Resampler::AreSampleRatesSupported(48000, physSr)` 返回 `true`（注：需实测确认 `obr::Resampler` 支持列表，如 `{44100, 48000, 96000, 192000}`，不支持的奇异速率自动安全回退 `48000`！），则选定 `bridgeSampleRate_ = physSr`；否则回退 `48000`。
     - 注意 `48000 Hz` 是最常见情况，选到 `48000` 时全部参数与缓冲大小与原先 **100% 数值一致**！
  2. 统一按 `bridgeSampleRate_` 初始化：
     - `engine_.prepare(bridgeSampleRate_)`（仅当 `engine_.sampleRate() != bridgeSampleRate_` 时重准备，**且在 `captureThread_` / `renderThread_` 启动之前完成，严格避免并发竞争！**）；
     - 同步重建 `spscRing_`（容量按 `ceil(0.34s * sr)` 向上取 2 的幂，例如 48k→16384、96k→32768、192k→65536）与 `resampler_.prepare(bridgeSampleRate_, sinkCh, ...)`；
     - `makeExtensibleFormat(sr, ch, ...)`、`makeFloatFormat(sr, ch)`、`classifyDeviceFormat(wf, ..., sr, desiredCh)`、`tryOpenExclusiveOutput(..., sr, ...)`、`computeWatermarkPlan`、`computeLatencyBreakdown`、`PcmFormatPacker::prepare(sr, ...)` 全部改为参数化 `sr`；
     - Loopback Capture 端：若虚拟声卡 `sinkSr == bridgeSampleRate_`，省略 `AUTOCONVERTPCM` 走零 SRC 直通；若 `sinkSr != bridgeSampleRate_`（如 VB-Cable 在 48k 而物理 DAC 在 96k），自动启用 `AUTOCONVERTPCM | SRC_DEFAULT_QUALITY` 转至 `bridgeSampleRate_`，确保物理 DAC 零二次重采样、原生直通 `IAudioClient3` 与 Exclusive Mode！
     - **额外安全守卫**：`SpatialEngine` 重采样率（如 48k → 96k）后，自动保持活跃的内置耳模 / 自定义 `.sofa` / 房间状态重新编译同步，且在 `BridgeTelemetry` 新增 `activeSampleRate` 原子字段供设置/诊断面板显示。
  3. 补充单元与集成测试（`tests/audio_bridge_tests.cpp` + `tests/dsp_tests_bypass.cpp`）：覆盖 `44100 / 48000 / 96000 / 192000 Hz` 下 `KaiserDriftResampler`、`WatermarkPlan`、`computeLatencyBreakdown`、`PcmFormatPacker` 及 `SpatialEngine` 动态切采样率无崩溃、零 RT 分配、默认 OBR `0.000e+00` 旁路。

---

### Step 3：低风险性能与代码收尾

1. **冷启动提速（消除 `ShowWindow()` 前冗余探测）**：
   - **消除 `SpatialEngine::prepare()` 中的 1,136 次 OBR 解码 + 96×16k FFT**：`ref3OAEnergy[3]` 对给定 `sampleRate` 是纯确定性常量（来自固定编译进二进制的 OBR 3OA 滤波器）。改为：对标准采样率 `{44100, 48000, 96000, 192000}` 使用离线校验过的精确浮点常量表（附单测验证与现场实测误差 `< 1e-6`！），非标准采样率再回退动态计算（或懒计算仅在首次加载自定义 `.sofa` / 可调房间时触发）。
   - **消除 `Obr3OAPool::prepare()` 中的 312 次 8192 点 FFT**：同样对内置 KU100 `{44100, 48000, 96000, 192000}` 预烘焙精确 `RoomHrirCal`（`autoSideDeg`、`autoRearDeg`、`frontalLowFreqGain`、`frontalVocalGain`、`wDf[257]`、`binauralGram[16][16]`）以及 `measuredPeakDelay_` / `measuredLowFreqDelay_`，**附单测断言与原始动态计算逐位/ULP 精确匹配，且 `render_wav_bench` 黄金对比 `maxAbsDiff == 0.000e+00`！**（如 ULP 存在哪怕 `1e-7` 浮点尾差，则用精确十六进制浮点字面量或 `uint32_t` 位模式表保证严格 `0.000e+00` 比特一致！）
   - **延迟 `Workshop` 启动编译**：若启动时当前激活场景不是 `SceneSlot::Workshop`，仅做轻量化配置准备，不编译默认 Lua 预设脚本；首次切入创意工坊时再同步编译（< 2 ms）。
2. **默认空载内存瘦身**：
   - **`Discrete71Convolver` 懒分配（省 7.88 MiB）**：`prepare()` 仅保存 `sampleRate_` 与 `refBinauralEnergy_`，不分配 4 个 7×32 分区频域槽与 FDL 环；仅在首次切换非 `ObrDefault` 离散耳模或导入 WAV/2D SOFA 时按需分配。
   - **`WorkshopEngine` 懒分配（省 6.3 MiB）**：`prepare()` 仅记录采样率，不分配 6.3 MiB 延迟环、STFT 缓冲与 Lua 3-slot 池；仅在首次编译脚本或进入工坊时懒分配（`processBlock` 在未分配时直接零开销返回）。
   - **`CustomSofa3OADecoder` 动态按需分区分配（省 28–35 MiB）**：不再硬编码 `kMaxRoomParts = 128` 一次性给 4 个槽全部分配 37 MiB，改为仅在需要自定义 `.sofa` 房间时按实际 `roomParts` 分配（且物理影院/音乐厅已统一走 `AdjustableRoom3OADecoder` 的共享两级池，避免双份大内存重复占用！）。
3. **修复创意工坊静音 60–90 FPS GPU 空转 Bug（`src/app/gui_app.cpp:1174`）**：
   - 将 `if (isWorkshop) return true;` 改为检查音频活动（`outRmsDb > -68.0f` 或 `inRmsDb > -68.0f` 或 `radarEma` / `peakEma` 衰减中或用户正在拖拽/悬停音球），静音静止时自动落回低频/0-FPS 休眠，恢复播放或交互时瞬时满帧流畅。
4. **Cinema + Concert Hall（及新内置实测耳模）资产无损压缩**：
   - 将 `cinema_room_asset.cpp`（8.45 MB 源码）与 `concert_room_asset.cpp`（14.7 MB 源码）改为 **无损 int16 时间差分 + 字节平面拆分 + zlib(level=9)** 紧凑二进制资产（`assets/cinema_room.zbin`、`assets/concert_room.zbin`、`assets/builtin_hrirs.zbin`），保留 `spatial_dsp` **纯 C++20 零 `windows.h` 依赖**：
     - 通过统一纯 C++ 静态二进制嵌入（或跨平台 `.rc` + 启动注册 + 单测回退加载？——此方案在对抗审查中重点对比 `RCDATA` vs 紧凑压缩 `uint64_t[]` `.cpp` 对编译速度、EXE 体积与跨平台纯洁性的权衡！）。
   - 严格单测断言：解压后的 `unpackCinemaRoomOnly48k` 与 `unpackConcertRoomOnly48k` 与当前版本**逐样本 `0.000e+00` 完全一致**！
5. **超长 UI 函数安全切片（不改状态机、不重做布局）**：
   - 在 `src/app/gui_eq_proq.cpp`（2,281 行）与 `src/app/gui_soundstage_pages.cpp`（2,037 行）中，仅将超长渲染函数（> 300 行）拆分为同类私有渲染子函数（例如曲线画布、节点交互、快捷预设栏、游戏提示条、声场房间卡片等），零功能/视觉改动，并通过双分辨率 DX11 冒烟截图验证一致。

---

### Step 4：文档、版本号、论文极简勘误与最终真音频验证

1. **统一版本号**：
   - `CMakeLists.txt` `project(SpatialStage VERSION ...)` 与 `src/app/gui_app.cpp` 兜底版本号统一升级并对齐为 `1.8.0`（或与当前发布节奏一致的 `1.8.0`，并在单测/烟测中核对窗口版本显示）。
2. **全面重写更新 `README.md`**：
   - 覆盖当前全部正式特性：FP12 3OA/7.1 上混引擎、物理 IMAX 影院与 Beranek 音乐厅 + 距离滑块、真实开源实测多耳模（KU100 / MIT KEMAR / SADIE II H20 / SADIE II D2）+ `.sofa` 3OA MagLS 全景声与物理大厅融合、AutoEq 8,800+ 耳机离线库与 Pro-Q 16 段参量均衡、个人双耳 6 频段听力校准向导、创意工坊 14 项官方 Lua 空间玩法与 2.5D 雷达、低延迟 WASAPI 多采样率/独占桥接、5-state `Win+Alt+V` 低延迟直通、单应用路由与崩溃看门狗。
   - 修正 `README.md` 中过时的 9 音杂音数字，与论文表 4 严格一致。
   - 同步更新 `THIRD_PARTY_LICENSES.txt`（补齐 MIT Media Lab KEMAR 与 University of York SADIE II Apache 2.0 署名）。
3. **论文 `paper/spatialstage_fp12.tex` 极简勘误（15 分钟范围）**：
   - 在 Abstract 补一句范围说明：明确本文评估的是在后续版本中保持 `0.000e+00` 比特精确不变的 FP12 上混核心。
   - 在 §7 Limitations 第 2 条与第 3 条补括号现状说明：指出低延迟 WASAPI 桥接（~20–31 ms + 独占模式）与原生 `.sofa` 3OA MagLS + 实测多耳模已在后续主干落地。
   - 若本机无 `pdflatex`/`xelatex`（已核实本机未安装 LaTeX 编译器），明确在报告中注明仅更新 `.tex` 源码未重编 PDF。
4. **最终四重硬门禁验收**：
   - `build/dsp_tests.exe`：全量 PASS（含 `0 RT 堆分配`、`0.000e+00` OBR 默认旁路一致性、44.1/48/96/192 kHz 校验、真实耳模 3OA+14ch 校验、物理大厅校验、5-state 旁路校验）；
   - `build/audio_bridge_tests.exe`：全量 PASS（`failures=0`）；
   - `build/render_wav_bench.exe` 重新渲染 `scratch/golden_input_48k.wav`，与提交前 `scratch/golden_a271a68/` 全部 5 份默认 OBR WAV 逐样本比对，证明 **`maxAbsDiff == 0.000000e+00`（SHA256 逐字节一致）**；
   - `build/SpatialStage.exe --smoke-test` 双分辨率（默认 + `--min-size`）全页面/全场景冒烟退出码 `0` 且无布局溢出/崩溃；
   - 清理仓库内无多余临时文件，执行干净的本地 `git commit`，**严禁 `git push`！**

---

## 第二部分（终稿补充）：3 子代理对抗性审查定稿修正

三路对抗性红队（DSP/声学、WASAPI/并发、构建/内存/UI）共抓出 **12 处 `[FATAL]` 与 16 处 `[MAJOR]` 隐患**，现全部纳入终稿执行约束：

1. **Step 1 修正**：
   - `Bug #1`（`config_store.cpp`）：迁移 `saveToPath` 下移至全部 sanitizer 与 `mirrorLiveHeadphoneToAllScenes` 之后，且**严格位于 `cfg.launchAtLogin = isLaunchAtLoginEnabled()` 之前**；同时在 `v15` 迁移中同步升级已加载的 `sceneHeadphones[0..4]` 未改动 `0.65f` 槽。
   - `Bug #2`（`spatial_engine.cpp`）：在 `AdjustableRoom3OADecoder` 发布原子 `publishedPeakDelaySamples_` 供 UI 线程无竞争读取；用显式 `bool audConsumed = false;` 取代脆弱的多重否定条件，补齐 `Workshop + AdjustableRoom`（含 `Direct`）与 `EaryRef + AdjustableRoom` 雷达试听注入。
   - `Bug #3`（`gui_app.cpp`）：`updateBlueGreenStateMachine()` 延迟重分类与 `smokeForceGreenMode()` 均补齐 `syncPinnaRoomIfNeeded()`。
   - `Bug #4`（`audio_device.cpp` + `audio_control_worker.h/.cpp` + `wasapi_bridge.cpp`）：修复 `HotplugClient::OnPropertyValueChanged` 空实现，严格白名单过滤 4 个格式/音箱属性键发出 `eventType=3`；Worker 端仅响应活跃/首选设备并加 200 ms 合并防抖，记录**枚举态** `wActiveVirtualCh_/wActivePhysicalCh_/wActivePhysicalSr_`（不与 `telemetry_` 回退值对比，杜绝死循环），保留未变 `(id, ch)` 的回环探针缓存避免实时播音插入 440 Hz 探测音，统一 `normalizeCaptureChannels()` 避免 4ch 步长错配，并在 `WasapiBridge` 增加防截断通道/采样率失配回调通知。
   - `processBlock` 去重：抽出 `runDualBankEq`、`injectRadarAudition3OA`、块常量版 `mixStereoLowBass`（`WideStage3OA` 平滑+5 扇区 MVDR 保持原表达式 0-ULP 不变）、参数化 `publishBlockMetersAndLatency`；并将 `kHtDryDelayMax` 提升至 `16384`（消除 192 kHz 家庭影院高解析干声截断）。
   - `dsp_tests` 拆分：`tests/dsp_test_common.h` 中 `g_forbidRtAlloc` / `g_rtAllocCount` / `g_failures` 必须声明为 **`extern`** 且仅在 `dsp_tests_main.cpp` 定义一次，同时覆写 `operator new[]` 与 C++17 对齐 `operator new(size_t, std::align_val_t)`，增加 RAII `ScopedForbidRtAlloc`；`--filter` 匹配 0 项时返回非零退出码。
2. **Step 2 修正**：
   - **2A 真实实测多耳模**：MIT KEMAR Normal（MIT Media Lab 1994 署名声明）+ SADIE II H20 真人（Apache-2.0）+ SADIE II D2 头躯模型（Apache-2.0，枚举值保留 `3` 兼容 `config.ini`，UI 标签精简为 `"MIT KEMAR"` / `"SADIE H20"` / `"SADIE D2"` 以严丝合缝适配 `1020×670` 的 `120 dp` 按钮宽）。干声 3OA MagLS 核烘焙为 `256 taps @ 48 kHz`（与 OBR Direct 等长，彻底避免 192 kHz 截断且体积减半），与 14ch 离散干声一起以纯 C++ zlib 块内嵌（< 90 KB，编译 < 50 ms）。同步修复 `loadCustomWavFromMemory` 缺失的 `wavSr/sampleRate_` 增益补偿与按时长判断干湿声（`<= 11 ms`）。
   - **2B 物理影院/音乐厅统一双级耦合（消除 RT UAF 与 85 ms 接缝断裂）**：
     - 将 `directSpecL/R` 移入 `KernelSlot` 归槽所有（`kMaxDirectParts = 8`）；将 `tailSpecL/R` 改为 **4 槽不可变 `TailBank` 池 + 单调 `tailBankId`**（无任何 `owned` 槽引用才回收，`adoptPendingSlotRt` 对比 `tailBankId` 自动走无咔哒 `altTail` 双尾预热）；`KernelSlot`/`BuildRequest` 持有完整 `SlotSpecKey { earId, earEpoch, room, profile, distCm, decayPctQ, earlyRefOn }` 供 `bf8d320` 休眠唤醒精确校验。
     - 声学组装**完全与 4096-sample 分区边界解耦**：先在 48 kHz 组装连续全长物理房间 IR（直达声 = 纯目标耳模；房间早反射 = 真实鞋盒 1+2 阶物理镜像卷积目标耳模；连续物理晚尾 = 完整物理房间 IR 经连续最小相位 `W_DF(f)` 漫射耳廓均衡，两者在物理混合时间平滑余弦交叉过渡，ListeningRoom 精确对齐 `dEarPeak - obrDirectPeak`），再施加 `pinnaDecayPct` 频变尾长裁剪，最后重采样至 `targetSr`（补 `+256` 零填充！）再切分 Stage 1 `[0..4095]` + Stage 2 `[4096..end]`！
     - 统一路由表：`ObrDefault` 完全不变（默认听音室 `1.5m` `0.000e+00`）；3OA 实测耳模与 3D `.sofa` 在 `WideStage3OA`/`Workshop`（含 `Direct`）全走 `AdjustableRoom3OADecoder`（全房间统一锁定 `obrRefAmbEnergy_`，`effRIdx=Ambient` 消除响度跳变），在 `Native 5.1/7.1`/`71OBR`/`VirtualStereo20` 下 `Direct` 走 14ch 离散实测 HRIR、湿声/影院/音乐厅走 3OA 编码 → `AdjustableRoom3OADecoder`。全项目 5 个 UI 文件统一改用 `isPinna3OACapable(PinnaProfileId)`。
   - **2C 多采样率桥接（零 MTA↔STA 并发竞争 + 192 kHz 全参数缩放）**：
     - 采用 **STA 独占切采样率握手**：`WasapiBridge::start()` 绝不在 MTA 线程调 `engine_.prepare()`；Worker 检测到目标物理采样率 `targetSr ∈ {44100, 48000, 88200, 96000, 176400, 192000}`（其余安全回退 `48000`）与 `engine_.sampleRate()` 不一致时，先停桥并发布 `pendingEngineSampleRate`，由 STA `SpatialStageApp::tickPeriodic()` 在桥已停止状态下串行执行 `reprepareEngineForSampleRate(targetSr)`（含重加载 `.sofa`/WAV、重编内置耳模与房间、重算 AutoEq、重发参数），完成后确认放行 Worker 启桥（`config.ini` 持久化 `lastPhysicalSampleRate` 消除冷启动二次准备）。
     - 全面按 `sr / 48000.0` 缩放 `stageBuf`（堆分配 4096/8192/16384）、`spscRing_`、`resampler_`、`computeWatermarkPlan`、`computeSharedRenderTargetPad`、`computeLatencyBreakdown`、`DominantPacketTracker`、`DeferredAutoBackoff`、`SlowerThanShared` 容差及 `initEstCapP`/`recentCapFrames` 限幅（在 `48000 Hz` 下保持精确整数一致！）。同步修复 UI 4 处硬编码 `48000` 显示。
3. **Step 3 修正**：
   - 冷启动常量表覆盖全部 6 档标准采样率 `{44100, 48000, 88200, 96000, 176400, 192000}` 并以精确 IEEE-754 `uint32_t` 位模式存储（`std::bit_cast<float>`），单测断言与动态计算 **0-ULP 一致**；非表内速率（如 `22050`）自动回退动态计算。
   - `Discrete71Convolver` 与 `WorkshopEngine` 懒分配均采用**单一堆 `RtPool/WorkshopRtState` + `std::atomic<bool> rtReady_` release/acquire 屏障**（零 RT 竞态；未就绪时显式清零输出缓冲）。**直接退役 `CustomSofa3OADecoder` 的重复 4 槽 37 MiB 房间卷积器**（仅保留无状态 `.sofa → Dry 3OA MagLS` 编译器，一次净省 37 MiB！）。
   - 工坊静音 0-FPS 门控严禁使用 `hoveredOrb`；改用音频活动（`inRmsDb/outRmsDb > -68 dB` 或能量 EMA）+ `draggingOrb >= 0` + 编辑后 `0.20 s` `postEditSyncSec` 窗口；编译脚本时预填静态初始遥测快照，且从静音唤醒时清除陈旧 `orbHistory` 尾迹。
   - 房间资产压缩使用无符号 `uint16_t` 模差分 + 字节平面拆分 + `zlib(level=9)`（实测无损压缩 8.14→6.80 MB，彻底消灭 23.82 MB 源码编译）；`spatial_dsp` 保持纯 C++20 零 `windows.h`（通过 `spatial::assets::registerBlob` + `zlib_inflate_static` 流式 `inflate` + 纯 C++ 文件回退），Win32 端使用单 `.rc` `#include` 策略（`assets/spatialstage_full.rc` 与 `assets/dsp_rooms_only.rc`，杜绝 `LNK1241`）+ DLL 安全的 `GetModuleHandleExW(FROM_ADDRESS)` 启动注册。
   - UI 切片用栈上 POD `RenderCtx` 传递上下文，绝不跨函数拆分 ImGui `Begin*/End*` 或 `Push*/Pop*` 配对。
4. **Step 4 修正**：
   - 同步更新 `README.md` 全部 3 处过时 9 音表格数字与论文表 4 严格对齐，同步更新采样率与测试数量描述；论文仅在 Abstract 与 §7 第 2/3 条做极简勘误，保留正文 `\texttt{v1.1.0}` 历史锚点不变。

---

## 第三部分：执行进度账本（持久状态）

| 阶段 | 状态 | 验证门禁摘要 |
|---|---|---|
| Step 0 · 基线快照 & 对抗审查定稿 | `DONE` | `HEAD=a271a68` clean；黄金 WAV 已存；3 路红队审查 12 FATAL / 16 MAJOR 全部闭环定稿 |
| Step 1 · Bug 修复 + 去重 + 拆测试 | `DONE` | 4 个 Bug 全修；`spatial_engine.cpp` 净减 156 行；`dsp_tests` 拆 5 TU + `--filter`；32/32 DSP + 全量 Bridge + 6/6 黄金 WAV SHA256 `0.000e+00` 通过 |
| Step 2 · 真多耳模 + SOFA 大厅 + 多采样率 | `DONE` | 内嵌 DF-EQ 实测 MIT KEMAR + SADIE H20 + SADIE D2 (77.2 KB zlib)；全部 3OA 耳模 & 3D `.sofa` 统一接入物理影院/音乐厅（省 37 MiB）；44.1–192 kHz 桥接自适应 + STA 采样率握手；34/34 DSP + 全量 Bridge + 6/6 黄金 WAV `0.000e+00` + 双尺寸 DX11 冒烟全过 |
| Step 3 · 冷启动 + RAM + 0 FPS + 资产压缩 | `DONE` | 6 档标准采样率 0-ULP OBR 常量表（冷启动 `prepare(48k)` 降至 `2.0 ms`，`memcmp==0`）；`Discrete71Convolver` + `WorkshopEngine` 无锁懒分配（空载省 ~14.2 MiB）+ 延迟编译工坊脚本；静音工坊 0-FPS 休眠门控；无损差分+zlib 压缩房间资产入 Win32 RCDATA（删 23.82 MB 源码文本，`SpatialStage.exe` 瘦身 `1.17 MiB` 至 `11.43 MiB`）；UI 安全函数切片；35/35 DSP + 全量 Bridge + 6/6 黄金 WAV SHA256 `0.000e+00` + 5/5 DX11 冒烟全过 |
| Step 4 · README + 版本 + 论文勘误 + 终验 | `DONE` | 版本号统一 `1.8.0`；重写 `README.md` 并对齐论文表 3/表 6/图 3 全部基准数据；补齐 MIT KEMAR + SADIE II (Apache-2.0) 协议署名；完成 `paper/spatialstage_fp12.tex` Abstract & §7 极简勘误并经 WSL TeX Live 2025 重编 `paper/spatialstage_fp12.pdf`（保持 10 页零溢出零警告）；终验 35/35 DSP + 全量 Bridge + 6/6 黄金 WAV SHA256 `0.000e+00` + 7/7 DX11 冒烟全过；本地已提交未推送远程 |

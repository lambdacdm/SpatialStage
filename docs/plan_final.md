# SpatialStage — 加固版最终架构与实施规划 (Plan v2 / Final)

> **修订依据**：本规划已逐条吸收 4 个独立对抗性红队子代理（DSP 声学数学、Windows 音频底层、C++20 实时系统/OBR/合规、产品 UX 与范围控制）的全部 `[FATAL]` 与 `[MAJOR]` 审计结论，替换并作废 `plan_v1.md`。

---

## 0. 红队审计致命漏洞闭环清单（Plan v1 → Plan v2 核心变更）

| 来源与编号 | Plan v1 原缺陷 | Plan v2 最终加固方案 |
|---|---|---|
| **DSP [FATAL #1]** | `D(k)` 漏分子且除瞬时 `\|L+R\|` 产生 180° 爆音；几何平均 `d(k)` 砍掉 73%（`-5.7 dB`）带混响偏置乐器；`p(k)` 坍缩 | 改用**正交线性 2×2 PCA / Wiener 分解**：$r_+=\max(0,\text{Re}(\bar{P}_{LR}))$，$\text{disc}=\sqrt{\Delta^2+4r_+^2}$，$d=2\lambda_2/T$，$p_{\text{dir}}=\Delta/\text{disc}$，$u=\frac{2}{\pi}\arcsin(p_{\text{dir}})$，$D=\alpha_D s_\parallel$，$\mathbf{A}=\mathbf{x}_\perp+\alpha_{A\parallel}s_\parallel\mathbf{g}$；严格满足逐帧 Parseval 守恒（误差 $<10^{-14}$），零除零奇点 |
| **DSP [FATAL #2]** | 12 顶点正二十面体仅 5-design（3OA ACN 10 为死零 `0.000`）；2→12 丝绒噪声造成 `25.8 dB` 梳状滤波 | 改用**直出 16-SH 因果全通去相关**：`W,Y` 用 Olli Niemitalo 4 阶 90° Hilbert 全通对（同相/反相均 `±0.05 dB` 平直、保留左右半球偏向），ACN `2..15` 用互异质数延迟 3 级 Schroeder 全通链乘 $1/\sqrt{2n+1}$（`0.000 dB` 纹波、4.6 ms 瞬态展宽、秩 16 精确各向同性、`4×` 更省 CPU） |
| **DSP [FATAL #3]** | `LR4 100 Hz` 裸延迟相加 OBR `104` 峰导致 100 Hz 相位抵消（`-3~-6 dB`）、Mode 间 `+2.5 dB` 低频架与立体声撕裂 | `LR4` 仅置于立体声上混耳机路径内；**`LR4_LP` 仅做精确 STFT 延迟后注入 OBR `Group 1 (3OA Direct)`**（`3OA Direct` 无 140 Hz 高通且与 `3OA Ambient` 精确 `0.0°` 同相），零相位陷波、零电平阶跃 |
| **DSP [MAJOR #4–7]** | `N=512` 3-bin 平滑展宽 `281 Hz`；`Group 2 (Mono Direct)` 导致 `+3 dB` 跳变与 3.1 kHz 梳状；Leveler 放 EQ/OBR 前失效；纯粉红噪声校准高估高频 `2.4×`；`rearAirDb` 叠 HD 490 Pro `7.3 kHz` 峰过亮 | 1) 音乐默认 `N=1024, hop=256`，视频低延迟用**非对称 STFT (`N_ana=1024, M_syn=256, hop=128`, 仅 `2.67 ms` 延迟 + `54 Hz` 分辨率!)** + ERB 自适应频域平滑（`<500 Hz` 不跨 bin）；2) 删除 `Group 2`，将人声直通按幅值互补合入 `Group 1 (3OA Direct)` 同方位 $\phi(k)$，漫射按 `diffuseAmbientSend`（默认 40% Ambient / 60% Direct）混合防干流行头中效应；3) **Leveler 移至 Spatializer/Bypass 之后**并用**前置干声侧链门限**防抽吸混响尾音，Bypass 做严格延迟对齐；4) 改用多曲风音乐谱标定，限 `rearAirDb ≤ +1.5 dB` (`>4.5 kHz` 仅作用于 $|\phi|>105^\circ$ 直达声) |
| **Win [F1–F6, M1–M5]** | `VBMatrix`/`Voicemeeter` 不开界面可能停钟；Loopback 静音停摆；8 ms 缓冲小于 10 ms 包必欠载；`SetPersistedDefaultAudioEndpoint` 缺 `\\?\SWD#MMDEVAPI#...` 格式；崩溃滤镜调 COM 死锁且死 PID 不可还原；3 s 切 7.1 抖动；后置路由锁死游戏 2.0；`SHQueryUserNotificationState` 漏无边框且误伤 B 站 | 1) Phase 0 实测虚拟端点无头时钟，优先推荐独立 `VB-Cable`；2) 虚拟端开**静默渲染保活客户端**防 Loopback 停摆，并测 `IAudioClient3` 压低周期；3) **3 线程合并为 2 线程**（DSP 内联进事件驱动渲染线程）+ 物理端 `IAudioClient3` 低周期 + `AUTOCONVERTPCM` 统一 48 kHz + `AUDCLNT_STREAMOPTIONS_RAW` 绕过 SMSL 上的 EAPO；4) 完整实现 Win11 IID `{ab3d4648-...}` 路径与 `eConsole+eMultimedia` 双角色；5) 独立极简**进程外看门狗 `spatial_watchdog.exe`** + 断电注册表定向清理；6) 游戏走**启动前持久化游戏档案** + 零 `OpenProcess` 识别 + ≥20 s 粘性防抖；7) OSD 淡出后严格 `SW_HIDE`（不毁 MPO/VRR），独占全屏时抑制视觉窗 |
| **Sys [FATAL 1–8]** | `ObrImpl` 切模式持锁+堆分配；`AmbisonicRotator` 每块堆分配；`PartitionedFftFilter::Clear()` 擦毁 HRIR 核；4 点 Hermite 混叠+±8.6 cent 音高抖动；`obr/CMakeLists.txt` 污染 MSVC 并多塞 2.47 MB 死滤镜；`EaryClassic` 版权风险 | 1) **共享 3 档 3OA 解码池**（`Direct / Ambient / Reverberant` 共 ~7.5 MiB，切模式/房间零锁零分配）；2) 2-IFFT 共享 FDL 优化**只改 `AmbisonicBinauralDecoder`**（不动 `PartitionedFftFilter`），加 `ClearSignalState()` 保留核；3) 16-tap Kaiser 多相 Sinc 重采样 + `0.5 Hz` 低通滤波水位误差 + 临界阻尼 PI (`<0.005%` 音高误差) + `double` 相位 + 3 态防积分饱和 FSM；4) 自写 `cmake/obr.cmake` + `-DOBR_EMBED_3OA_ONLY` + `-DEIGEN_MPL2_ONLY` + `Dear ImGui >= 1.92` 动态 CJK 字库 + `ImDrawList` 矢量图标 + FTZ/DAZ + 三重缓冲无锁参数；5) `EaryClassic` 放 `#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH` 本地对照开关 |
| **UX [FATAL 1–6]** | v1 20 个子系统贪大求全；Phase 1 仅靠合成信号无真音乐试听门禁；缺自环/回声/热键冲突防护；主界面 35+ 控件过密 | 1) **Phase 1 增设 `render_wav_bench.exe` 真音乐离线盲听验货门禁**；2) Phase 2 Day-1 内置全套安全护栏（自环禁用、反馈熔断、虚拟端 100% 音量校验、Dolby/EAPO/VB-Matrix/`Win+Alt+V` 冲突提醒、3 节点音频体检条）；3) 精简主界面至 **≤10 控件**（EQ/Leveler 默认关闭折叠），高级抽屉精简至 **≤8 正交旋钮**；4) 家庭影院 5.1/7.1 后端留清 `IBackendRenderer` 接口并置于 Phase 4（2ch DAC 上自动灰显禁用），头追移至 v1.1 |

---

## 1. 最终系统架构（2 实时线程 + 1 进程外看门狗）

```
Spotify / 预绑定 7.1 游戏 ──(IAudioPolicyConfigFactory: eConsole+eMultimedia)──▶ [Virtual 7.1 Sink, 48 kHz]
Discord / WeChat (Excluded) ──▶ [SMSL USB AUDIO 直出]                            ▲                    │
                                                                    Silent Keepalive Render     WASAPI Loopback
                                                                    (IAudioClient3 nudge)       (8ch 48k float)
                                                                                 │                    ▼
┌────────────────────────────────────────────────────────────────────────────────┴───────────────────────────────┐
│                                       SpatialStage.exe (C++20 / Single EXE ~3 MB)                              │
│  [Capture Thread (MMCSS Pro Audio)]                                                                            │
│     └── Loopback 8ch float (AUTOCONVERTPCM 48k) ──▶ Lock-Free SPSC Ring (whole 8ch frames, dynamic watermark)  │
│                                                                                                     │          │
│  [Render Thread (MMCSS Pro Audio, Event-Driven IAudioClient3 minPeriod, FTZ/DAZ ON, 0 Heap Alloc)]  ▼          │
│     1. 16-Tap Kaiser Polyphase Sinc Drift Resampler (0.5Hz LPF + PI fn=0.07Hz, ±500ppm, 3-state FSM)           │
│     2. Sticky 2.0 / 5.1 / 7.1 Input Format Detector (-65 dBFS / 150ms in, >=20s out; Game-session latched)     │
│     3. 10-Band EQ / AutoEq PEQ (TPT SVF, default OFF, Auto-Preamp)                                             │
│     4. [Spatializer Path (WideStage3OA / VirtualStereo20 / Native 7.1 / Internal EaryRef)                      │
│          ├── Stereo Upmix: LR4 100Hz (LP -> 3OA Direct; HP -> Asymmetric/1024 STFT -> Linear PCA/Wiener        │
│          │     -> Continuous 3OA Direct + 16-SH All-Pass Diffuse -> OBR 3-Profile Shared 3OA Pool)             │
│          └── Native 5.1/7.1: Direct IAMF Remap (bypass STFT!) -> OBR 3-Profile Shared 3OA Pool                 │
│         || Delay-Matched Dry Bypass Path (10ms clickless crossfade, static calibrated kModeGainTrimDb)]        │
│     5. Volume Leveler (Dolby-style BS.1770 dual-env + Pre-OBR Dry Sidechain Gate, default OFF)                 │
│     6. Hidden 2ms Lookahead 4x True-Peak Safety Limiter (-1.0 dBTP) + 50ms Feedback Circuit-Breaker            │
│     ──▶ IAudioClient3 Render (RAW mode, 48k AUTOCONVERTPCM) ──▶ [Physical Output: SMSL USB AUDIO / 5.1-7.1]    │
│                                                                                                                │
│  [UI Thread (Win32 + D3D11 + ImGui >= 1.92 Dynamic CJK + DirectComposition Layered HDR OSD)]                   │
│     ├── Wait-Free Triple-Buffer Params ──▶ Render Thread    ◀── Atomic Meters (Peak/LUFS/360° Radar)           │
│     ├── Audio Pre-Flight Doctor + Session/Game Sentinel (zero-OpenProcess + GameConfigStore)                   │
│     └── WM_POWERBROADCAST Sleep/Resume Recovery + RegisterHotKey(Win+Alt+V, conflict-checked)                  │
└──────────────────────────────────────────────┬─────────────────────────────────────────────────────────────────┘
                                               │ Shared Memory (PID, CreationTime) + Parent Handle
                                               ▼
                                 [spatial_watchdog.exe (<200 KB)]
                                 (0% CPU sleep; instant COM route restore on ANY crash/TaskMgr kill!)
```

---

## 2. 关键数学与工程规格

### 2.1 `WideStage3OA` 核心数学（Phase 1 客观测试强制验证）
1. **STFT 前端（复用 OBR 的 AVX2 PFFFT）**：
   - **均衡音乐档（默认）**：`N = 1024, hop = 256`（`46.9 Hz/bin`，`768` 采样 = `16.0 ms` 算法延迟，sqrt-Hann 4× 重叠）。
   - **极速视频档**：**非对称低延迟 STFT**（`N_ana = 1024, M_syn = 256, hop = 128`，分析带宽 `54.2 Hz` 匹配 1024 点，算法延迟仅 **`128` 采样 = `2.67 ms`**！）。
   - **ERB 自适应频域平滑**：`<500 Hz` 不跨 bin；`500–2000 Hz` 用 `[0.15, 0.70, 0.15]`；`>2 kHz` 用 5-bin 轻平滑。
2. **正交线性 2×2 PCA / Wiener 分解**：
   - 一阶非对称平滑协方差 $(\bar{P}_{LL}, \bar{P}_{RR}, \bar{P}_{LR})$（启动 8 ms / 释放 35 ms）；
   - $r_+ = \max(0, \text{Re}(\bar{P}_{LR}))$，$T = \bar{P}_{LL}+\bar{P}_{RR}$，$\Delta = \bar{P}_{LL}-\bar{P}_{RR}$，$\text{disc} = \sqrt{\Delta^2 + 4r_+^2}$，$\lambda_1 = \frac{1}{2}(T+\text{disc})$，$\lambda_2 = \frac{1}{2}(T-\text{disc})$；
   - $d = \frac{2\lambda_2}{T+\epsilon}$，$p_{\text{dir}} = \frac{\Delta}{\text{disc}+10^{-6}T+\epsilon}$，$u = \frac{2}{\pi}\arcsin(\text{clamp}(p_{\text{dir}}, -1, 1))$；
   - $\phi(k) = \operatorname{sign}(u) \cdot |u|^\gamma \cdot \theta_{\max}$（$\theta_{\max} \in [30^\circ, 135^\circ]$，默认 `90°`）；
   - 单位匹配向量 $g_L = \sqrt{\frac{1}{2}(1 + \frac{\Delta}{\text{disc}+\epsilon})}$，$g_R = \sqrt{\frac{1}{2}(1 - \frac{\Delta}{\text{disc}+\epsilon})}$；
   - $s_\parallel = g_L L + g_R R$，$\mathbf{x}_\perp = [L - g_L s_\parallel,\; R - g_R s_\parallel]^T$，$\alpha_D = \sqrt{\frac{\text{disc}}{\lambda_1+\epsilon}}$，$\alpha_{A\parallel} = \sqrt{1 - \alpha_D^2}$；
   - $D(k) = \alpha_D s_\parallel$，$\mathbf{A}(k) = \mathbf{x}_\perp + (\alpha_{A\parallel} s_\parallel)\mathbf{g}$（严格满足 $|D|^2+|A_L|^2+|A_R|^2 \equiv |L|^2+|R|^2$）。
3. **直达 + 中置清晰度 + 漫射混合送入 2 组 OBR 3OA**：
   - `direct3OA[16]`：在 STFT 内按 ACN/SN3D $Y_n^m(\phi(k), 0)$ 直接合成；中置清晰度窗口 $c(u) = c_0 \cos^2(\frac{\pi}{2}\min(1, |u|/0.25))$ 按**幅值互补**将 $c(u) D(k)$ 送 `Group 1 (3OA Direct)`、$(1-c(u)) D(k)$ 送 `Group 0 (3OA Ambient)`（同方位 $\phi(k)$，零 `+3 dB` 跳变、零梳状滤波！）。
   - `rearAirDb`：默认 `0 dB`，上限 `+1.5 dB`，高架 `>= 4.5 kHz`，仅作用于 $|\phi| > 105^\circ$ 的直达 bin（绝不叠进混响尾音）。
   - `diffuse3OA[16]`：2 路 iSTFT 得时域 $A_L, A_R$ → `(W, Y)` 经 Olli Niemitalo 4 阶 90° Hilbert 全通对，ACN `2..15` 经 14 条互异质数延迟 3 级 Schroeder 全通链并乘 $\frac{1}{\sqrt{2n+1}}$（秩 16 精确各向同性、`0.000 dB` 纹波）；按 `diffuseAmbientSend`（默认 40% 能量进 `3OA Ambient`、60% 进 `3OA Direct`，古典预设降至 20% Ambient）混合，兼顾干流行外化感与防双重混响。
   - **LR4 100 Hz 超低音**：仅延迟 STFT 精确延迟后将 `(LP_L+LP_R)/sqrt(2)` 注入 `Group 1 (3OA Direct)` 的 `W (ACN 0)`（零 100 Hz 相位陷波！Phase 1 实测确认 KU100 `3OA Direct` 在 20–100 Hz 的频响滚降，若 `<40 Hz` 有显著滚降再补极轻低频架）。

### 2.2 真实延迟预期（透明基准，Phase 0 实测确认）
- **若虚拟通道支持 `IAudioClient3` 静默保活低周期（≤5.33 ms）**：
  - 极速视频档（非对称 STFT `2.67 ms`）：**~22–28 ms**
  - 均衡音乐档（`N=1024`, `16 ms`）：**~34–40 ms**
  - 原生 7.1 游戏模式（无 STFT）：**~16–22 ms**
- **若虚拟通道硬锁 `10 ms` 周期**：上述数值各加 ~10 ms（极速视频档 **~32–38 ms**，依然低于人眼 40–45 ms 口型阈值！）。

### 2.3 合规与构建工程约束
- 自写 `cmake/obr.cmake` 替代上游 `obr/CMakeLists.txt`：统一 MSVC `/MT`（或 `/MD` 一致性）、强制 `-DEIGEN_MPL2_ONLY`、生产构建开启 `-DOBR_EMBED_3OA_ONLY`（裁剪 2.47 MB 死滤镜，`SpatialStage.exe` 控制在 ~3 MB）、支持离线复用 `third_party` 依赖缓存。
- 随项目附带 `THIRD_PARTY_LICENSES.txt`（包含 AOM `LICENSE` + `PATENTS`、Eigen MPL 2.0、Abseil Apache 2.0、PFFFT、Dear ImGui MIT）。
- `EaryClassic` 基准对照代码置于 `#ifdef SPATIALSTAGE_INTERNAL_AB_BENCH` 宏保护下，不混入任何公开源码分发，且严禁复制 `VST2SDK` 头文件。

---

## 3. 严苛分阶段执行与验收路线（按序推进，每步可验）

| 阶段 | 交付物 | 严格不纳入范围（防蔓延） | 强制验收门槛 |
|---|---|---|---|
| **Phase 0**<br>本机环境与管道实证 | `wasapi_probe.exe`（轻量 Win32 CLI，零第三方依赖，几秒编译） | 零 DSP、零 GUI | 1) 在 VB-Matrix/Voicemeeter **完全关闭**状态下实测虚拟端点无头 8ch/48k Loopback 5 秒实际帧率与断流；<br>2) 实测 `IAudioClient3` 在 `SMSL USB AUDIO` 与虚拟端点的最小引擎周期；<br>3) 实测 `IAudioPolicyConfigFactory` (`{ab3d4648-...}` + `\\?\SWD#MMDEVAPI#...`) 在本机 Win11 26100 上的 `Get/Set/Reset` 往返；<br>4) 检测本机 `SMSL` / 虚拟端点上的 Dolby Atmos 与 EqualizerAPO 挂载状态。 |
| **Phase 1**<br>核心 DSP + 客观测试 + 真音乐盲听门禁 | `cmake/obr.cmake` + OBR 2-IFFT 共享 FDL 补丁 + `spatial_dsp.lib`（`WideStage3OA`、16-SH 全通去相关、LR4→`3OA Direct`、OBR 3 档共享 3OA 池、隐形 True-Peak 限幅、本地 `EaryRef` & `Stereo20` 对照）+ `dsp_tests.exe` + `calibrate_modes.exe` + **`render_wav_bench.exe`** | 暂不做 EQ、Volume Leveler、家庭影院、头追、完整 UI | 1) OBR 上游单元测试（含非 2 次幂块长 `18` 等）与 2-IFFT 等价性（`<1e-5`）全过；<br>2) 客观测试全过：Parseval 恒等 (`<1e-6`)、0°→180° 零跳变、16-SH 漫射 0 dB 纹波 & 秩 16、LR4+OBR 100 Hz 零陷波、3 信号明暗度频响检查、RT 线程 `0` 次堆分配 + FTZ/DAZ 静音压测；<br>3) 多曲风音乐谱自动标定 `kModeGainTrimDb`；<br>4) **真音乐盲听门禁**：用 `render_wav_bench.exe` 导出等响度对照 WAV，请用户戴 HD 490 Pro 亲耳确认音质过关！ |
| **Phase 2**<br>实时听 Spotify MVP（带全套安全护栏） | 最小可运行的 `SpatialStage.exe` + `spatial_watchdog.exe`（2 线程 WASAPI + `AUTOCONVERTPCM` 48k + 16-tap Sinc 漂移同步 + 静默保活 + 全部安全护栏 + 精简 ImGui 调参窗 + `Win+Alt+V` 热键与基础提示 + 3 节点音频体检条） | 暂不做精装玻璃 OSD、360° 雷达、EQ、Leveler、游戏哨兵、家庭影院 | 1) 戴 HD 490 Pro 实听 Spotify 30 分钟：零爆音、零回声、零漂移；<br>2) `Win+Alt+V` 等响度切 Bypass（自动检测 `QuickDolby` 热键冲突）；<br>3) 任务管理器强杀 `SpatialStage.exe` → 看门狗毫秒级自动还原 Spotify 路由；<br>4) 用户确认最终默认预设听感曲线。 |
| **Phase 3**<br>Dolby Access + Virtuoso 精装 UI + 原生 7.1 游戏自动化 | 完整精装 UI（主界面 ≤10 控件：场景预设 + 统一开关 + APL Virtuoso 360° 实时雷达 + 拉伸/氛围双核心滑块 + 可折叠 Volume Leveler [带前置干声侧链门限，默认 OFF] + 可折叠 10 段图形 EQ / EAPO `.txt` 导入 [带合并曲线与 Auto-Preamp，默认 OFF] + ≤8 旋钮高级抽屉）+ DirectComposition 仿 Win11 HDR `Win+Alt+V` OSD（MPO/VRR 安全 + FSE 自动抑制）+ 预注册游戏档案 + 零 `OpenProcess` 哨兵 + ≥20 s 粘性原生 7.1 直通 + 休眠唤醒恢复 | 暂不做头追（留 v1.1） | 1) 预注册 7.1 游戏启动即进原生 7.1 低延迟模式，过场/停顿无抖动；<br>2) Discord/微信同时发声保持原声直出；<br>3) `Win+Alt+V` 弹窗不切出游戏、不毁 VRR；<br>4) 拔插/开关 SMSL 声卡优雅暂停并自动恢复。 |
| **Phase 4**<br>家庭影院 5.1/7.1 + 新用户引导 + 发布收尾 | 顶栏「耳机 / 家庭影院」切换（2ch DAC 自动禁用）+ 5.1/7.1 音箱后端 + 8ch WAV 离线通道验证 + `VB-Cable` 3 步首次引导（含安装前默认设备快照/还原 + `mmsys.cpl` 7.1/48k 向导）+ 托盘/开机自启 + `THIRD_PARTY_LICENSES.txt` + 4 小时漂移拷机测试 | 头追 & AI Band-SCNet 留 v1.1 | 8ch WAV 通道序与 LFE 验证通过；4 小时拷机零泄漏/漂移；全流程文档齐备。 |

---

## 4. 后续版本演进索引（不改动上述 v1.0 历史基线）
- **2.0 音乐/电影上混算法重构（FP11.2 / FP11.3）**：见 [requirements_and_fp11_2_plan.md](./requirements_and_fp11_2_plan.md) 与 [atmos_matrix_and_flfr_research.md](./atmos_matrix_and_flfr_research.md)。
- **v1.1 原生 7.1 游戏全面超越 HeSuVi + 个人化渲染（耳机 AutoEq 减 HD 650 / 离散 14ch & `.sofa` / 游戏低延迟桥接 / OpenTrack 头追）**：见 [v1_1_game71_and_personalization_plan.md](./v1_1_game71_and_personalization_plan.md)。

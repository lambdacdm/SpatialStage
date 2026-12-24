# SpatialStage — 架构与实施规划 v1（待对抗性评审）

> 本文档为初版完整工程规划，将提交给 4 个独立对抗性子代理（DSP 声学、Windows 音频底层、编译/实时系统/合规、产品范围与分期）进行红队审查，修订后再进入执行阶段。

---

## 1. 总体系统架构

```
                        ┌──────────────────────────────────────────────────────┐
                        │           Windows 10/11 Audio Environment            │
                        │  Spotify / Chrome / Games ──(AppRouter COM)──┐       │
                        │  Discord / WeChat ──(Excluded: direct out)   │       │
                        └──────────────────────────────────────────────┼───────┘
                                                                       ▼
                                                    [Virtual 7.1 Render Sink, 48 kHz]
                                                    (VBMatrix In / Voicemeeter / VB-Cable)
                                                                       │
                                                       WASAPI Render Loopback (8ch float)
                                                                       ▼
┌───────────────────────────────────────────────────────────────────────────────────────────────┐
│                                   SpatialStage.exe (C++20)                                    │
│  ┌──────────────────────┐    Lock-Free SPSC     ┌──────────────────────────────────────────┐  │
│  │  Capture Thread      │ ── RingBuffer + ───▶  │       Real-Time DSP Processing Thread    │  │
│  │  (WASAPI Loopback,   │   Drift Resampler     │  (Fixed 256-sample blocks @ 48 kHz)      │  │
│  │   MMCSS Pro Audio)   │                       │                                          │  │
│  └──────────────────────┘                       │  1. Input Format Detector (2.0 vs 5.1/7.1)│ │
│                                                 │  2. Volume Leveler (Dolby-style gated)   │  │
│  ┌──────────────────────┐                       │  3. 10-Band Graphic/PEQ (default OFF)    │  │
│  │  Process Sentinel    │ ── Atomic Snapshot ─▶ │  4. LR4 Sub-Bass Crossover (100 Hz)      │  │
│  │  & Auto-Router (1Hz) │                       │  5. Upmix / Pass-Through Router:         │  │
│  └──────────────────────┘                       │     - 2.0 -> WideStage3OA (DirAC+Stretch)│  │
│                                                 │     - 2.0 -> EaryClassic (A/B Ref)       │  │
│  ┌──────────────────────┐                       │     - 2.0 -> VirtualStereo20 (0 upmix)   │  │
│  │  Head Tracker Thread │ ── Atomic Quat ─────▶ │     - 5.1/7.1 -> Native Bed (0 upmix)    │  │
│  │  (OpenTrack / OSC)   │                       │  6. Output Backend (Switchable):         │  │
│  └──────────────────────┘                       │     [Headphones] OBR v2 3OA Dual-Group   │  │
│                                                 │       + Sub-Bass Delay-Aligned Sum       │  │
│  ┌──────────────────────┐                       │     [HomeTheater] 5.1/7.1 Direct Bed+LFE │  │
│  │  UI Thread (60 fps)  │ ◀─ Atomic Meters ───  │  7. Calibrated Preamp + Loudness-Matched │  │
│  │  Win32+D3D11+ImGui   │ ── Lock-Free Params─▶ │     10ms Crossfade Bypass + Safety Clip  │  │
│  │  + Tray + Win+Alt+V  │                       └────────────────────┬─────────────────────┘  │
│  │  + Layered HDR OSD   │                                            │ Lock-Free SPSC         │
│  └──────────────────────┘                                            ▼                        │
│                                                 ┌──────────────────────────────────────────┐  │
│                                                 │  Render Thread (WASAPI Event-Driven,     │  │
│                                                 │  MMCSS Pro Audio, 2ch or 6/8ch output)   │  │
│                                                 └────────────────────┬─────────────────────┘  │
└──────────────────────────────────────────────────────────────────────┼────────────────────────┘
                                                                       ▼
                                             [Physical Device: SMSL USB 耳机 (2.0) / HDMI AVR (5.1/7.1)]
```

---

## 2. 核心模块详细设计

### 2.1 DSP 引擎 (`src/dsp/`) — 纯 C++20，音频线程零堆分配、零锁

1. **统一内部块长与采样率**：
   - 固定内部 DSP 块长 `256` 采样（@ 48 kHz = 5.33 ms），与 OBR PFFFT 效率甜点对齐，且整除所有 STFT hopSize（128 / 256）。
   - 支持设备原生 44.1 / 48 / 96 kHz（推荐常驻 48 kHz；若捕获端与渲染端采样率不同或存在硬件时钟漂移，由采集侧动态重采样器吸收至渲染端采样率）。

2. **输入格式自动检测器 (`input_detector.h`)**：
   - 当捕获 8 声道（Windows 7.1：`FL, FR, C, LFE, RL, RR, SL, SR`）时，实时检测 `ch 2..7` 能量（阈值 `-84 dBFS`）：
     - 连续 2 块检测到信号 → 立即切入 **Native 5.1/7.1 模式**（跳过上混，总算法延迟降至 ~2.2 ms）；
     - `ch 2..7` 持续静音超过 **3.0 秒**（防对话停顿抖动）→ 平滑切回 **Stereo 2.0 上混模式**。
   - 支持按进程或用户手动覆盖：`Auto` / `ForceStereoUpmix` / `ForceNativeSurround`。

3. **主力上混算法：`WideStage3OA` (`upmixer_widestage_3oa.h/.cpp`)**：
   - **STFT 前端**：采用 **PFFFT**（复用 OBR 已编译的 AVX2 静态库），标准 **sqrt-Hann (Sine) 窗**，**4× 重叠（75% overlap）**（不再用 Eary 的矩形化 Kaiser $\beta=0.5$ 和昂贵的 32× 重叠！）：
     - `Video / Low-Latency` 档（默认）：`N = 512`, `hop = 128` → 算法延迟仅 `384` 采样（**8.0 ms @ 48 kHz**），双工总延迟压在 **~20–25 ms**！
     - `Music / Balanced` 档：`N = 1024`, `hop = 256` → 算法延迟 `768` 采样（**16.0 ms @ 48 kHz**），低频分辨率翻倍；
     - `High-Res` 档：`N = 2048`, `hop = 512` → 算法延迟 `1536` 采样（**32.0 ms @ 48 kHz**）。
   - **时频直达/漫射与方位角分析（Hybrid Per-Bin + 跨帧平滑协方差）**：
     - 对每个 bin $k$ 维护一阶 IIR 平滑的 2×2 Hermitian 空间协方差统计：
       $$\bar{P}_{LL}(k), \quad \bar{P}_{RR}(k), \quad \bar{P}_{LR}(k) \in \mathbb{C}$$
       时间常数采用非对称平滑（快速启动 $\tau_{\text{atk}} \approx 8\text{ ms}$ 保瞬态，温和释放 $\tau_{\text{rel}} \approx 35\text{ ms}$ 消水声），并在相邻 3 个 bin 做轻度频域核平滑 `[0.2, 0.6, 0.2]`（避免 ERB 粗频带把相邻双乐器糊在一起，又彻底消灭单 bin 秩-1 恒等于 1 的数学失效和 bin 跳变！）。
     - **相干度 / 漫射度**：
       $$\Psi(k) = \text{clamp}\!\left(\frac{\max(0, \text{Re}(\bar{P}_{LR}(k)))}{\sqrt{\bar{P}_{LL}(k)\bar{P}_{RR}(k)} + \epsilon},\; 0,\; 1\right), \quad d(k) = (1 - \Psi(k)) \cdot \frac{2\sqrt{\bar{P}_{LL}\bar{P}_{RR}}}{\bar{P}_{LL} + \bar{P}_{RR} + \epsilon}$$
       （硬极左干乐器因 $\sqrt{P_{LL}P_{RR}}=0 \implies d=0$，不会被误判为漫射；反相/随机相位漫射声因 $\text{Re}(\bar{P}_{LR}) \le 0 \implies d \to 1$，零 180° 奇点跳变！）
     - **瞬态保护**：计算当前帧高频通量（Spectral Flux）突变，瞬态发生时将漫射度 $d(k)$ 临时压低，防止鼓点起振被送进漫射去相关器抹软。
     - **连续方位角与宽银幕拉伸映射**：
       - 平滑能量平衡 $p(k) = \frac{\bar{P}_{LL} - \bar{P}_{RR}}{\bar{P}_{LL} + \bar{P}_{RR} + \epsilon} \in [-1, +1]$；
       - 宽银幕拉伸角：$\phi(k) = \operatorname{sign}(p) \cdot |p|^{\gamma} \cdot \theta_{\max}$，其中 $\theta_{\max} \in [30^\circ, 135^\circ]$（默认 `90°`），曲线指数 $\gamma \approx 1.0\text{–}1.2$（高级可调）。
       - **中置人声聚散 (`centerFocus`)**：通过窄窗对 $|p| < 0.2$ 的正中直达能量分配比例到单独的 `CenterDirect` 通道与主 3OA 通道。
       - **后方高频微补 (`rearAirDb`)**：当 $|\phi(k)| > 90^\circ$ 且 $f > 3\text{ kHz}$ 时，施加平滑高频微补（默认 0 dB @ 90°；用户拉至 135° 时可补 `+1~+3 dB` 补偿耳廓遮挡）。
   - **直达分支合成（恒功率直编 3OA）**：
     - 直达单声道相位相干投影 $D(k) = \sqrt{1 - d(k)} \cdot \frac{\sqrt{|L|^2+|R|^2}}{|L+R|+\epsilon}\text{（或按主相位连续混合）}$，乘以标准 3 阶实球谐基函数 $Y_n^m(\phi(k), 0)$（ACN/SN3D，16 通道），直接经 16 路 PFFFT iSTFT 输出时域 `direct3OA[16]`。
   - **漫射分支合成（SN3D 各向同性 + 高度仰角 + 去相关）**：
     - 漫射立体声 $A_L(k) = \sqrt{d(k)} L(k)$、$A_R(k) = \sqrt{d(k)} R(k)$ 经 2 路 iSTFT 回到时域（省下 14 路 iSTFT！），然后进入**时域正交丝绒噪声去相关阵列**，生成 **12 路互不相关漫射信号**编码到 **12 顶点正二十面体（或避开中矢面的 3D 环绕+顶部壳层）**，按 SN3D 能量归一化输出 `diffuse3OA[16]`（严格验证 $E_{\text{out}} = E_{\text{in}}$）。
     - **防双重混响**：`direct3OA[16]` 送 OBR `k3OA (kAmbient)`；`diffuse3OA[16]` 送 OBR `k3OA (kDirect)`（若开启双通道防双重混响；用户也可在高级面板关闭此项对比）。

4. **内置对照引擎**：
   - `EaryClassic`：净室复现原版 Eary 7.1 算法（修复实时堆分配与 7.1 IAMF 通道映射，保留其原味听感供等响度 A/B 对比）。
   - `VirtualStereo20`：直接送 `kLayoutStereo` 进 OBR。

5. **OBR v2 双耳渲染封装 (`obr_renderer.h/.cpp`)**：
   - 直接静态链接 `third_party/oar/src/renderer/obr/obr_capi/obr`（`obr::ObrImpl`），应用经官方单元测试验证的 **2-IFFT 频域合并优化补丁**。
   - 预实例化并维护耳机模式的 `ObrImpl` 配置：
     - **立体声上混态**：Group 0 = `k3OA (kAmbient)` (16ch) + Group 1 = `k3OA (kDirect)` (16ch) + Group 2 = `kLayoutMono (kDirect)` (1ch，纯中置人声直通控制)；
     - **原生 7.1 游戏态**：`kLayout7_1_0_ch`（按用户选定的 Ambient/Direct/Reverberant），准确将 Windows `RL/RR(4,5), SL/SR(6,7)` 重排为 IAMF `SL/SR(4,5), RL/RR(6,7)`。
   - 启动时用 1 块脉冲动态测量 OBR 直达峰延迟（~104 采样 @ 48 kHz）与中低频参考增益，自动对齐 LR4 超低音旁路！

6. **家庭影院多声道后端 (`speaker_renderer.h/.cpp`)**：
   - 跳过 OBR；将直达声按连续 VBAP（或 `EaryClassic` 离散输出）映射到 5.1（6ch）或 7.1（8ch），漫射声经去相关分配至侧/后环绕，超低频汇总至独立 LFE 通道（4 阶 Bessel/LR4 低通），严格按 Windows 声道序 `FL, FR, C, LFE, RL, RR, SL, SR` 输出。

7. **三大功能块其余两块**：
   - **Volume Leveler (`volume_leveler.h`)**：对标 Dolby Access：ITU-R BS.1770 K-加权双时间常数感知响度包络（快窗 400 ms + 慢窗 3 s）+ 静音门限（`-55 LUFS` 以下不放大底噪！）+ 目标响度软膝平滑增益（轻/中/强三档，最大提升 +8 dB，最大压限 -12 dB），立体声/多声道联动增益不跑偏。末端隐形内置 2 ms 前瞻 True-Peak 安全防削波（`-1.0 dBTP`）。
   - **10 段图形 EQ + 自定义 PEQ (`eq_bank.h/.cpp`)**：默认 **OFF / 平直**；10 段标准倍频程图形 EQ（32, 64, 125, 250, 500, 1k, 2k, 4k, 8k, 16k Hz）+ 低音架（105 Hz）/ 高音架（5 kHz）快捷旋钮 + AutoEq/EAPO `.txt` 导入 + 自动计算最大正峰值的反向 Auto-Preamp。

8. **等响度预标定与 A/B 实时对齐 (`loudness_calibrator.h`)**：
   - 离线测试程序 `calibrate_modes.exe` 在构建后运行：用 ITU-R BS.1770 响度计对粉红噪声 + 合成流行/漫射测试信号跑遍所有模式组合（Bypass / WideStage 30°/90°/135° / EaryClassic / Stereo20 / OBR Direct/Ambient/Reverberant），生成固化预标定补偿表 `kModeGainTrimDb`。
   - 实时引擎在切换 Bypass 时叠加 10 ms 线性交叉淡化与温和实时 K-加权 RMS 对齐。

---

### 2.2 Windows 音频桥梁与全自动路由 (`src/audio/`)

1. **虚拟通道扫描与首次引导 (`audio_device.h/.cpp`)**：
   - 使用 `IMMDeviceEnumerator` 枚举所有 `DEVICE_STATE_ACTIVE` 的 Render 端点，优先识别 `CABLE Input`、`VBMatrix In 1`、`Voicemeeter Input`、`Voicemeeter AUX Input` 等虚拟端点，读取其当前通道数（2ch vs 8ch 7.1）与采样率。
   - 使用 `IMMNotificationClient` 监听物理耳机热插拔（自动恢复/跟随默认物理耳机，避免陷入虚拟设备自环）。
   - 若用户机器未检测到任何虚拟音频设备，UI 自动展示 3 步 `VB-Cable` 官方安装引导卡（含“重新检测”按钮）。

2. **单应用自动路由 (`app_router.h/.cpp`)**：
   - 参照 EarTrumpet 实现多版本 Windows 10/11 适配的 COM `IAudioPolicyConfigFactory::SetPersistedDefaultAudioEndpoint`（探测接口 GUID 版本，兼容 Win10 1803+ 及 Win11 22H2–25H2）。
   - 维护**已接管进程记录表**（持久化到 `%APPDATA%\SpatialStage\active_routes.json`）：
     - 正常退出 / 点击关闭 / 崩溃信号（`SetUnhandledExceptionFilter` + `WM_ENDSESSION`）时立即把被接管进程还原为系统默认设备；
     - **断电/强杀自愈**：下次启动时若检测到 `active_routes.json` 残留脏记录，自动执行清理还原！

3. **后台进程哨兵与游戏全自动 (`process_sentinel.h/.cpp`)**：
   - 每 1 秒通过 `IAudioSessionManager2` 枚举当前有活跃音频会话的进程（零轮询浪费）：
     - 内置默认规则表：
       - **音乐类**（`Spotify.exe`, `AppleMusic.exe`, `cloudmusic.exe`, `QQMusic.exe`, `foobar2000.exe`）→ 自动接管 + 切音乐预设；
       - **语音排除类**（`Discord.exe`, `WeChat.exe`, `Weixin.exe`, `QQ.exe`, `Teams.exe`, `Zoom.exe`, `wemeetapp.exe`）→ 默认绝不接管；
       - **游戏类**：检测用户添加的游戏进程或全屏 D3D/Vulkan 窗口（`SHQueryUserNotificationState` / 常见游戏目录 `steamapps\common` 等）→ 自动接管 + 切低延迟游戏预设，退出后延迟 2 秒切回音乐预设。

4. **双工 WASAPI + 时钟漂移自适应重采样 (`wasapi_bridge.h/.cpp`)**：
   - 捕获线程：在虚拟 7.1 Render 端点上开启 `AUDCLNT_STREAMFLAGS_LOOPBACK`（MMCSS `"Pro Audio"` 线程优先级），推入无锁 SPSC 环形缓冲；
   - 时钟漂移控制：PI 控制器观测环形缓冲填充水位（目标水位 ~1.5 块 = 8 ms），动态微调采样步进比 `ratio ∈ [0.998, 1.002]`（4 点三次 Hermite 插值），彻底消除虚拟设备与 SMSL USB DAC 之间的硬件时钟漂移爆音；
   - 渲染线程：在目标物理设备（耳机 2ch 或家庭影院 6/8ch）上开启事件驱动 WASAPI Shared Mode，输出处理后音频（静音空闲时可选发极微弱 -120 dBFS 保活脉冲防止 USB DAC 休眠截断首音）。

---

### 2.3 桌面 UI、托盘与 `Win+Alt+V` 仿 HDR OSD (`src/app/`)

- **技术栈**：纯原生 **Win32 + Direct3D 11 + Dear ImGui**（打包成单个 <5 MB 静态 `SpatialStage.exe`，冷启动 <0.3 秒，GPU 硬件加速 60 fps，窗口最小化到托盘后 0% GPU 占用；加载系统微软雅黑 `msyh.ttc` 支持清晰中文与高 DPI 缩放）。
- **视觉架构**：
  - **顶栏（对标 Dolby Access）**：`[🎧 耳机 | 🔊 家庭影院]` 切换 + 场景预设卡（`音乐-宽银幕` / `音乐-音乐厅` / `电影` / `游戏` / `自定义`）+ 总开关 + `A/B 等响度对比`；
  - **主区三大模块**：
    1. **环绕声虚拟化**（左侧核心大卡片，内嵌 **APL Virtuoso 风格 360° 实时声场雷达图** + 拉伸角、氛围/高度感、输入状态徽章「立体声上混中 / 原生 7.1 直通中」）；
    2. **Volume Leveler（音量平衡器）**（清爽开关 + 轻/中/强 + 实时动态增益指示条）；
    3. **EQ（均衡器）**（开关 + 10 段图形滑块 + 低/高音微调 + 导入 `.txt` + 重置平直）；
  - **底部条**：路由控制（已接管应用胶囊标签 + 添加/管理应用弹窗）+ 物理输出设备下拉 + 延迟读数（ms）；
  - **可折叠「高级设置」抽屉（对标 Eary + OBR）**：拉伸曲线、中置聚散、后方高频补偿、100 Hz 低音直通、OBR 房间模式、干湿防双重混响、人声 Direct 混比、头追（OpenTrack/OSC）、引擎对照切换（`WideStage 3OA` / `Eary Classic` / `2.0 Monitor`）、全局快捷键配置、开机自启。
- **`Win+Alt+V` 全局热键与仿 HDR 悬浮窗（`osd_window.h/.cpp`）**：
  - 独立 Win32 Layered 分层窗口（`WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW`），使用 Direct2D/GDI+ 绘制圆角深色半透明毛玻璃卡片（图标 + 主标题「空间环绕已开启 / 已关闭」+ 副标题「音乐 · 宽银幕 90°」），右侧滑入渐隐动画，绝不抢焦点。

---

## 3. 分阶段实施与验证路线图

| 阶段 | 交付物 | 强制验收门槛（必须通过才能进下一阶段） |
|---|---|---|
| **Phase 0（本机实证探针）** | `wasapi_probe.exe` 命令行诊断工具 | 1) 实测确认本机 `VBMatrix In 1` / `Voicemeeter Input` 在不开 GUI 时是否支持 WASAPI Loopback 稳定取流；2) 实测确认 `IAudioPolicyConfigFactory` 在本机 Win11 版本下能成功将测试进程路由至虚拟设备并无损还原！ |
| **Phase 1（DSP 核心 + 客观测试 + 标定）** | `spatial_dsp.lib` + `dsp_tests.exe` + `calibrate_modes.exe` | 1) OBR 官方测试（含 2-IFFT 优化）100% 通过；2) 客观信号测试全过：0°→180° 相位扫频零跳变/零膨胀、纯漫射能量守恒、直编 3OA 消除 1.6 kHz `-12.6 dB` 凹陷、LR4+OBR 脉冲对齐、粉红噪声明暗度曲线达标、音频线程 0 次堆分配；3) 生成各模式实测 Preamp 标定表。 |
| **Phase 2（能戴耳机实听 Spotify！）** | 可运行的 `SpatialStage.exe`（最小可用控制界面 + 完整音频引擎 + `Win+Alt+V` 仿 HDR OSD） | 打开 Spotify 戴 HD 490 Pro 亲耳实听：无爆音、延迟 <30 ms、等响度 A/B 切换流畅、可对比 `WideStage 3OA` vs `Eary Classic` vs `2.0 Monitor`；收集用户真实听感调参反馈！ |
| **Phase 3（Dolby Access + APL Virtuoso 精装 UI + 游戏全自动）** | 完整三大块 UI + 360° 空间视窗 + Eary/OBR 高级抽屉 + 进程哨兵与 7.1 游戏自动切换 | 全屏游戏自动切低延迟原生 7.1，退游戏自动切回音乐；Discord/微信原声不串扰；`Win+Alt+V` 弹窗不切出游戏；UI 流畅美观高 DPI 清晰。 |
| **Phase 4（家庭影院 5.1/7.1 + 新用户引导 + 发布收尾）** | 顶栏「耳机/家庭影院」切换 + 5.1/7.1 WAV 通道验证 + `VB-Cable` 首次引导 + 托盘开机自启 + 文档 | 导出 8ch WAV 验证 7.1 通道序与 LFE 正确；连续播放压力测试无漂移爆音；崩溃后重启自动还原路由。 |

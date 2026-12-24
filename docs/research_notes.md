# SpatialStage — 耳机实时空间音频虚拟化 技术调研与实证档案

> **用途**：本项目的前期技术调研全量归档（供后续架构定型与工程开发直接查阅）。所有源码结论、二进制滤镜数值与论文数据均经过一手仓库源码、Git 提交历史、WAV 二进制解析及论文原文核实。
> **最新续篇（第一性原理完整科研报告 FP9）**：见 [first_principles_research.md](./first_principles_research.md)（2026-12-24，含 OBR 三房间物理全图谱、心理声学铁律、用户 8 首真实曲目协方差剖析、低延迟滤波器组混叠证明、5 大范式横评与消融实验）。
> **创建日期**：2026-12-23
> **本地开发环境核实**：Windows x64 | MSVC 19.44 (`C:\BuildTools`) | Windows SDK `10.0.26100.0` | CMake + Ninja (`C:\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake`) | 本地物理耳机：`SMSL USB AUDIO | 耳机` | 本地已装虚拟音频驱动：`VB-Audio Matrix VAIO`、`VB-Audio Voicemeeter VAIO`、`EqualizerAPO`。

---

## 1. Eary's Spatial Expander 深度取证与数学对比 (`Eary+` vs `ERB-DAD`)

### 1.1 作者背景、设计初衷与 Git 演变实锤
- **仓库**：`https://github.com/EaryChow/Earys-Spatial-Expander`（2026-06-20 创建，最新提交 `1e029fa`，**无 `LICENSE` 文件**，默认 All Rights Reserved；基于 JUCE 8）。
- **作者**：Zijun "Eary" Zhou（Blender AgX 色彩管理作者，非专业音频 DSP 工程师，在 Issue #1 与 README 中说明大量代码经多轮 LLM 迭代生成并靠人工试听验证）。
- **目标设备是物理 7.1 音箱，而非耳机**：
  - 在 [ASR #72211](https://www.audiosciencereview.com/forum/index.php?threads/earys-spatial-expander-free-open-source-vst3-surround-upmixer-with-stft-phantom-center-extraction-as-core.72211/) 明确声明：*"I've been using it for movie and music playback on my **7.1 setup**... the binaural rendering is external (**APL Virtuoso**) and used only for the demo, the plugin outputs discrete speaker channels, and **the intended experience is on a real surround setup**."*
- **算法来源（美学有意，具体实现属经验转向）**：
  1. **美学有意**：受 Cantabile Lite 中串联 *Bertom Audio Phantom Center* 启发，明确反对传统上混的“前方舞台 + 模糊环绕”，追求“变形宽银幕拉伸（anamorphic lens stretch）”，将硬极左映射到后左（-150°）。
  2. **V1（`b1d44dd`）曾尝试“相关性 + 相位差 + 连续方位角样条”**：但 LLM 在单个复数 bin 上写了 `|L * conj(R)| / (|L| * |R|)`，恒等式下对所有非零 bin 恒等于 `1.0`，导致相关性与反相判断完全失效。
  3. **V2（`3334765`）曾尝试“维纳滤波 + IIR 时间平滑”**：再次漏掉期望 $\mathbb{E}[\cdot]$，瞬时比值 `|A|/|B|` 爆炸到 9× 以上，4 小时后（`8217ec2`）彻底放弃并转向有界的 `min(|A|, |B|)` 级联。
  4. **后续经验补丁**：32× 重叠 + Kaiser $\beta=0.5$ 压水声 → `restorePhase` (`aefdd24`) 压相位漂移 → 1D `G[ILD]` 同相白噪声查表 + BS.1770-4 加权（曾在 `2df2146` 尝试非相干白噪声校准并在 1 小时后 `0cfe4f2` 回退）。
  5. 仓库与全网公开发言中未出现 `Avendano`、`Jot`、`PCA`、`ERB`、`DirAC` 或 `decorrelation`；Issue #1 声明项目冻结为“级联幻象中置抽取的概念验证”。

### 1.2 源码核实的核心客观硬伤
核实本地 `EarysSpatialExpander/Native/src/earys_analyser.cpp` 与 `earys_core.cpp`：
1. **180° 相位奇点与 `+3.98 dB` 能量凭空膨胀**：
   - 公式 $c_{\text{mag}} = \min(|A|,|B|)$，$C = c_{\text{mag}}\frac{A+B}{|A+B|}$ 不含相位相干度权重。
   - 当 $A = r,\; B = r e^{j(\pi-\delta)}$（极小 $\delta>0$）：$C \approx jr$（满幅度 90° 旋转假中置），$|Res_A|^2 = |Res_B|^2 = 2r^2$，总功率从 $2r^2$ 暴涨至 $5r^2$（**+3.98 dB**），在 $\delta=0$ 处断崖归零。
2. **$L^1$ 线性幅度级联功率塌陷（最深 `-14.6 dB`）与 1D 查表失准**：
   - 无校准时输出功率比：$L/R=1$ 时 `-3.0 dB`，`FL` ($L/R=2$) `-7.0 dB`，`SL` ($L/R=3$) `-10.0 dB`，9.1 `WL` ($L/R=2.5$) **`-14.6 dB`**。
   - 依赖 1D `G[ILD]` 同相（$\Delta\phi=0$）白噪声查表补偿，一旦遇非同相/漫射 bin（$|L|\approx|R|$ 但 $\Delta\phi\neq 0$）则完全失配。
3. **`restorePhase` 在双耳渲染下的 HRTF 梳状滤波**：
   - 将 `FL/WL/SL/RL` 全部强行锁为原始 `fftL` 相位（ICC = 1），在物理音箱房间中靠空气混合不刺耳，但经 OBR 不同方位 HRTF 卷积后电学相加必然引发梳状滤波，且无法承载去相关漫射场。
4. **Kaiser $\beta=0.5$ 窗函数泄露与固定窗宽矛盾**：
   - $w[0] = I_0(0)/I_0(0.5) \approx 0.9403$（94% 接近矩形窗，旁瓣 `-13.8 dB`），靠 32× 重叠暴力平滑；同时 `Low/Low-Mid` 低频分辨率粗（47–94 Hz/bin），`High`（4096 点 / 85 ms）抹软瞬态，且无 `<100–120 Hz` 低频旁路。
5. **音频线程堆分配与 100 ms 调参卡顿**：`SurroundSTFT` 在实时回调中分配 `std::vector`，且调节参数触发 1201 步重校准静音。

### 1.3 数学纠偏：`Eary+` 并不等价于 `ERB-DAD`
即使修掉 Eary 的确定性硬伤并匹配 $\theta_{\max} = 150^\circ$，二者在数学上依然存在本质差异：
- **单 ERB 频带双声源反例**：同一 ERB 频带内存在 1100 Hz 正中人声与 1220 Hz 极左吉他（等功率）：
  - **`ERB-DAD`**（带内 2×2 协方差 $\mathbf{C}_b = \sigma^2 \begin{pmatrix} 2 & 1 \\ 1 & 1 \end{pmatrix}$）必然将两声源融合至折中角度（ILD = `+4.18 dB`），并把 **25.5%** 的直达能量误判为漫射。
  - **逐 bin STFT**（$\Delta f = 12\text{–}23\text{ Hz}$）可将两根谱线无交叉地分别送至中置与左后；代价是密集宽带和弦/噪点下估计方差更大（bin 跳变/水声风险）。
- 其余差异还包括：离散级联有理锚点 vs 连续方位角映射、1D 查表 vs 解析协方差能量守恒、32× 矩形化 Kaiser 窗 vs ERB/QMF/Hann 滤波器组、`rearBias` 导致 3+ 非相邻声道同相发声 vs 相邻对限制。

---

## 2. AOMedia OAR / OBR v2 源码与二进制滤镜实证

### 2.1 仓库、协议与性能基准
- **活跃主仓库**：[`AOMediaCodec/oar`](https://github.com/AOMediaCodec/oar)（`google/obr` 已归档迁移至此），OBR v2 位于 `src/renderer/obr/obr_capi/obr/`，附带 C API (`obr_capi.h` v2.0.0) 与 C++ `obr::ObrImpl`。
- **协议**：**BSD 3-Clause Clear + AOM Patent License 1.0**（商用/开源嵌入极其友好，零 GPL 依赖）。
- **依赖**：C++20 + `abseil-cpp` + `Eigen` + `PFFFT`（支持 AVX2 运行时分发）。
- **本地 MSVC 19.44 实测基准**（48 kHz，block=256，12 通道双组 7.1.4 + CenterDirect）：10 秒音频仅耗 **258.5 ms（2.58% 单核 CPU）**；未优化前 `AmbisonicBinauralDecoder::ProcessAudioBuffer` 对每个 SH 通道做 2 次重复前向 FFT + 32 次独立 IFFT，改为单次前向 FFT + 频域累加后仅 2 次 IFFT 可砍掉 **60–65% 卷积算力**。
- **内置限幅器注意**：独立 `ObrImpl` 的 `PeakLimiter` 零前瞻硬切且每次 `Process()` 堆分配 `std::vector`，必须 `EnableLimiter(false)` 并外挂零分配 4× True-Peak 前瞻限幅器。

### 2.2 直接上混到 3OA (ACN/SN3D) vs 7.1 / 7.1.4 过渡
1. **OBR 内部机制**：所有扬声器布局（`Stereo`、`5.1`、`7.1`、`7.1.4`、`9.1.6`、`22.2`）和 `Object` 在 `audio_element_config.cc` 中**全部硬编码编码为 3OA（16ch ACN/SN3D）**。`AmbisonicEncoder` 增益为精确 `1.0`，**无 `max-rE`**，所有 MagLS、扩散场均衡与前方球面混响衰减全部烘焙在 SH-HRIR/BRIR 中。
2. **7.1 通道序陷阱**：Windows/JUCE 7.1 为 `L, R, C, LFE, RL(4), RR(5), SL(6), SR(7)`；IAMF/OBR `kLayout7_1_0_ch` 为 `L, R, C, LFE, SL(4), SR(5), RL(6), RR(7)`（侧/后相反）。`kLFE` 未被特殊豁免，会按 `(0°, -30°)` 编码进 3OA。
3. **7.1 VBAP → OBR 实测失真（`az = +55°` 声源，在 `FL 30°` 与 `SL 90°` 间恒功率 panning，直接用 OBR 内置 `3OADirect` WAV 卷积对比 Direct `k3OA`）**：
   - `150–300 Hz`：`+2.70 ~ +2.88 dB` 同相低频隆起（$g_{30}+g_{90}=1.398$）；
   - `1250 Hz`：对侧耳 **`-10.67 dB`** 梳状凹陷（ILD 畸变至 `+27.0 dB`）；
   - `1600 Hz`：对侧耳 **`-12.64 dB`** 梳状凹陷（真实 ILD `+19.54 dB` 扭曲为 `+33.35 dB`！）；
   - `8000 Hz`：同侧耳 **`-4.75 dB`** 凹陷。
   - 直接输出 `k3OA` (ACN/SN3D) 完全消除上述失真，且实球谐权重 $Y_n^m(\phi,\theta)$ 与 iSTFT 线性可交换，可在 STFT 内直接连续 3D 编码。
4. **双 `ProcessingGroup` 相位对齐实测与“防双重混响”架构**：
   - 实测 OBR 内置 `3OA Direct` 与 `3OA Ambient` 直达路径：`pk = 104 @ 48 kHz`（`102 @ 44.1 kHz`）、波形相关性 **`1.000000`**、500 Hz–8 kHz 相位差 **`0.0°`**、电平差 `-0.20 dB`。
   - `3OA Ambient` 内置前方球面混响衰减在 `k3OA` 输入下**完全等效生效**（正前方 0° 比 180° 少 `6.50 dB` 混响；头顶 `el=90°` 与侧方 `90°` 一致）。
   - **最佳双组架构**：
     - **直达声成分** → `k3OA (kAmbient)`（获 BS.1116 房间外化 + 自动前方人声减混响；极干人声可额外拆 `kLayoutMono (kDirect)`，避开 `arXiv:2612.06005` 实测 `Ambient` 在稀疏人声上 `-14.95` 分的劣化）；
     - **原曲提取出的漫射/混响** → **`k3OA (kDirect)`**（256-tap 消声 MagLS 3D 渲染，**避免“房间套房间”双重混响**）。
5. **SN3D 各向同性漫射场协方差公式（必避坑）**：
   - ACN/SN3D 下各向同性漫射协方差为 $\mathbf{C}_{\text{iso}}^{\text{SN3D}} = \operatorname{diag}\!\left(\frac{1}{2n+1}\right)$，而非单位阵！漏乘 $1/\sqrt{2n+1}$ 会造成 **`+6.5 dB` 刺耳高频倾斜与低频 IC 崩塌（0.24 vs 0.66）**。
   - 正确实现：16 路互不相关通道乘 $1/\sqrt{2n+1}$（`cov_err = 0.000`），或 12 顶点正二十面体（避开中矢面顶点；6 顶点八面体会因 4 个顶点在中矢面导致 IC 崩塌至 0.60–0.79）。

### 2.3 更高阶 Ambisonics（3OA vs 4OA vs 7OA）：延迟、算力与听感
1. **延迟**：OBR（1OA–4OA）、IEM（1OA–7OA）、SAF（1OA–10OA）**阶数提升均严格增加 `0` 采样算法延迟**。OBR 全阶滤镜均为 256 点（Direct）/ 8192 点（Ambient/Reverberant），零前瞻分块卷积，直达峰均在 103–105 采样（$\pm 0.02\text{ ms}$）。
2. **算力/内存**：线性正比于 $(N+1)^2$：`4OA (25ch) = 1.5625× 3OA (16ch)`，`7OA (64ch) = 4.0×`。
3. **非个性化 HRTF 上高阶反而不如 3OA（三大铁证）**：
   - **`arXiv:2612.06005` §5.1 盲测（3OA vs 7OA，KU100 MagLS）**：ABX 可辨率 80.5%（$p<.001$），但总偏好 7OA 仅 **50.4%（$p=.95$）**；仅移动对白（Drama）偏好 7OA（79%），**全部 4 组音乐素材全部偏向 3OA（流行 Pop ~75% 偏好 3OA，实验 ~71% 偏好 3OA）**。原因：3OA 混叠截止 `1.87 kHz` 已越过人耳 1.5 kHz ITD 上限，7OA 将非个性化 KU100 在 1.7 kHz（深 3–5 dB）与 7–7.5 kHz（深 6–8 dB）的耳廓陷波刻得过深，反而放大耳型不匹配染色。
   - **二进制实测 OBR `4OA` 内置滤镜缺陷**：`binaural_filters_4_oa_{direct,ambient}_{l,r}.cc` 在正中 `0°` 存在未对称化高频相位偏斜（8 kHz `+47.6°`、10 kHz **`+92.5°` / `-1.11 dB`**），且多 1 采样预延迟和 `+0.40 dB` 正中电平偏移。
   - 立体声源空间自由度远低于 16 通道，**结论：OBR 锁定 `3OA`**。

---

## 3. 耳机频响补偿 EQ：目标曲线陷阱与工程规范

1. **OBR 的调音参考耳机（`arXiv:2612.06005`）**：OBR v2 全部滤镜调音以**原装 Sennheiser HD 650**（接近轻度倾斜扩散场曲线，无哈曼低频架）为参考，底层 SADIE II KU100 HRIR 为**扩散场均衡（DFC）**。
2. **双房间染色陷阱（Double-Room Trap）**：AutoEq 默认目标为 **Harman OE 2018 / IE 2019v2**（已内置模拟音箱在房间的 +4~6 dB 低频架与高频倾斜）。将其叠在已含虚拟听音室响应的 OBR `Ambient` / BRIR 上会重复叠加房间低频与暗调，破坏直达/混响比。
3. **盲套 AutoEq 的 4 道物理硬墙**：
   - **4–6 kHz 以上个体 HpTF 剧烈分叉**：4 kHz 以下个体方差仅 1–2 dB，4–6 kHz 以上飙升至 **5–10+ dB**（Møller 1995；Masiero & Fels 2011；Lindau & Brinkmann 2012）；IEM 插入深度差 1–2 mm 即可使 7–9 kHz 管腔共振飘移 1–2 kHz。人工头窄谷硬拉正增益会在真耳上产生刺耳尖峰。
   - **单体公差**（部分型号 ±3–6 dB，AutoEq 许多条目为 `N=1`）。
   - **眼镜漏气与耳罩老化**（封闭式戴眼镜低频掉 5–15+ dB；HD 650 旧耳罩高频掉 3–10 dB）。
   - **人工头不兼容**（GRAS 45CA 哈曼目标不可直接套在 B&K 5128 / miniDSP EARS 数据上；5128 应使用 **JM-1**）。
4. **工程规范**：
   - **默认关闭**（中性开放耳机直接关 EQ 往往最好听）。
   - 启用时目标优先 **Diffuse-Field Neutral / B&K 5128 JM-1 轻度倾斜**；4–6 kHz 以上大平滑、限 $Q \le 1.5\text{–}2.0$、抑制窄带正增益（可选截止频率上限）+ 自动防削波负前级。
   - **强度滑块（0–100%）必须按比例缩放各段 PEQ 的 dB 增益**，严禁干湿并联混音（防最小相位 IIR 梳状滤波）。
   - 配套 **105 Hz 低频架 + 4–6 kHz 高频倾斜** 宏观旋钮，并支持直接导入 **Equalizer APO / AutoEq / squig.link / REW / Impulcifer `.txt`**。

---

## 4. 实时上混进阶路线补充：AI 混合方案与 2.0 监听对照
- **纯 4 轨实时分轨重混不推荐**：低延迟版（HS-TasNet，23 ms）仅 ~5 dB SDR 伪影明显；高 SDR 版（HTDemucs ONNX）需 0.5–2 s 延迟且强行拆散混音粘合度。
- **混合 AI 人声锚定是纯听歌天花板**：参考三星研究院 AES 2023（Paez Amaro et al.），跑单个轻量因果人声掩码（如 **Band-SCNet**，~92 ms 延迟，7.79 dB SDR，ONNX Runtime），专门把主唱从同在正中的军鼓/底鼓中剥离出来稳锚前方，其余伴奏走纯 DSP 展开。
- **纯 2.0 虚拟近场监听档位**：精良爵士/古典跳过上混直接过 2.0 监听室 BRIR / OBR Stereo，零上混伪影。
- **低频保护**：4 阶 Linkwitz-Riley (LR4) 分频（~100–120 Hz），超低频延迟对齐（STFT 延迟 + OBR 实测 104 采样 HRIR 预延迟）后保相直通输出。

---

## 5. Windows 实时音频架构与签名现实

### 5.1 必须避开的 3 条底层红线
1. **纯 WASAPI Process Loopback 无法单独闭环**：它在 session volume 之后采样；静音 Spotify（`ISimpleAudioVolume::SetMute(TRUE)`）会导致 Loopback 也变成纯静音，不静音则耳机里干湿双声重影。
2. **Windows 无用户态虚拟声卡（UMDF）**：PortCls/ACX 强制内核态 KMDF `.sys`。独立开发者无法签名加载内核驱动（需合法企业主体 + EV 证书 \$300–\$1,000/年 + 微软 Hardware Dev Center，且 2027 H2 起收紧 Attestation Signing 逐步强制完整 WHCP/HLK）；`Test Signing` 破坏反作弊。
3. **无法接入 Windows 自带「空间音效」下拉菜单**：仅限微软 NDA 合作伙伴。

### 5.2 两条个人/开源 \$0 可落地架构对比
- **路线 A（推荐，单应用接管 Spotify，不碰注册表）**：
  - 调用 Windows 10/11 内部 COM 接口 `IAudioPolicyConfigFactory::SetPersistedDefaultAudioEndpoint`（EarTrumpet 同源），启动时自动将 `Spotify.exe` 路由至一个静默虚拟渲染设备（用户本机已装 VB-Audio VAIO/Matrix，无需开 VB-Matrix 界面；外部用户引导安装单条已签名 VB-Cable），经 WASAPI Render Loopback 捕获 → 本软件 C++20 实时 DSP → WASAPI 直出物理耳机（`IMMNotificationClient` 监听热插拔，退出/崩溃自动还原 Spotify 路由）。延迟 ~20–30 ms，不破坏 DRM，不惧 Win11 更新。
- **路线 B（零虚拟声卡，全局生效，最低延迟 ~8–12 ms）**：
  - 自研轻量化用户态 C++ COM APO DLL 挂进 `audiodg.exe`（写 `DisableProtectedAudioDG=1` 绕过 PPL 签名校验，同 Equalizer APO），配托盘 UI 通过共享内存控制 + 启动自检一键修复（防 Win11/Realtek 更新重置 `FxProperties`）。局限：APO 拿不到客户端 PID，无法只处理 Spotify。

---

## 6. 待确认的架构方向（尚未动工写代码）
1. **Windows 接入路线**：路线 A（只接管 Spotify/指定音乐软件 + 虚拟槽 Loopback） vs 路线 B（自研 COM APO 挂耳机全局生效）？
2. **上混引擎定位**：
   - 是否以 **「直达/漫射分离 + 连续拉伸角直编 3OA（兼顾 30° 舞台 / 90° 耳侧 / 135° 满血环绕）」+「原味 Eary 7.1 对照组」** 为双引擎等响度盲听对照？
   - 后续是否预留 **轻量 AI 因果人声锚定（Band-SCNet ONNX，~100 ms）** 可选开关？
3. **双耳渲染后端**：主用原生内嵌 `AOMediaCodec/oar` 3OA（双 ProcessingGroup 防双重混响 + 2-IFFT 优化），后续是否需要扩展自定义离散 BRIR / `.sofa`（Impulcifer / SADIE II）与 OpenTrack/OSC 头追？

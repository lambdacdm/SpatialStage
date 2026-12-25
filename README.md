# SpatialStage — Windows 实时空间环绕声与家庭影院音频引擎

**SpatialStage** 是一款面向 Windows 10/11 的原生 C++20 独立实时空间音频引擎与桌面客户端。无需折腾 DAW 或复杂音频路由，打开 Spotify / 浏览器 / 本地播放器或原生 5.1/7.1 游戏，即可享受**第一性原理协方差域 3OA 上混 + Google/AOMedia OBR v2 双耳渲染**或**物理 5.1/7.1 家庭影院多声道解码**。

> **配套技术论文（10 页英文双栏）**：[First-Principles Joint Co-Design of Covariance-Domain Stereo-to-Ambisonics Upmixing and Open Binaural Rendering (`paper/spatialstage_fp11_2.pdf`)](paper/spatialstage_fp11_2.pdf)  
> 全部核心指标均基于编译后 C++20 实测，复现脚本与原始数据位于 [`paper/`](paper/)。

---

## 核心技术亮点

### 1. 第一性原理三层正交空间上混引擎（`WideStage3OA` / `WideStage71OBR`）
彻底告别传统非线性频域减法上混的水声毛刺，也突破固定被动矩阵（HeSuVi / Trifield）单频秩 $\le 2$ 的方向坍塌死墙：
- **Layer 1（渲染器无关信号分解）**：
  - $2\times$ 零填充对称 Hann WOLA 精确线性卷积（音乐平衡档 `16× OLA`, `20.00 ms` 杂音底噪 **`-100.8 ~ -101.9 dB`**、高频 **`-123.2 ~ -127.0 dB`**；电影低延迟档 `8× OLA`, `9.33 ms` **`-73.6 / -97.6 dB`**；高解析 `2048` 档 `40.00 ms`）；
  - $O(N)$ Glasberg-Moore `0.45-ERB` 三角协方差平滑 + 无偏正则化 MVDR 中置；
  - Citardauq **Löwdin 对称正交分解**（$\operatorname{Re}\mathbb{E}[E_L E_R^*] = 0$，兼顾极致宽度与无空心反相）；
  - 柯西-施瓦茨超额相干门控 + **前场斜率不变 Blumlein 凸圆弧** $\theta(u) = 30^\circ u + (\theta_{\max}-30^\circ)u^{1+\gamma}$（$\theta'(0)\equiv 30^\circ$）+ 统一残差 Blumlein 129 点查表映射（微偏口播稳居正前，同时保护左右前肩部厚度与并发对白零偏置）。
- **Layer 2（统一三段水平圆弧投影）**：
  - 严格 $C^0$ 连续的 **2D 水平环面 Voronoi 弥散权重** + 三段等功率 VBAP，3OA、虚拟 7.1 与物理家庭影院共享同一套零分支内核；
  - **LR4 100 Hz 延迟对齐超低音分频**：低频直入中置声床，`0.00 dB` 交越平坦度，下潜紧实不浑浊。
- **Layer 3（渲染器物理耦合层 — 唯一区分耳机与音箱的边界）**：
  - **耳机双耳渲染（AOMedia OBR v2 3OA MagLS KU100）**：启动时直接从当前听音室（`Ambient` / `Direct` / `Reverberant`）HRIR 数值自推导最优侧向与后向物理锚点（`58°–61°` 与 `120°–122°`，48/96 kHz 偏移 `0.0°`），自动避开 KU100 `90°` 相位陷坑与 `135°` ITD 悬崖；配合自推导漫射场均衡 $W_{\text{DF}}(f)$（纯漫射白噪 `300 Hz–6 kHz` 平坦度 `±0.19 dB`）及 $16\times 16$ 粉红双耳 HRIR Gram 矩阵拉伸等响补偿（`30°→135°` 跨度仅 **`0.18 LUFS`**，15 点 `Ambience×Stretch` 网格 **`0.42 LUFS`**）；
  - **家庭影院模式（5.1 / 7.1 物理音箱）**：跳过 HRTF 与双耳均衡，严格对齐标准物理音箱角（`±90° / ±135°`）与 `max-rE` 多声道矩阵，支持 LFE `-10 dB` 功放校准。

### 2. 客观基准实测速览（48 kHz，`3OAAmbient`，编译后 C++20）

| 测试维度 | Virtual 2.0 | 被动 7.1 矩阵 | 减法参考 7.1 | **SpatialStage 3OA** |
|---|---:|---:|---:|---:|
| 9 音调制杂音 `Spur / HiGrit`（20 ms 音乐） | `-122.6 / -130.7 dB` | `-121.9 / -131.9 dB` | `-39.4 / -48.2 dB` | **`-100.8 / -123.2 dB`**（90° `-101.9`） |
| 9 音调制杂音 `Spur / HiGrit`（9.3 ms 视频） | — | — | — | **`-73.6 / -97.6 dB`** |
| 7 首实曲均值宽度 `S/M(mid/hi)` & `r` | `-3.13 / -4.13` (`+0.16`) | `+5.09 / +1.04` (`-0.52` 空心) | `+1.66 / +0.17` (`-0.26`) | **`+1.44 / +0.83` (`-0.28`)** |
| 电影 `90°` 单源 `Hard L`（严格单调） | `+6.3 / +11.0 dB` (`313 μs`) | `+3.0 / +2.3 dB` (`521 μs`) | `+7.1 / +9.5 dB` (`583 μs`) | **`+7.8 / +14.1 dB` (`688 μs`)** |
| 并发对白 + 硬左脚步声（`135°`） | `+5.0 / +11.2 dB` | `+2.8 / +3.0 dB` | `+5.1 / +8.7 dB` | **`+5.8 / +12.6 dB`**（对白 `-0.24 dB`） |
| 实时性能（Intel Core Ultra 9 275HX） | — | — | — | **`8.24 ± 0.08%` 单核 CPU，0 RT 堆分配** |

### 3. 现代桌面体验与 Windows 零折腾路由
- **现代高净度桌面界面（Dear ImGui + DirectX 11）**：耳机 / 影院双模式顶栏、沉浸式 32 扇区真实 3OA `max-rE` 连续极坐标声场圆图（离散 7.1 模式自动切换离散音箱语义）、10 段图示 EQ + AutoEq PEQ `.txt` 导入、Dolby 风格 Volume Leveler（内置隐藏 `-1.0 dBTP` 真峰值安全保护）。
- **全局快捷键 `Win+Alt+V` + Win11 HDR 风格右侧毛玻璃 OSD**：延迟对齐等响度无咔哒平滑切换；隐藏时 `SW_HIDE` 零干扰全屏游戏 VRR/MPO。
- **应用级自动路由 + 全局接管 + 看门狗保护**：支持按应用一键勾选接入（语音软件 Discord / 微信 / QQ / 腾讯会议自动白名单直通），也支持一键全局接管；虚拟通道设为常驻 7.1 时，游戏输出 5.1/7.1 自动零延迟切换至原生多声道 3OA 渲染；独立 `spatial_watchdog.exe`（空闲 `0% CPU`）在异常退出时毫秒级恢复所有应用路由，绝不出现失声孤儿进程。

---

## 快速上手（使用虚拟声卡）

1. **安装轻量虚拟音频驱动**（任选其一，免费）：[VB-CABLE](https://vb-audio.com/Cable/) 或 [Voicemeeter](https://vb-audio.com/Voicemeeter/)。
2. **设为常驻 7.1 / 48 kHz（推荐，从此听歌与游戏免切配置）**：
   - 在 SpatialStage 底部点击「**声音面板**」打开 `mmsys.cpl`；
   - 选中虚拟通道（如 `CABLE Input` / `Voicemeeter Input`）→「配置」→ **7.1 环绕声**；「属性 → 高级」设为 **24 位 / 48000 Hz**。
3. **启动 `SpatialStage.exe`**：
   - 软件自动锁定物理耳机 DAC（支持 WASAPI `RAW` 模式），建议在 Windows 声音设置中关闭输出设备的“音频增强/空间音效”避免双重 HRTF；
   - 在「应用与全局」勾选 `Spotify.exe`（或开启一键全局接管），按 **`Win+Alt+V`** 即可随时等响度对比原声与空间声场！
   - **默认推荐预设**：听歌用 **音乐（`135°` 全景）**，看电影/视频用 **电影（`90°` 低延迟 `9.33 ms`）**，玩支持原生 5.1/7.1 的游戏自动切入原生多声道直通。

---

## 从源码编译（Windows x64）

依赖环境：**Visual Studio 2022（MSVC C++20 工具链）**、**CMake 3.24+**、**Ninja**、**Git**。

### 1. 一键拉取固定版本第三方依赖并打上 MSVC/3OA 补丁
仓库通过 `.gitignore` 保持轻量，首次克隆后运行依赖脚本（详见 [`patches/README.md`](patches/README.md)）：

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\setup_deps.ps1
```

### 2. 编译 Release 成品与自动化测试套件
在 **x64 Native Tools Command Prompt for VS 2022**（或先执行 `vcvars64.bat`）中运行：

```cmd
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DOBR_EMBED_3OA_ONLY=ON
cmake --build build -j
```

> 可选：如需在离线基准工具或高级界面中编译本地对照基准引擎，可在 CMake 配置时追加 `-DSPATIALSTAGE_INTERNAL_AB_BENCH=ON`（公开发行版默认关闭）。

### 3. 运行自动化验证套件
```powershell
.\build\dsp_tests.exe             # 9 项核心 DSP、HRIR 自推导、0 RT 堆分配与 CPU 门禁
.\build\audio_bridge_tests.exe    # ±200 ppm 时钟漂移重采样、家庭影院 7.1、会话过滤与注册表清理
.\build\calibrate_modes.exe       # 3 房间等响度标定、15 点网格与 4 频段明暗中性检查
.\build\SpatialStage.exe --smoke-test
```

### 离线无损盲听导出工具（`render_wav_bench.exe`）
```powershell
.\build\render_wav_bench.exe "path\to\track.wav" ".\audition_out"
```
导出等响度 32-bit Float WAV（Dry、`90°` 音乐、`90°` 视频低延迟、`135°` 全景、`7.1 → OBR`、`2.0 监听`），方便用头戴耳机盲听评估。

---

## 目录结构

```text
SpatialStage/
├── src/
│   ├── dsp/         # 纯 C++20 核心 DSP（3OA 上混器、OBR 渲染池、LR4 分频、10 段 EQ、音量均衡与安全限幅）
│   ├── audio/       # WASAPI 共享/RAW 桥接、漂移 ASRC、应用路由与会话守卫
│   └── app/         # DirectX 11 + Dear ImGui 现代桌面界面、HDR 风格 OSD、全局热键与配置持久化
├── tools/           # 看门狗 spatial_watchdog、等响度标定 calibrate_modes、离线试听 render_wav_bench
├── tests/           # 确定性 DSP 与 Audio Bridge 回归测试
├── paper/           # 10 页英文技术论文 LaTeX 源码、PDF、实测数据表与采集脚本
├── patches/         # AOMedia OAR/OBR MSVC C++20 与 3OA-only 精简补丁
├── scripts/         # 第三方依赖固定版本拉取脚本 setup_deps.ps1
└── docs/            # 架构设计、声学第一性原理调研与验收归档
```

---

## 开源协议与致谢

- 本项目本体采用 **[MIT License](LICENSE)** 开源。
- 第三方组件协议与声明见 [`THIRD_PARTY_LICENSES.txt`](THIRD_PARTY_LICENSES.txt)（AOMedia OAR/OBR BSD-3 Clear + AOM Patent 1.0、Dear ImGui MIT、Eigen MPL-2.0 only、Abseil Apache-2.0、PFFFT BSD-like，零 GPL/AGPL 代码，零专有 SDK）。

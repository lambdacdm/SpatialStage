# SpatialStage

**让普通耳机立刻拥有自然、干净、定位清晰的空间环绕声**（同时支持物理 5.1/7.1 家庭影院音箱）。

无需折腾专业宿主软件（DAW）或复杂的音频路由，打开 Spotify、浏览器、本地播放器或游戏就能直接用——完全免费、原生 C++20 编写、低占用、免安装解压即用。

> **立即下载**：前往 [Releases 页面](https://github.com/lambdacdm/SpatialStage/releases) 下载最新 Windows x64 便携压缩包（`SpatialStage-v*.zip`），解压后运行 `SpatialStage.exe` 即可。

---

## 它能给你带来什么？

- **声音更开阔，同时干净自然不发糊**：把耳机里原本挤在头中的普通双声道立体声，自然展开到开阔的真实听音空间里——主唱人声与低音稳在正前方，伴奏和空间氛围环绕四周，没有传统环绕软件常见的水声毛刺、发闷或高频刺耳。
- **看电影、打游戏方向感鲜明**：侧方声源清晰锐利，支持 **9.3 ms 低延迟**音画同步模式；遇到原生输出 5.1 / 7.1 的游戏时自动无损接入多声道渲染，不用来回切换配置。
- **只处理你想听的软件，不干扰语音通话**：支持按应用单独勾选（如 Spotify、浏览器、视频播放器），也可以一键全局应用；Discord、微信、QQ、腾讯会议等语音软件自动白名单直通，绝不把人声通话变味。
- **不怕折腾、绝不失声**：内置独立崩溃恢复看门狗（空闲 `0%` CPU），哪怕异常退出也会毫秒级恢复系统默认播放路由。
- **贴心的日常听音工具**：
  - 全局快捷键 **`Win + Alt + V`** + Win11 风格右侧悬浮提示，随时**等响度无咔哒**对比原声与环绕声；
  - 内置 10 段图示 EQ（支持导入 AutoEq PEQ `.txt` 耳机调音文件）与音量调节器；
  - 实时声场能量极坐标圆图，直观看到声音分布在四周的方位；
  - 支持「**耳机空间音效**」与「**家庭影院**」（物理 5.1 / 7.1 音箱）双模式一键切换。

---

## 三步快速上手（Windows 10 / 11）

### 第 1 步：下载解压
从 [Releases](https://github.com/lambdacdm/SpatialStage/releases) 下载 `SpatialStage-v*-win64.zip` 并解压到任意文件夹（绿色免安装）。

### 第 2 步：安装轻量虚拟声卡（仅首次需要，免费）
安装 [VB-CABLE](https://vb-audio.com/Cable/) 或 [Voicemeeter](https://vb-audio.com/Voicemeeter/) 任选其一，然后做一次常驻配置（之后听歌、看片、打游戏都不用再动）：
1. 打开 `SpatialStage.exe`，点击底部「**声音面板**」打开 Windows 声音设置；
2. 选中虚拟通道（如 `CABLE Input` 或 `Voicemeeter Input`）→「**配置**」→ 选择 **7.1 环绕声**；
3. 点「**属性 → 高级**」→ 默认格式设为 **24 位，48000 Hz**。

> **小提示**：建议在 Windows 声音设置中关闭你物理耳机的“空间音效（Windows Sonic / Dolby）”和“音频增强”，避免双重环绕叠加影响音质。

### 第 3 步：开始体验
1. 在 SpatialStage 中选择你的物理耳机输出设备；
2. 去「**应用**」勾选想开启环绕的软件（如 `Spotify.exe`），或直接打开「**一键全局应用**」（也可在主界面直接打开「**全局应用**」）；
3. 随时按 **`Win + Alt + V`** 对比原声与空间环绕效果。

### 场景预设
| 使用场景 | 默认设置 | 听感特点 |
|---|---|---|
| **日常听歌** | 音乐预设（`135°` 全景 / 音乐平衡档） | 声场开阔包围，人声稳居中前，音色还原度最高 |
| **电影 / 剧集 / 视频** | 电影预设（`90°` / 低延迟 `9.3ms`） | 左右方向感极强，对白居中清晰，音画严丝合缝 |
| **立体声 / 原生 5.1/7.1 游戏** | 游戏预设（`90°` / 竞技定位或 3A 沉浸；原生多声道自动直通） | 定位干脆无额外上混延迟，原生 7.1 时自动展开重低音与侧后方调节 |
| **5.1 / 7.1 物理音箱** | 顶栏下方切换至「**家庭影院**」模式 | 自动绕过耳机 HRTF，精准输出物理多声道与 LFE |

---

## 常见问题

- **支持哪些耳机？** 任何普通有线、蓝牙、头戴或入耳式耳机都可以直接用，无需专用硬件。
- **退掉软件或者崩溃后，电脑会不会没声音？** 不会。退出时会自动还原所有应用的播放路由，且同目录的 `spatial_watchdog.exe` 会在异常退出时立即兜底恢复。
- **资源占用高吗？** 极轻。实时音频线程零堆内存分配，内置运行时 AVX2/FMA 与无序 PFFFT 优化，主流处理器上全功能开启仅占单核约 **`2.25%`** CPU，玩大型游戏几乎完全无感。

---

## 技术架构与配套论文（面向进阶玩家与音频工程师）

如果你关心底层声学算法与客观测量数据，可以阅读随仓库附带的 **10 页英文技术论文**：
- 论文 PDF：[SpatialStage FP12: Phase-Preserving Orthogonal Stereo-to-Ambisonics Upmixing Co-Designed with Open Binaural Rendering (`paper/spatialstage_fp12.pdf`)](paper/spatialstage_fp12.pdf)
- 全部实测数据与复现脚本位于 [`paper/`](paper/)。

### 三层第一性原理引擎架构（**SpatialStage FP12** · `WideStage3OA` / `WideStage71OBR`）
FP12 彻底告别了传统频域级联减法上混的水声毛刺，也绕开了沉重 ERB 协方差矩阵模糊瞬态与固定被动矩阵反相发虚的缺陷：

1. **Layer 1（保相正交信号分解）**：
   - $2\times$ 零填充对称 Hann WOLA 精确线性卷积（音乐平衡档 `16× OLA / 20.00 ms`；低延迟 `9.3ms` 档 `8× OLA`；高解析 `40ms` 档）；
   - 每频点 `50 ms` 协方差追踪 + $C^1$ 反相保护中置提取 + 后弧门控二次中置剥离 + **Gram–Schmidt / Wiener 单边正交基**（$L_\perp = L - \beta_L R$）：单声源零相位畸变，居中人声与侧向乐器并发时干净扣净侧向串音，漫射环境声零交叉污染。
2. **Layer 2（三锚点勾股等功率扫角 + 精确 $7\times 7$ SN3D 声功率守恒）**：
   - 连续三锚点球面投影与 **$58^\circ + 90^\circ$ 双锚点漫射填坑**（消除 $90^\circ$ 附近 `1–2 kHz` 频响凹坑），配合精确全 3D $7\times 7$ SN3D 声功率格拉姆归一化（$c_3 = 176/105$）与前景门控等响度氛围调节；
   - **`<80 Hz` 相位对齐立体声低频直达**（$c=0.15$ 温和串音护栏，防止宽立体声低音塌陷与单耳撕裂）+ **`2.0 ms` 前瞻 4× 超采样 Q28 零过冲真峰值限幅器**（全 10 首测试母带 `0` 处硬削波）。
3. **Layer 3（渲染器物理边界协同层）**：
   - **耳机双耳渲染（AOMedia OBR v2 3OA MagLS KU100）**：启动时直接从当前听音室（`Ambient` / `Direct` / `Reverberant`）HRIR 数值自推导最优侧向峰值锚点（`58°–61°`），避开 KU100 `90°` 对侧衍射陷坑与 `135°` ITD 悬崖，兼顾 `90°` 影院严格单调定位与 `135°` 音乐后环绕包围；
   - **物理 5.1/7.1 家庭影院**：自动跳过 HRTF，对齐物理标准音箱角并支持 LFE `-10 dB` 功放校准。

### 客观基准实测速览（48 kHz，`3OAAmbient`，编译后 C++20）

| 测试维度 | Virtual 2.0 | 被动 7.1 矩阵 | 学术 Linear LS-PAE | 减法参考 7.1 (Eary) | **SpatialStage FP12 3OA** |
|---|---:|---:|---:|---:|---:|
| 7 首实曲包围感 `IACC`（越低越开阔） | `0.562` | `0.433` | `0.368` | `0.344` | **`0.297 ± 0.080`** |
| `6–10 kHz` 音色偏差（越低越保真） | `0.50 dB` | `2.17 dB` | `1.44 dB` | `3.18 dB` | **`1.60 dB`**（较减法减半） |
| 9 音调制杂音 `宽带 / >4 kHz`（越低越干净） | `-122.6 / -130.7 dB` | `-121.9 / -131.9 dB` | — | `-34.8 / -48.2 dB` | **`-78.7 / -113.8 dB`**（净胜 `+43.9 dB`） |
| 流行 `+6 dB` 摆位分离度（`ILD_hi / ITD`） | `+6.2 dB / 167 μs` | `+2.8 dB / 208 μs` | `+4.5 dB / 104 μs` | `+12.3 dB / 646 μs` | **`+13.2 dB / 729 μs`** |
| 影院 `90°` 硬左定位（严格单调） | `+6.3 dB / 313 μs` | `+3.0 dB / 521 μs` | — | `+7.1 dB / 583 μs` | **`+14.1 dB / 688 μs`** |
| 实时性能（Core Ultra 9 275HX，per-TU AVX2） | — | — | — | — | **`2.25 ± 0.02%` 单核 CPU，0 RT 堆分配** |

---

## 从源码编译（Windows x64 开发者）

依赖环境：**Visual Studio 2022（MSVC C++20）**、**CMake 3.24+**、**Ninja**、**Git**。

### 1. 一键拉取固定版本第三方依赖并应用补丁
```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\setup_deps.ps1
```
（补丁详情见 [`patches/README.md`](patches/README.md)。）

### 2. 编译 Release 成品与测试套件
在 **x64 Native Tools Command Prompt for VS 2022** 中运行：
```cmd
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DOBR_EMBED_3OA_ONLY=ON
cmake --build build -j
```

> 可选：如需在离线基准工具中编译本地对照基准引擎，可追加 `-DSPATIALSTAGE_INTERNAL_AB_BENCH=ON`（公开发行版默认关闭）。

### 3. 运行自动化验证与离线盲听导出
```powershell
.\build\dsp_tests.exe             # 17 项核心 DSP、HRIR 自推导、0 RT 堆分配与 CPU 门禁
.\build\audio_bridge_tests.exe    # ±200 ppm 时钟漂移重采样、家庭影院 7.1、会话过滤与注册表清理
.\build\calibrate_modes.exe       # 3 房间等响度标定与明暗中性检查
.\build\SpatialStage.exe --smoke-test

# 离线导出等响度 32-bit Float WAV 供耳机盲听对比
.\build\render_wav_bench.exe "path\to\track.wav" ".\audition_out"
```

---

## 目录结构

```text
SpatialStage/
├── src/
│   ├── dsp/         # 纯 C++20 核心 DSP（3OA 上混器、OBR 渲染池、LR4 分频、10 段 EQ、音量调节器与限幅）
│   ├── audio/       # WASAPI 共享/RAW 桥接、漂移重采样、应用级路由与会话守卫
│   └── app/         # DirectX 11 + Dear ImGui 界面、HDR 风格 OSD、全局热键与配置持久化
├── tools/           # 看门狗 spatial_watchdog、等响度标定 calibrate_modes、离线试听 render_wav_bench
├── tests/           # 确定性 DSP 与 Audio Bridge 自动化测试
├── paper/           # 10 页英文技术论文 LaTeX 源码、PDF、实测数据表与采集脚本
├── patches/         # AOMedia OAR/OBR MSVC C++20 与 3OA-only 精简补丁
├── scripts/         # 第三方依赖固定版本拉取脚本 setup_deps.ps1
└── docs/            # 架构设计、第一性原理调研与验收记录
```

---

## 开源协议与致谢

- 本项目本体采用 **[MIT License](LICENSE)** 开源。
- 第三方组件协议与声明见 [`THIRD_PARTY_LICENSES.txt`](THIRD_PARTY_LICENSES.txt)（AOMedia OAR/OBR BSD-3 Clear + AOM Patent 1.0、Dear ImGui MIT、Eigen MPL-2.0 only、Abseil Apache-2.0、PFFFT BSD-like、Lua MIT、libmysofa BSD-3、zlib License，零 GPL/AGPL 代码，零专有 SDK）。

# SpatialStage

**让普通耳机立刻拥有自然、干净、定位清晰的空间环绕声**（同时支持物理 5.1/7.1 家庭影院音箱）。

无需折腾专业宿主软件（DAW）或复杂的音频路由，打开 Spotify、浏览器、本地播放器或游戏就能直接用——完全免费、原生 C++20 编写、单文件便携免安装（约 **`11.4 MiB`**）、`0` 实时堆分配、极低延迟与极低占用。

> **在线试听对比**：[**戴上耳机，前往 SpatialStage 展示页（30 秒零停顿 A/B 切换）↗**](https://lambdacdm.github.io/SpatialStage/) — 同一段真实引擎渲染音频（严格对齐 `-15.5 LUFS`、时间零偏移），直接切听原声 / 传统 7.1 / SpatialStage 全景 / 物理影院大厅 / 创意工坊。  
> **立即下载**：前往 [Releases 页面](https://github.com/lambdacdm/SpatialStage/releases/latest) 下载最新 Windows x64 便携压缩包（`SpatialStage-v*.zip`），解压后运行 `SpatialStage.exe` 即可。

![SpatialStage 主界面：135° 空间声场与虚拟房间控制](docs/images/ui_soundstage.webp)

---

## 界面预览

| 空间创意工坊（3D 穹顶 + AI 两步脚本） | Pro-Q 16 段均衡与 8,849 款耳机校准 |
| :---: | :---: |
| ![空间创意工坊界面](docs/images/ui_workshop.webp) | ![Pro-Q 均衡与耳机优化界面](docs/images/ui_equalizer.webp) |
| **1 分钟左右耳听觉校准与实测多耳模 / `.sofa`** | **按应用路由与低延迟实时诊断** |
| ![个人听觉校准与多耳模界面](docs/images/ui_hearing.webp) | ![应用路由与音频诊断界面](docs/images/ui_apps.webp) |

---

## 核心特性（v1.8.0）

### 1. 干净、开阔、零毛刺的 3OA 空间上混与多声道直通
- **SpatialStage FP12 三阶声场引擎**：把耳机里原本挤在头中的双声道立体声自然展开到真实空间——主唱与低音稳在正前方，伴奏和空间氛围环绕四周，无传统减法环绕软件的水声毛刺、发闷或高频刺耳；
- **原生 5.1 / 7.1 游戏与影视无损直通**：检测到游戏/播放器输出原生多声道时自动切换无损多声道渲染，免除多余上混延迟，并支持低音炮 LFE 干声直达与侧后方平衡微调；
- **极速低延迟 WASAPI 桥接（44.1 – 192 kHz 自适应）**：自动跟随物理 DAC 原生采样率（支持 44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz），支持低抖动短缓冲共享/独占输出——原生 7.1 独占端到端约 **`18–22 ms`**，共享模式约 **`25–31 ms`**；
- **按应用路由 + 游戏自动识别 + 语音白名单**：支持按软件单独勾选或一键全局应用，自动为不同游戏切换专属预设；Discord、微信、QQ、腾讯会议等语音软件自动直通不染色；内置独立崩溃恢复看门狗（空闲 `0%` CPU），退出或异常终止毫秒级恢复默认播放路由。

### 2. 真实实测多耳模、个人 `.sofa` 与物理大厅距离渲染
- **4 套内置真耳模型 + 自定义 `.sofa` / HeSuVi WAV**：
  - 默认 **OBR KU100**（AOMedia/Google Open Binaural Renderer 3OA MagLS）；
  - 内置 3 套经漫射场等响均衡的开源实测 HRIR：**MIT KEMAR**、**SADIE II H20（真人头）**、**SADIE II D2（头躯模型）**，同时支持 3OA 球谐与 14 声道离散双耳渲染；
  - 原生加载 **AES69 `.sofa`** 个人 HRTF 文件（内置 3OA MagLS 实时编译）以及 **HeSuVi 14ch WAV**；
- **三档物理空间与连续听音距离（`0.8 – 10.0 m`）**：支持 **听音室 / 商业影院 / 交响音乐厅** 三档零延迟两级分区卷积大厅，统一打通全部 3OA 内置耳模与个人 3D `.sofa`，兼顾近场直达清晰度与宏大空间外化感。

### 3. 三层正交耳机优化与 Pro-Q 调音工作台
- **AutoEq 8,849 款离线耳机校准库**：内嵌 LZ4 压缩数据库，零联网毫秒级检索，提供 **HD 650 经典监听 / Harman 哈曼流行 / Flat 漫射场平直** 三种目标曲线；
- **Pro-Q 风格 16 段交互参量均衡器**：可视化频响画布直接拖拽调频/增益、滚轮调 Q 值、支持一键预设库与 **WYSIWYG 自动等响度补偿**（调 EQ 不因音量变化误判好坏）；
- **个人左右耳听觉校准（ISO 8253-1）**：内置 6 频段左右耳听阈测听向导，自动补偿个人左右耳微弱听感差异，把偏移的结像重新拉回正中（测听时自动隔离外部 EQ 与前置增益确保准确安全）。

### 4. 空间创意工坊（14 款精选音效 + AI 自然语言共创）
- 与「音乐 / 电影 / 游戏 / 自定义」完全平级的独立场景，内置 **14 款精选 3D 音效**（双箱绕头 8D、山谷回音、多普勒飞掠、鼓点罗盘、ASMR、教堂穹顶/密室、立体螺旋、7.1 全景旋转、隔壁放歌、桌角收音机、楼下重低音等），配备 3D 穹顶声源雷达与可记忆参数滑块；
- **两步 AI 创意工作流**：用自然语言写下你想要的空间脑洞 → 复制提示词发给任意 AI → 粘贴返回的沙盒 Lua 脚本即可零重启实时试听并保存为个人预设（内置严格指令预算与零 RT 内存分配沙盒，静音自动进入 `0 FPS` 休眠）。

### 5. 贴心日常体验与轻量工程表现
- 全局快捷键 **`Win + Alt + V`** + 右侧悬浮 OSD，支持 **`2.0 ms` 超低延迟直通休眠**与无咔哒等响度 A/B 对比（关环绕后零多余 DSP 延迟）；
- 启动预烘焙 6 档标准采样率 0-ULP 标定表，核心引擎冷启动 **`~2 ms`**，未启用模块按需懒分配零常驻内存，界面静态与静音创意工坊自动真 `0 FPS` 休眠；
- 支持「**耳机空间音效**」与「**家庭影院**」（物理 5.1 / 7.1 音箱，支持 LFE `-10 dB` 功放对齐）一键切换。

---

## 三步快速上手（Windows 10 / 11）

### 第 1 步：下载解压
从 [Releases](https://github.com/lambdacdm/SpatialStage/releases) 下载 `SpatialStage-v*-win64.zip` 并解压到任意文件夹（绿色免安装）。

### 第 2 步：安装轻量虚拟声卡（仅首次需要，免费）
安装 [VB-CABLE](https://vb-audio.com/Cable/) 或 [Voicemeeter](https://vb-audio.com/Voicemeeter/) 任选其一，然后做一次常驻配置（之后听歌、看片、打游戏都不用再动）：
1. 打开 `SpatialStage.exe`，点击底部「**声音面板**」打开 Windows 声音设置；
2. 选中虚拟通道（如 `CABLE Input` 或 `Voicemeeter Input`）→「**配置**」→ 选择 **7.1 环绕声**；
3. 点「**属性 → 高级**」→ 默认格式建议与你的物理耳机/DAC 采样率一致（如 **24 位，48000 Hz** 或 **96000 Hz**；SpatialStage 会自动适配 `44.1 – 192 kHz`）。

> **小提示**：建议在 Windows 声音设置中关闭你物理耳机的“空间音效（Windows Sonic / Dolby）”和“音频增强”，避免双重环绕叠加影响音质。

### 第 3 步：开始体验
1. 在 SpatialStage 中选择你的物理耳机输出设备；
2. 去「**应用**」勾选想开启环绕的软件（如 `Spotify.exe`），或直接打开「**全局应用**」；
3. 随时按 **`Win + Alt + V`** 极速无咔哒切换原声直通（`2.0 ms`）与空间环绕对比。

### 五大平级场景预设
| 场景 | 默认设置 | 听感特点 |
|---|---|---|
| **音乐** | `135°` 全景 / 音乐平衡档 | 声场开阔包围，主唱稳居中前，音色还原度最高 |
| **电影** | `90°` / 商业影院 / 低延迟 `9.3 ms` | 左右方向感锐利，对白居中清晰，影厅空间纵深感真实 |
| **游戏** | `90°` / 竞技低延迟（支持按游戏自动记忆） | 定位干脆无拖尾，原生 5.1/7.1 游戏自动无损直通 |
| **自定义** | 完全开放全部声学、空间与距离参数 | 自由搭配耳模、物理大厅、距离与高解析档位 |
| **创意工坊** | 14 款精选 3D 音效 + AI 脚本沙盒 | 一键体验 8D 绕头、山谷回音、ASMR、鼓点罗盘等创意声场 |
| **物理 5.1/7.1 音箱** | 顶栏下方切换至「**家庭影院**」模式 | 自动绕过耳机 HRTF，精准输出物理多声道与 LFE |

---

## 常见问题

- **支持哪些耳机与声卡？** 任何有线、蓝牙、头戴、入耳式耳机及 `44.1 – 192 kHz` USB DAC 均可直接使用，内置 8,849 款 AutoEq 型号一键校准。
- **关闭软件或崩溃后，电脑会不会没声音？** 不会。退出时自动还原所有应用的播放路由，且同目录 `spatial_watchdog.exe` 会在异常退出时立即兜底恢复。
- **资源占用高吗？** 极轻。实时音频线程 `0` 堆分配，运行时按 CPU 自动派发 AVX2/FMA 与无序 PFFFT，主流处理器上全功能 3OA 渲染仅占单核约 **`2.0–2.25%`** CPU，关闭环绕直通休眠时低至 **`0.1%`**，界面静止与静音时 `0 FPS` 零 GPU 占用。

---

## 技术架构与配套论文（面向进阶玩家与音频工程师）

如果你关心底层声学算法与客观测量数据，可以阅读随仓库附带的 **10 页英文技术论文**：
- 论文 PDF：[SpatialStage FP12: Phase-Preserving Orthogonal Stereo-to-Ambisonics Upmixing Co-Designed with Open Binaural Rendering (`paper/spatialstage_fp12.pdf`)](paper/spatialstage_fp12.pdf)（源码见 [`paper/spatialstage_fp12.tex`](paper/spatialstage_fp12.tex)）
- 全部实测数据与复现脚本位于 [`paper/`](paper/)。

> **比特精确承诺**：自 `v1.1.0` 发布论文以来，所有后续版本（直至 `v1.8.0`）在默认 `OBR KU100` 听音室正常听歌路径下，均通过自动化回归验证与 FP12 核心保持 **`0.000e+00`（逐样本比特精确一致）**。

### 三层第一性原理引擎架构（**SpatialStage FP12** · `WideStage3OA` / `WideStage71OBR`）
FP12 彻底告别了传统频域级联减法上混的水声毛刺，也绕开了沉重 ERB 协方差矩阵模糊瞬态与固定被动矩阵反相发虚的缺陷：

1. **Layer 1（保相正交信号分解）**：
   - $2\times$ 零填充对称 Hann WOLA 精确线性卷积（音乐平衡档 `16× OLA / 20.00 ms`；低延迟 `9.33 ms` 档 `8× OLA`；高解析 `40.00 ms` 档）；
   - 每频点 `50 ms` 协方差追踪 + $C^1$ 反相保护中置提取 + 后弧门控二次中置剥离 + **Gram–Schmidt / Wiener 单边正交基**（$L_\perp = L - \beta_L R$）：单声源零相位畸变，居中人声与侧向乐器并发时干净扣净侧向串音，漫射环境声零交叉污染。
2. **Layer 2（三锚点勾股等功率扫角 + 精确 $7\times 7$ SN3D 声功率守恒）**：
   - 连续三锚点球面投影与 **$58^\circ + 90^\circ$ 双锚点漫射填坑**（消除 $90^\circ$ 附近 `1–2 kHz` 频响凹坑），配合精确全 3D $7\times 7$ SN3D 声功率格拉姆归一化（$c_3 = 176/105$）与前景门控等响度氛围调节；
   - **`<80 Hz` 相位对齐立体声低频直达**（$c=0.15$ 温和串音护栏，防止宽立体声低音塌陷与单耳撕裂）+ **`2.0 ms` 前瞻 4× 超采样 Q28 零过冲真峰值限幅器**（全 10 首测试母带 `0` 处硬削波）。
3. **Layer 3（渲染器物理边界协同 + 统一多耳模大厅渲染）**：
   - **默认 OBR 3OA KU100 与多耳模统一管线**：启动时直接查表（0-ULP 预烘焙 6 档标准采样率标定）获取各房间最优侧向峰值锚点（`58°–61°`），避开 KU100 `90°` 对侧衍射陷坑与 `135°` ITD 悬崖；切换至 MIT KEMAR / SADIE H20 / SADIE D2 / 个人 `.sofa` 或商业影院/交响音乐厅时，无缝切入零延迟两级分区卷积 `AdjustableRoom3OADecoder`（全房间 BS.1770 等响度误差 `≤ 0.32 dB`）；
   - **物理 5.1/7.1 家庭影院**：自动跳过 HRTF，对齐物理标准音箱角并支持 LFE `-10 dB` 功放校准。

### 客观基准实测速览（48 kHz，`3OAAmbient`，编译后 C++20，与论文表 3 / 表 6 / 图 3 严格一致）

| 测试维度 | Virtual 2.0 | 被动 7.1 矩阵 | 学术 Linear LS-PAE | 减法参考 7.1 (Eary) | **SpatialStage FP12 3OA** |
|---|---:|---:|---:|---:|---:|
| 7 首实曲包围感 `IACC`（越低越开阔） | `0.562` | `0.433` | `0.368` | `0.344` | **`0.297 ± 0.080`** |
| `6–10 kHz` 音色偏差（越低越保真） | `0.50 dB` | `2.17 dB` | `1.44 dB` | `3.18 dB` | **`1.60 dB`**（较减法减半） |
| 9 音调制杂音 `宽带 / >4 kHz`（越低越干净） | `-117.2 / -126.3 dB` | `-116.8 / -127.8 dB` | `-111.0 / -121.9 dB` | `-34.8 / -39.1 dB` | **`-78.7 / -113.8 dB`**（净胜 `+43.9 / +74.7 dB`） |
| 流行 `+6 dB` 摆位分离度（`ILD_hi / ITD`） | `+5.0 dB / 104 μs` | `+2.8 dB / 292 μs` | `+4.5 dB / 104 μs` | `+12.3 dB / 646 μs` | **`+13.2 dB / 729 μs`** |
| 影院 `90°` 硬左定位（严格单调） | `+11.0 dB / 313 μs` | `+2.3 dB / 521 μs` | `+11.4 dB / 688 μs` | `+9.5 dB / 583 μs` | **`+14.1 dB / 688 μs`** |
| 实时性能（Core Ultra 9 275HX，per-TU AVX2） | — | — | — | — | **`~2.0–2.25%` 单核 CPU，0 RT 堆分配** |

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
.\build\dsp_tests.exe             # 35 项全量 DSP 门禁（FP12、0 RT 堆分配、多耳模/SOFA、物理大厅、44.1-192k、工坊、AutoEq、5态直通、0-ULP 标定表）
.\build\dsp_tests.exe --filter testStep3   # 支持按关键字局部运行单测
.\build\audio_bridge_tests.exe    # 多采样率漂移重采样、低延迟水位与自适应退避、家庭影院 7.1、AutoEq LZ4、配置迁移与注册表清理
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
│   ├── dsp/         # 纯 C++20 零 OS/UI 依赖核心 DSP（FP12 3OA、OBR 0-ULP 标定池、实测多耳模、.sofa 3OA MagLS、物理大厅两级卷积、三层 EQ、工坊 Lua 沙盒）
│   ├── audio/       # 44.1-192 kHz WASAPI 共享/独占低延迟桥接、Kaiser 漂移重采样、应用路由、热插拔与会话守卫
│   ├── platform/    # Win32 RCDATA 二进制资产启动注册（与纯 C++20 spatial_dsp 严格解耦）
│   └── app/         # DirectX 11 + Dear ImGui 界面、Pro-Q 画布、3D 工坊穹顶、OSD、热键与原子配置存储
├── assets/          # AutoEq LZ4 耳机库、无损差分+zlib 物理大厅资产（.zbin）与单 RC 资源清单
├── tools/           # 看门狗 spatial_watchdog、等响度标定 calibrate_modes、离线试听 render_wav_bench、离线资产烘焙工具
├── tests/           # 5 分片确定性 DSP 测试集（35 项）与 Audio Bridge 自动化测试
├── paper/           # 10 页英文技术论文 LaTeX 源码、PDF、实测数据表与采集脚本
├── patches/         # AOMedia OAR/OBR MSVC C++20 与 3OA-only 精简补丁
├── scripts/         # 依赖拉取 setup_deps.ps1 与离线资产打包脚本
└── docs/            # 界面截图（images/）、架构设计、第一性原理调研、性能规划与验收账本
```

---

## 开源协议与致谢

- 本项目本体采用 **[MIT License](LICENSE)** 开源。
- 第三方组件与公开声学数据集协议及完整署名见 [`THIRD_PARTY_LICENSES.txt`](THIRD_PARTY_LICENSES.txt)：
  - 运行时与构建组件：AOMedia OAR/OBR（BSD-3 Clear + AOM Patent 1.0）、Dear ImGui（MIT）、Eigen（MPL-2.0 only）、Abseil（Apache-2.0）、PFFFT（BSD-like）、Lua 5.4.7（MIT）、libmysofa HDF5 子集（BSD-3）、zlib（zlib License）、LZ4（BSD-2）；
  - 公开声学数据：AutoEq 耳机频响数据库（MIT）、MIT Media Lab KEMAR HRTF（1994 署名许可）、University of York SADIE II H20 & D2（Apache-2.0）。全仓库零 GPL/AGPL 代码，零专有 SDK。

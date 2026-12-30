# SpatialStage

**给 Windows 的开源空间环绕声**（支持普通耳机，也支持物理 5.1/7.1 音箱）。

戴上耳机，便可实时感受顶尖的环绕空间音频，让声音走出头中。内置创意工坊，只需自然语言，随时随地将声音修改到你想要的样子。还自带 8,849 款耳机校准、个人左右耳测听和影院/音乐厅房间。免费，MIT 开源，解压直接用（约 11 MB）。

> **在线试听**：[**戴上耳机，在线切着听对比 ↗**](https://lambdacdm.github.io/SpatialStage/) — 网页里放了 3 段软件实录音频（已拉平响度），直接切换对比原声、传统 7.1、SpatialStage 全景、影院/音乐厅和创意工坊。  
> **下载使用**：前往 [Releases 页面](https://github.com/lambdacdm/SpatialStage/releases/latest) 下载最新的 Windows x64 便携压缩包（`SpatialStage-v*.zip`），解压点开 `SpatialStage.exe` 即可。

![SpatialStage 主界面：135° 空间声场与虚拟房间控制](docs/images/ui_soundstage.webp)

---

## 界面预览

| 空间创意工坊（3D 穹顶 + AI 写音效） | Pro-Q 均衡与 8,849 款耳机校准 |
| :---: | :---: |
| ![空间创意工坊界面](docs/images/ui_workshop.webp) | ![Pro-Q 均衡与耳机优化界面](docs/images/ui_equalizer.webp) |
| **1 分钟左右耳校准与实测耳模 / `.sofa`** | **按应用开启与实时诊断** |
| ![个人听觉校准与多耳模界面](docs/images/ui_hearing.webp) | ![应用路由与音频诊断界面](docs/images/ui_apps.webp) |

---

## 主要功能

### 1. 干净、开阔的空间环绕声
- **听歌不糊、没水声**：把原本挤在头中的双声道自然铺开，主唱和鼓点稳在正前方，伴奏和氛围环绕四周，没有传统虚拟环绕那种人声发空、高频毛糙的听感；
- **影院和交响音乐厅**：除了默认听音室，还可以一键切到影院或交响音乐厅，听音距离在 `0.8 – 10 米` 之间随便拉；
- **游戏低延迟，语音不变声**：遇到输出原生 5.1/7.1 的游戏会自动走低延迟直通（独占约 `18–22 ms`）；支持只勾选特定软件，也可以一键全局开启，微信、Discord、QQ、腾讯会议默认直通不加环绕；
- **随时切回原声，不怕静音**：按 **`Win + Alt + V`** 瞬间切回原声对比；软件退出或意外关闭时，后台恢复程序会立刻还原系统声音。

### 2. 空间创意工坊（14 个内置音效 + 用大白话让 AI 写音效）
- 内置 **14 个做好的 3D 音效**：双箱 8D 绕头、山谷回音、多普勒穿越、节拍罗盘、ASMR、教堂穹顶与消声密室、3D 螺旋、7.1 旋转、隔壁放歌、校园广播、楼下重低音等；
- **不会写代码也能玩**：用大白话写下你想要的效果 → 复制提示词发给手头的 AI（ChatGPT / DeepSeek / Claude / Gemini 都行）→ 把返回的脚本贴回来，声源立刻在 3D 穹顶上动起来，滑块参数调完自动记住。

### 3. 耳机校准、听觉平衡与多耳模（不用再单独装 Equalizer APO）
- **8,849 款离线耳机校准库**：搜型号一键套用 **HD 650 / 哈曼 / 扩散场** 曲线；
- **16 段 Pro-Q 均衡画布**：直接拖点调频调增益、滚轮调 Q 值，自带自动音量平衡，不会因为声音变大误以为调好了；
- **1 分钟左右耳听觉校准**：总觉得人声稍微偏左或偏右？跑一遍 6 频段测试自动把人声拉回正中（仅做听感平衡，非医疗建议）；
- **4 套实测耳模 + 个人 `.sofa`**：内置 **OBR KU100、MIT KEMAR、SADIE II H20 / D2**，也支持导入个人 `.sofa` 和 HeSuVi WAV，全部都能切影院和音乐厅。

---

## 怎么上手（Windows 10 / 11）

1. **下载解压**：从 [Releases](https://github.com/lambdacdm/SpatialStage/releases/latest) 下最新的 `SpatialStage-v*-win64.zip`，解压到任意目录，打开 `SpatialStage.exe`。
2. **装一次免费虚拟声卡**（仅首次需要）：装 [VB-CABLE](https://vb-audio.com/Cable/) 或 [Voicemeeter](https://vb-audio.com/Voicemeeter/) 任选其一。如果玩原生 7.1 游戏，在软件里点「声音面板」把虚拟通道配置成 **7.1 环绕声**。
   > 小提示：建议在 Windows 声音设置里关掉物理耳机自带的“空间音效（Windows Sonic / Dolby）”和“音频增强”，避免两套环绕叠加。
3. **开始听**：选好你的耳机，去「**应用**」勾选要开的软件（或直接开「**全局应用**」），随时按 **`Win + Alt + V`** 对比原声。

### 场景预设一览
| 场景 | 适合用途 |
|---|---|
| **音乐** | 日常听歌（默认 `135°` 全景），人声居中、乐器开阔 |
| **电影** | 看剧看片（默认 `90°` + 商业影院），对白清楚、影厅感强 |
| **游戏** | 定位干脆低延迟，支持按游戏自动记预设，原生 5.1/7.1 自动直通 |
| **自定义** | 开放全部声场、房间、距离和耳模参数自由搭配 |
| **创意工坊** | 14 个好玩的 3D 音效 + AI 脚本即贴即听 |
| **家庭影院** | 顶部可切物理 5.1/7.1 音箱模式，自动跳过耳机 HRTF |

---

## 常见问题

- **支持什么耳机和声卡？** 有线、蓝牙、头戴、入耳式耳机和 `44.1 – 192 kHz` USB 声卡都能直接用。
- **关闭或崩溃会不会导致电脑没声音？** 不会。退出自动还原路由，同目录的 `spatial_watchdog.exe` 也会在异常退出时立刻恢复系统默认输出。
- **占性能吗？** 很轻。主流 CPU 上开全功能环绕单核占用约 `2%`，关闭环绕休眠约 `0.1%`，窗口静止时不刷 GPU。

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

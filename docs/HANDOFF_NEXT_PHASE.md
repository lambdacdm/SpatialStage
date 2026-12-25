# SpatialStage — 跨会话开发交接总索引（v1.0.0 → Phase 2 路线图）

> **当前已发布基线**：`v1.0.0`（`FP11.3`，GitHub Releases 全自动构建已绿灯上线）  
> **目标读者**：接手下一阶段开发的新对话 AI / 开发者。请优先阅读本文档，再按需深入下方各专题归档。

---

## 1. 历史讨论与科研成果全量索引（按重要程度排序）

所有核心讨论、需求边界、实测数据与路线结论均已永久归档在 `docs/` 与 `paper/`：

1. **[`docs/atmos_matrix_and_flfr_research.md`](atmos_matrix_and_flfr_research.md)**（**下一阶段核心蓝图**）
   - 对标 Apple Music 正规杜比全景声（Native Dolby Atmos）的 **6 大听感支柱量化评估**（当前 `4.8–5.2 / 10`；静态耳机纯渲染 `5.5–6.0 / 10`；已反超 Apple `Spatialize Stereo` `115–130%`）；
   - **三优先级突破路线图**（见下文第 2 节）；
   - 固定 LTI 矩阵路线（HeSuVi / Trifield / 全通去相关）秩-2 数学墙实证（已确认全面劣于 FP11.2/FP11.3，不作为主力路线）；
   - FP11.3 修复 FL/FR 前场厚度（残差 Blumlein 129 点查表 + 2D 水平 Voronoi 弥散权重）与 32 扇区 3OA `max-rE` 连续雷达的完整验收数据。
2. **[`docs/requirements_and_fp11_2_plan.md`](requirements_and_fp11_2_plan.md)**（**用户全部需求 R1–R8 与 10 条实测案例库**）
   - 完整列出用户的 8 条硬需求（R1 极宽分离、R2 电影强定位、R3 零伪音不刺耳、R4 微偏口播稳居正前、R5 135° 后环绕包裹、R6 等响中性、R7 耳机+影院极简架构、R8 学术严谨留档）；
   - 完整记录 10 条真实世界测试音频的声学特征（商业流行、自制母带、Suno AI 预反相、清唱单声道、UP 主房间口播、Pink Floyd《Money》硬左右后绕前奏）及 6 项合成探针。
3. **[`docs/fp11_lowdin_orthogonal_research.md`](fp11_lowdin_orthogonal_research.md)** & **[`docs/first_principles_research.md`](first_principles_research.md)**
   - FP11.x 第一性原理数学推导：无偏 MVDR、Citardauq Löwdin 对称正交分解、柯西-施瓦茨超额相干门控、前场斜率不变 Blumlein 凸圆弧、HRIR 自推导侧/后锚点与 16×16 粉红双耳 Gram 矩阵拉伸等响度。
4. **[`docs/requirements_and_decisions.md`](requirements_and_decisions.md)** & **[`docs/research_notes.md`](research_notes.md)**
   - 早期演进决策记录（WASAPI/Voicemeeter 路由稳定性、看门狗防失声、OBR KU100 `±90°` 相位陷坑与 `135°` ITD 悬崖实测）。
5. **[`paper/spatialstage_fp11_2.pdf`](../paper/spatialstage_fp11_2.pdf)** & **[`paper/spatialstage_fp11_2.tex`](../paper/spatialstage_fp11_2.tex)**
   - 与当前代码（FP11.3）完全同步的 10 页英文双栏论文（在 WSL 下 `pdflatex` 零警告编译），实测采集脚本位于 `paper/scripts/`。

---

## 2. 下一阶段核心进阶路线（逼近 Apple Music 杜比全景声：5.0 → 8.3 成）

> **音频 AI 延迟物理结论（已讨论确认）**：图像 DLSS 可在单帧内并行超分实现亚毫秒延迟；音频是 1D 时域波，人声/乐器基频与谐波分离依赖 STFT 帧长与未来帧上下文（香农/不确定性因果制约），无法做到零延迟。因此最优架构是**双轨自动切换**：**看电影/打游戏锁定 `9.3 ms` 纯 DSP**；**纯听 Spotify/本地音乐启用 `92–250 ms` 流式 AI 分轨**（仅表现为切歌慢 0.1–0.25 秒，连续播放体感零延迟）。

### 🥇 第一优先（最高 ROI，纯 DSP 3D 补完：`5.0 → 6.5 ~ 7.0` 成，零增延迟）
1. **瞬态/稳态分离 + 独立漫射 `.4` 穹顶层**：
   - 瞬态（鼓点、弹拨、咬字）牢牢锚定在水平面保冲击力与清晰定位；
   - 仅将漫射稳态尾音经稀疏 **Velvet-Noise 去相关器** 编码至 **`+35° ~ +45°` 顶置四通道**（直接复用现有 OBR 3OA 闲置垂直球谐通道 `ACN 2,5,6,7,10,11,12,13,14`，几乎不涨 CPU 占用）。
2. **Layer 3 接入个人 `.sofa` HRTF（`libmysofa` + MagLS）**：
   - 在现有 Layer 3 物理耦合层开放自定义 `.sofa` 载入（支持 SONICOM / Mesh2HRTF / Impulcifer），并沿用现有的 HRIR 自动锚点与 $W_{\text{DF}}(f)$ 自推导逻辑，实现零硬编码适配任意个人 HRTF。
3. **3OA Wigner-D 球谐头部追踪**：
   - 利用 3OA 天然旋转不变性在球谐域做 Wigner-D 矩阵旋转（`< 0.2% CPU`, `0 ms` 音频延迟）；
   - 传感器建议接入 `60/120 fps` 摄像头或低成本 IMU（BNO085 / ICM-42688），将端到端运动-声音延迟压在 **`< 30–40 ms`**（避开 30fps 普通摄像头 `65–120 ms` 拖影）。

### 🥈 第二优先（唯一突破双声道香农天花板的质变：`6.8 → 7.5 ~ 8.3` 成）
- **音乐专属流式 AI 分轨 + FP11.3 残差守恒 3D 对象引擎**：
  - **Phase 2a（最低风险先落地）**：采用 **`Band-SCNet`（Interspeech 2025，`2.59M` 参数，因果 `92 ms` 延迟，MUSDB18-HQ `7.79 dB SDR`，单核 CPU `RTF = 0.478` 无需独显）**，先只做「**AI 独立锚定主唱人声（单轨 SDR `9+ dB`）+ 伴奏交给 FP11.3 放开 3D 展开 + 严格残差能量守恒 $X_{\text{res}} = X_{\text{in}} - \sum \hat{S}_i$**」；
  - **Phase 2b（进阶完整 4 轨 3D 对象）**：`200–250 ms` 前瞻 4 轨（`Vocals / Drums / Bass / Other`）各自独立 3D 球面编码（RTX 3060/4060+ 或轻量 ONNX/DirectML 加速），视频与游戏模式自动回落至 `9.3 ms` 纯 DSP。

### 🥉 第三优先（精细抛光，逼近 2.0 音源理论极限 `~8.3` 成）
- **仅挂在 AI 独立 `Drums` 轨上的波峰因数（Crest-Factor）自适应微动态释放**：
  - 仅针对已被商业响度战争压死（波峰因数 `< 9 dB`）的流行歌温和松绑 `+1.5 ~ +3.0 dB` 鼓点瞬态，绝不触碰人声齿音，也不破坏原本高动态的好录音。

---

## 3. 工程约束与协作约定（请新对话严格遵守）

1. **第一性原理 & 简洁不堆屎山**：先推清声学/数学原理，避免神秘经验调参，尽量让参数由 HRIR 或信号统计自然导出；大型重构前先做多视角对抗性审查。
2. **真实听感优先，严防过拟合**：客观测试（`dsp_tests` 9 项 + `audio_bridge_tests` + `calibrate_modes` + 10 曲全回归）是护栏，不能为了单一曲子牺牲泛化。
3. **实时线程硬纪律**：音频回调线程必须保持 **`0` RT 堆分配、0 锁、0 NaN、单核 CPU `< 10%`**（纯 DSP 路径；若加入 AI 分轨必须走独立后台推理线程 + 无锁环形缓冲，绝不阻塞 WASAPI 回调）。
4. **公开发行卫生与自动发布**：
   - `CMakeLists.txt` 默认 `SPATIALSTAGE_INTERNAL_AB_BENCH=OFF`（公开发行版纯净构建，无本地参考引擎；本地离线调音可手动开 `ON`）；
   - 仓库内严禁写入本机个人用户名或绝对磁盘路径；
   - 每次重大阶段完成后务必 `git commit` 保存进度；推新版本标签 `v*`（如 `v1.1.0`）即可触发 `.github/workflows/release.yml` 零人工编译测试与自动 Release。
5. **本地编译提醒**：用户平时可能正开着 `build/SpatialStage.exe` 听歌，验证编译时避免强杀用户正在听歌的进程，或优先在临时目录验证测试后再安全替换。

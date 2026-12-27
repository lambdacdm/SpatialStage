# SpatialStage — 产品演进与高回报规划路线图（Roadmap）

> **更新基线**：`003d7a6`（FP12 核心引擎 + Pro-Q 16 段参数均衡 + AutoEq 8850+ 耳机库 + 个人听觉校准 + 原生 `.sofa` 14ch/3OA MagLS 引擎 + 创意工坊 + 游戏 7.1 自动预设 + 5-Tab 界面架构）  
> **维护约定**：本文档汇总跨会话达成共识的**四大高回报规划方向**及**中长期技术演进备选池**，方便随时核对优先级与进度。

---

## 一、四大高回报规划方向（进度追踪）

### ✅ 1. 补齐 `.sofa` 原生导入与耳模闭环（**已完成**）
- **状态**：✅ 已交付并合入 `main`（`75539fc` + `003d7a6`）
- **已落地内容**：
  - Phase 1：集成 `libmysofa`（AES69 原生解析 + CVE 畸形文件防护），实现 14ch 离散 `.sofa` / WAV（HRIR/BRIR 自动识别、残响尾长裁剪、干声早反射外化）。
  - Phase 2：完整 3OA 球谐 MagLS 解码器 + 离线 3OA 球谐听音室（`Music` / `Direct` / `Hall`），使个人球面 `.sofa` 完整解锁「全景声」与「创意工坊」，同时保证默认 KU100 OBR 路径 `0.000e+00` 比特等价。
  - UI 闭环：5-Tab 架构重构、「听觉」页统一本地耳模行与快速切换药丸、「空间声场」内联展开高级调音抽屉与自动禁用态提示。

---

### 🔥 2. 展示与转化基建（当前 **P0 最高 ROI**）
- **现状痛点**：
  - 当前 [`README.md`](../README.md) 仍停留在早期 v1.0 描述（仅提到 10 段图示 EQ），尚未体现 Pro-Q、AutoEq 8850+ 耳机库、听觉校准、`.sofa` 个人耳模、创意工坊、游戏自动预设与全新 5-Tab 界面；
  - 缺少真实高质量软件截图，也缺少免版权的等响度在线盲听对比，新用户仅凭文字很难感知听感差距。
- **待办拆解**：
  1. **更新 `README.md`（中/英或精炼双语导览）**：同步全部核心能力、架构亮点、清晰区分“算法延迟（9.3 ms）”与“整机桥接延迟”，并补充真实界面截图（主界面 2.5D 穹顶 / 均衡 Pro-Q + 耳机库 / 听觉校准 / 创意工坊 / 应用与诊断）。
  2. **零成本 GitHub Pages 在线盲听页（30 秒无缝 A/B 切换）**：
     - 选取 2–3 段免版权公开素材（人声流行、宽声场器乐/电影片段、电子/鼓点），使用 `render_wav_bench` 导出严格等响度对比样本：**原声立体声 vs 传统矩阵/被动 7.1 vs SpatialStage FP12（及创意工坊示例）**；
     - 静态单页 HTML + Web Audio API 实现毫秒级无卡顿同步切换，直接挂在 GitHub Pages 并在 README 首屏置顶链接。
  3. **整理新一版 GitHub Release（如 `v1.2.0` / `v1.5.0`）**：核对版本号常量、更新日志（Changelog）与压缩包体积，让外部用户一键下载到最新全功能版本。

---

### 🛡️ 3. 发版前的稳定性与长期防崩溃护城河（**P1 紧随发布前/同步推进**）
- **已完成部分**：
  - ✅ `gui_app.cpp` 模块化拆分为 10 个独立页面文件（`3b35759`），维护边界清晰；
  - ✅ `AudioPolicyConfig` 未公开接口 SEH 自检与无感降级（失效时不崩溃，自动提示回落全局应用，已入 `audio_bridge_tests`）；
  - ✅ `ConfigStore` 原子写入迁移与无头 `IAudioTransport` / `AudioControlWorker` 解耦。
- **待补齐项**：
  1. **多硬件真实环境压测清单**：
     - 高抖动蓝牙耳机（SBC/AAC/LDAC/aptX，验证漂移重采样与 `DeferredAutoBackoff` 不爆音、不死锁）；
     - 多采样率 DAC 切换（`44.1 / 48 / 96 / 192 kHz`）与独占模式安全回落；
     - 系统休眠/唤醒（`PBT_APMSUSPEND` / `PBT_APMRESUMEAUTOMATIC`）与 USB DAC 热插拔拔插恢复；
     - 常见第三方虚拟驱动共存验证（VB-CABLE / Voicemeeter / VB-Matrix）。
  2. **长测与测试代码维护**：
     - 按需拆分体量较大的 `tests/dsp_tests.cpp` 为清晰的子套件，维持编译与排查速度；
     - 验证 GitHub Actions CI（Release workflow）在最新依赖（含 `libmysofa`、AutoEq 数据等）下全绿灯打包。

---

### 🧩 4. 衍生形态：独立 VST3 / CLAP 插件 & 离线空间化转码器（**P2 破圈杠杆**）
- **底层优势**：`spatial_dsp` 在 [`CMakeLists.txt`](../CMakeLists.txt) 中已是零 UI、零 Windows 音频 API 依赖的纯净 C++20 静态库，复用成本极低。
- **两条衍生路径**：
  1. **轻量 VST3 / CLAP 音频插件（高战略价值）**：
     - 面向 DAW（Reaper / Cubase / FL Studio）、OBS 主播、播客/视频剪辑师，以及 **Equalizer APO 用户**（Equalizer APO 可直接挂载 VST 插件，等于为进阶玩家提供一条**无需虚拟声卡的准系统级 APO 捷径**）；
     - 零路由配置、跨平台潜力强（Linux/macOS/Windows 均适用）。
  2. **桌面一键离线空间化转码器（低成本实用工具）**：
     - 基于现有 `render_wav_bench` 封装轻界面或拖拽 CLI，支持将本地歌单（WAV/FLAC/MP3）或视频音轨批量转码为带个人 `.sofa` / 耳机校准的双耳空间音频文件，直接导入手机/随身播放器离线聆听。

---

## 二、中长期核心技术演进备选池（按需排期）

除上述 4 项外，历史技术调研归档于 [`docs/HANDOFF_NEXT_PHASE.md`](HANDOFF_NEXT_PHASE.md) 与 [`docs/atmos_matrix_and_flfr_research.md`](atmos_matrix_and_flfr_research.md) 的声学/系统级升级方向包括：

| 方向 | 核心价值 | 工程门槛与前置条件 | 当前定位 |
|---|---|---|---|
| **系统级 Windows APO 驱动** | 彻底免装 VB-Cable，零虚拟声卡开箱即用 | 极高（COM/INF 驱动安装与签名、Windows 更新兼容与恢复风险大）；VST 插件挂 Equalizer APO 可作为低风险过渡 | 远期（待用户量足够大或考虑签名成本后评估） |
| **3OA 球谐头部追踪（OpenTrack / IMU / 摄像头）** | 3OA 天然旋转不变，Wigner-D 旋转 `<0.2% CPU`、`0 ms` 音频延迟；解决头中效应的终极体验 | 中等（UDP 接收 OpenTrack 协议即可快速打通，硬件依赖用户摄像头/IMU） | 中期加分项（可作为独立可选开关接入） |
| **环绕声 DSP 进阶（`.4` 顶置漫射穹顶 + 复协方差 ITD 优化）** | 补齐 3D 高度空间包裹感；修复古典 AB 间距话筒延时录音的实部翻相盲区 | 中等（纯 DSP、零额外延迟，需严格盲听与 10 曲回归保护） | 中期声学精进 |
| **音乐专属流式 AI 分轨（Band-SCNet 等）** | 突破双声道混合香农天花板，人声独立锚定 + 伴奏 3D 展开（`~92 ms` 因果延迟，仅音乐场景启用） | 较高（ONNX/DirectML 推理集成、包体增大、独立异步线程架构） | 远期天花板突破 |
| **主程序版本一致性与自动更新闭环** | 同步 `appVersionString()` 与 GitHub Release tag，打通新版本发布与用户内更新提醒 | 低（配合 P0 发布即可顺手完成） | 随下一次 Release 落地 |

# SpatialStage — 产品演进与高回报规划路线图（Roadmap）

> **更新基线**：`v1.8.0`（FP12 核心引擎 `0.000e+00` 比特等价 + 4 套实测多耳模 & `.sofa` 统一接入物理商业影院/交响音乐厅 + 44.1–192 kHz 低延迟 WASAPI 桥接与非低周期共享缓冲封顶 + Pro-Q 16 段均衡 + AutoEq 8,849 耳机库 + 个人左右耳听觉校准 + 14 款精选创意工坊 + 5-Tab 界面架构 + GitHub Pages 在线 A/B 展示页）  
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

### ✅ 2. 展示与转化基建（**P0 本地交付已完成，待推送上线**）
- **已完成项**：
  1. ✅ **更新 [`README.md`](../README.md) 并嵌入 5 张 DX11 实机高清截图**（`docs/images/ui_soundstage.webp` / `ui_workshop.webp` / `ui_equalizer.webp` / `ui_hearing.webp` / `ui_apps.webp`），同步 v1.8.0 全部核心能力、实测基准、论文链接与在线试听入口；
  2. ✅ **GitHub Pages 在线无停顿 A/B 盲听展示页（本地孤儿分支 `gh-pages` 已就绪）**：
     - 选取 3 首经完整 CC BY 署名核验的免版权曲目（流行女声 *Never Again*、电影管弦 *Ride The Wind*、80s 强鼓 *Falls Through Walls*），由真实 `SpatialEngine` 离线渲染 15 条音轨，统一对齐 **`-15.5 LUFS`** 且经 FFT 互相关补偿至 **`0.00 ms`** 延迟对齐；
     - 静态单页（Editorial 暖纸质 + 深色专业听音台 + 中英双语 + 移动端零溢出）支持 Web Audio 毫秒级 5 档无停顿切换（原声 / 传统被动 7.1 / SpatialStage 135° / 物理影院或交响大厅 / 创意工坊 8D 绕头·教堂穹顶·节拍罗盘），置顶醒目下载入口与创意工坊展示；
  3. ✅ **同步 [`.github/workflows/release.yml`](../.github/workflows/release.yml) 与 `v1.8.0` 版本元数据**：更新 `35/35` 测试项计数、在线试听页链接与 v1.8.0 发行说明模板。
- **上线操作（待确认推送）**：推送 `main` 与 `gh-pages` 至 GitHub，在仓库 Settings → Pages 选择 `gh-pages / (root)`，并推送 `v1.8.0` Tag 触发自动打包发布。

---

### 🛡️ 3. 发版前的稳定性与长期防崩溃护城河（**P1 核心代码项已完成，持续真机压测**）
- **已完成部分**：
  - ✅ `gui_app.cpp` 模块化拆分为独立页面文件，`tests/dsp_tests.cpp` 拆分为 5 个子模块（共 35 项确定性门禁，支持 `--filter`）；
  - ✅ `AudioPolicyConfig` 未公开接口 SEH 自检与无感降级（已入 `audio_bridge_tests`）；
  - ✅ `ConfigStore` 原子写入迁移、无头 `IAudioTransport` / `AudioControlWorker` 解耦、44.1–192 kHz 采样率自适应与传统共享 DAC 缓冲封顶及自愈护栏；
  - ✅ `release.yml` 已同步最新依赖与 35 项门禁说明。
- **持续跟进（真机环境清单）**：
  - 高抖动蓝牙耳机（SBC/AAC/LDAC/aptX，验证漂移重采样与 `DeferredAutoBackoff` 不爆音、不死锁）；
  - 多采样率 DAC 切换（`44.1 / 48 / 96 / 192 kHz`）与独占模式安全回落；
  - 系统休眠/唤醒（`PBT_APMSUSPEND` / `PBT_APMRESUMEAUTOMATIC`）与 USB DAC 热插拔恢复；
  - 第三方虚拟驱动共存（VB-CABLE / Voicemeeter / VB-Matrix）与打 `v1.8.0` Tag 验证 GitHub Actions 全绿灯打包。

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
| **主程序版本一致性与自动更新闭环** | 同步 `appVersionString()` 与 GitHub Release tag，打通新版本发布与用户内更新提醒 | 低（`v1.8.0` 版本号与文档已统一，后续可补轻量 GitHub Release 检查提醒） | 版本对齐已完成，更新提醒按需补齐 |

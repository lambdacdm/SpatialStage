# SpatialStage v1.2 — 耳机声学优化（Headphone AutoEq）最终工程规格书

> **状态**：已通过 3 路独立对抗性红队审查（声学数学与实时 DSP / 网络安全与数据解析 / 用户视角文案与 UI 状态机），全部 Critical & High 隐患均已吸收定稿  
> **代码基线**：`8d79813`（v1.2.0 创意工坊已合入）  
> **核心理念**：面向普通用户的极简中文体验 + 第一性原理声学防护 + 0 实时堆分配与无咔哒切换 + 离线秒搜与安全按需联网。

---

## 一、红队审查吸收摘要（关键拍板与修补）

1. **声学数学顺序修正（DSP C2/C3/H1/H2/H4）**：
   - 所有输入曲线（`E_HP`, `E_HD650`, 基准低频架 `B_rig`）先各自减去 `300–3000 Hz` 对数均值归零后再做差值与护栏运算；
   - 低频保护 `+6 dB` 上限仅通过 $C^1$ 对数频率窗 $w_{\text{sub}}(f)$（`<=90 Hz` 为 1、`>=150 Hz` 为 0）作用于低频（不误剪中频 `+8 dB` 填谷）；
   - 平滑改为连续高斯核（`3.0 kHz` 处 `1/6 oct` 平滑过渡至 `6.0 kHz` 处 `1/2 oct` + 边界重归一化，消除 `4.5 kHz` 悬崖）；
   - 严格**先做 `300–3000 Hz` 中频均值归零，再施加 `4.5→7.5 kHz` 高频定位淡出窗**，确保 `7.5–20 kHz` 精确归零 `0.000 dB`；
   - `保护空间定位感` 开启时强制所有 `PK` 中心频率 `fc <= 4500 Hz` 且禁用 `HSC`；拟合架式滤波器严格限 `Q ∈ [0.45, 0.80]`、`LSC fc ∈ [40, 220] Hz`、`HSC fc ∈ [4000, 12000] Hz`，`PK` 限 `Q_max(fc)` 平滑过渡 `2.5→2.0` + L2 正则化防正负对消；
   - `Earbud`（非入耳式平头塞）与 `InEar` 分流，对 `Earbud` 额外限制 `<120 Hz` 正增益 `<= +3.0 dB` 防小单元拍边；无 HD 650 的头戴源限制 `<90 Hz` 正增益 `<= +4.0 dB`；
   - 拟合按引擎实际采样率计算，输出清空 `hpCalPeqPreampDb = 0.0f` 交由 `EqBank` 精确计算防破音前级。
2. **手动导入/粘贴安全（DSP C1/C5 & Sec C4/H5/H6）**：
   - 绝不对未经目标补偿的原始耳模频响与 `0 dB` 平直线做差（防切掉 `+12 dB` 耳廓耳道增益）；支持标准 APO / AutoEq / squig.link `Filter:`（含 `PK/PEQ/Modal`, `LSC/LS/LSQ`, `HSC/HS/HSQ`, `BW Oct`, UTF-8/UTF-16LE BOM, 粘连单位）及 `GraphicEQ:` 修正曲线；纯 2 列数字文件仅作为 EQ 修正量并检测原始 SPL（中位 `>25 dB`）或未补偿耳增益峰（`2–4 kHz` 相对 `200–800 Hz > +6.5 dB`）拦截提醒；
   - `EqBank::makeSvf()` 与解析器全面使用 `std::from_chars` + `std::isfinite` 防护（彻底堵死 MSVC `std::clamp(NaN)` 毒化 RT 滤波器）；文件/剪贴板读取硬限 `256 KB` + `OFN_NOCHANGEDIR`。
3. **实时音频无咔哒与零分配（DSP C4/M2 & Sec M3 & UX C4）**：
   - 解除 `hpCalToggle` 与 `transitionFadeSamples_` 的错误耦合（修复 `Win+Alt+V` 下 `-51 dB` 掉样与 `-17.4 dB` 响度空洞）；
   - `SpatialEngine` 内升级为 **双 `EqBank`（`hpCalEq_[2]`）无锁 10 ms 交叉淡变**：开关 OFF↔ON（新槽直接预置 `smoothPreamp_ = autoPreampGain_` 实现 `0 dB` 瞬态过冲）、切耳机/改护栏（按 `hpCalProfileEpoch` 交叉淡变）、`hpCalOnlyWhenSpatialOn` 随 `spatialWetMix_` 丝滑过渡、关闭稳态位级直返 `0.000e+00` 零开销。
4. **内嵌数据库、联网安全与并发（Sec C1/C2/C3/C5/H1/H2/H3/H4/H7）**：
   - 二进制紧凑库 `assets/autoeq_db.bin`（魔数 + 版本 + 上游 SHA + CRC32 + 45 行可审计纯 C++ LZ4 块解压）经 Win32 `.rc` 资源嵌入 `SpatialStage.exe`（`<20 ms` 编译、单文件便携、CI 零改动），并在首次访问时懒加载保持 `<5 ms` 启动；
   - WinHTTP 强制 `WINHTTP_OPTION_REDIRECT_POLICY_NEVER`、拒绝 `text/html`、区分网络错误与 0 字节 EOF、校验 `Content-Length`、启用 GZIP 解压但按解压后字节上限截断（`INDEX.md ≤ 4 MB`, `PEQ ≤ 64 KB`）、设置总墙钟超时、任意非 200（含 403）自动回退镜像并触发会话熔断；
   - 单常驻后台线程 + 单调 `requestGen` 消除 ABA 乱序与跨线程关句柄 UAF；`O(N)` 线性 `INDEX.md` 解析器（支持嵌套括号）+ 解码一次 → 路径段校验 → 严格 RFC 3986 重编码（按 `<末级目录名> ParametricEQ.txt` 拼路径）；`bcrypt.dll` SHA-256 键 + 原子 `.tmp` 替换缓存（上限 500 条，`smokeTestMode` 禁用写入）。
5. **用户视角文案、像素级防溢出与状态机（UX C1/C2/C3/C5/H1–H6/M1–M4）**：
   - 全程使用矢量图标（`VectorIcon::Headphones` + 新增 `ChevronDown`），彻底消灭 Emoji 豆腐块；
   - 「空间声场」顶部右侧：`[ (耳机图标) 选择耳机 ▾ ]`（启用后显示 `[ (耳机图标) HD 600 ▾ ]` + 紧凑 `34x34` 详细滑块图标按钮）+ 细竖线 + `[ 默认 ]`，全 `modeTag` 统一动态预算 `maxPillTextW`，增加第 3 种**已暂停 / 影院旁路**视觉态；
   - 右对齐防 IME 冲突下拉弹窗（`EnterReturnsTrue`、不抢 Pinyin `Esc`、搜索变动自动归零滚动、关闭防重弹、40+ 中文品牌别名映射如 `森海塞尔/索尼/铁三角/水月雨/罗技/拜雅` + 去空格与拉丁音标折叠、同型号按权威度去重）；
   - 「均衡器」页移除冗余 32pt 大标题，顶行放 `自定义均衡 | 耳机优化` 分段切换 + 开关 + 操作按钮，把 `防破音衰减` 移入 `N=180` 高精度实时曲线图右上角（附低频/高频保护色带），右侧 45% 卡片支持滚动，确保 `1020×670` 最小窗口（含警告横幅 `413 dp`）零裁剪、零重叠；
   - 非破坏性持久化原始 PEQ 与参数，防止重启后改护栏丢数据；检测旧版 `useCustomPeq` 同时开启时给出防双重校准提醒。

---

## 二、用户界面文案定稿

- **子页切换**：`自定义均衡 | 耳机优化`（空间声场底部同步称为 `自定义均衡`）
- **空间声场顶部胶囊**：未开 `选择耳机`；开启 `<型号名>`；影院 `<型号名> · 音箱旁路`；暂停 `<型号名> · 已暂停`
- **调音风格**：`自然均衡 | 丰满低音`（标题行注明 `调音风格 · 默认推荐自然均衡`）
- **强度滑块**：`优化强度`（默认 `65%`，双击恢复 `65%`）
- **三大护栏开关**（统一使用短标签 `开 / 关`）：
  - `保护空间定位感`（**默认开**）
  - `保留原耳机低频下潜`（**默认开**）
  - `仅开启空间音效时生效`（**默认关**）

---

## 三、模块与文件清单

- **新增工具与资产**：
  - `scripts/build_autoeq_db.py`：离线库生成工具（记录上游 AutoEq SHA）
  - `assets/autoeq_db.bin` & `assets/autoeq_db.rc`：紧凑 LZ4 压缩内嵌耳机数据库
- **新增核心代码**：
  - `src/dsp/autoeq_calibrator.h/.cpp`：解析器、声学护栏、高频定位保护、低 Q 8 段 PEQ 拟合器与精确曲线评估
  - `src/app/autoeq_store.h/.cpp`：LZ4 解压加载、中文别名模糊检索、安全 WinHTTP 联网搜索/按需拉取与原子 SHA-256 缓存
- **增量集成改动**：
  - `src/dsp/spatial_types.h`、`src/dsp/eq_bank.h/.cpp`、`src/dsp/spatial_engine.h/.cpp`
  - `src/app/config_store.h/.cpp`、`src/app/ui_widgets.h/.cpp`、`src/app/gui_radar.cpp`、`src/app/gui_soundstage_pages.cpp`、`src/app/gui_tools_pages.cpp`、`src/app/gui_app.h/.cpp`
  - `CMakeLists.txt`、`THIRD_PARTY_LICENSES.txt`、`tests/dsp_tests.cpp`、`tests/audio_bridge_tests.cpp`

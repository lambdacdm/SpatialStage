# SpatialStage FP11.5 左右分离度深度取证与第一性原理精修规划（v2）

> **规划日期**：2026-12-25  
> **前置基线**：`FP11.4 Phase A+B+C`（`commit 7b5cbac`，已全量验收并覆盖 `build/`；含 `2.0 ms` 零过冲前瞻限幅器、SN3D 真实声功率内积、对称 `uMax` 氛围解耦、恒功率 `Pw + u^1.50` 与 `< 80 Hz` `c=0.15` 立体声直达）  
> **文档状态**：**已完成离线真曲诊断、单变量控制消融、全门禁量化预验与外部独立 AI 对抗性审阅复核（已完整吸收 4 项边界修正）；已定稿待执行，暂未修改任何源码**  
> **关联档案**：[fp11_4_first_principles_plan.md](./fp11_4_first_principles_plan.md)、[requirements_and_fp11_2_plan.md](./requirements_and_fp11_2_plan.md)、[research_notes.md](./research_notes.md)

---

## 一、触发背景与实测诊断：为何 Phase C (`γ = 0.50`) 后真耳仍觉分离度不够？

用户在确认已运行 `FP11.4 Phase C`（`WideStage3OA` · `Ambient` · `135°` · `stretchCurve = 0.50` · `ambienceAmount = 100%` · `80 Hz` 立体声低频保护）后，实听反馈**在很多场景下左右分离度仍然不够开**。

我们以编译后的 `spatial_dsp` 库对照 `EaryRef` 与原声 `Dry`，在纯摆位扫描（分频段 ILD + 人耳 ITD）、OBR 3OA 单点声源物理上限、10 首真实素材分布统计以及 14 组单变量控制消融上逐项取证，锁定了 **4 个确凿的算法与物理瓶颈**：

### 瓶颈 1（最大盲区）：真实音乐 `60%–80%` 能量根本吃不到 `stretchCurve` 展开曲线
- 在 `03_Comxxpuda`、`05_RunwayShow`、`06_WakeUp` 三首真实混音上，把 `stretchCurve` 从 `0.50` 改到 `0.40`（甚至换 `Hermite` / `u^1.05`），输出 `IACC`、`fILD`、`sILD` 的变化几乎为 **`0.00 dB`**。
- 内部逐 bin 统计查明原因（[upmixer_widestage_3oa.cpp](../src/dsp/upmixer_widestage_3oa.cpp#L689-L905)）：
  1. `24/65 ms` 协方差 EMA + `0.45-ERB` 双遍三角平滑将复杂混音的瞬时 bin `ILD` 砍半（`03_Comxxpuda`：`2.37 → 1.25 dB`；`06_WakeUp`：`4.64 → 2.31 dB`）；
  2. 再经 `uL = wLraw²` 二次平方压扁后，`uMax < 0.25`（退回固定漫射基底）的能量占比高达 **`60.2%`（03）/ `68.2%`（05）/ `80.2%`（06）**；
  3. 固定漫射基底 `(dFL, dSL, dRL)` 把约 **1/3 漫射能量塞回了正前窄角 `FL (±30°)`**（低中频 ITD 仅 `343 μs`，且与正中 `C 0°` 球谐点积高达 `0.87`），而 Eary 在 `06_WakeUp` 上把 `44.7%` 放在 `SL/SR (±90°)`、`26.7%` 放在 `RL/RR (±135°)`，仅 `20.4%` 在 `FL/FR`；叠加 Phase B 修复 SN3D 后漫射压低 `-1.43 dB`，导致真曲 `200–1000 Hz S/M` 均值比 Eary 窄 `-0.76 dB`（`-1.81` vs `-1.05 dB`）。

### 瓶颈 2（中偏主战场）：占真曲 `70%–90%` 能量的 `1–6 dB` 摆位区间，ITD 仍不到 Eary 一半
- 统计 10 首真实素材 `230 Hz–8 kHz` 能量分布，流行/原声混音 **70%–90% 能量集中在 `|ILD| ≤ 6 dB`**。
- 在该核心区间内，Phase C（`Pw + u^1.50`）直到 **`+5.2 dB` 才首次越过 `FL 30°`**；此前 `evalArcVbap` 强锁 `SL = 0%`，且 `rhoPan` 继续把一部分能量粘在 `C (0°)`，导致：
  - **`+3.0 dB`**：`3OA = +4.2 dB / +62 μs` vs `Eary = +5.7 dB / +69 μs`（`-1.5 dB`）；
  - **`+4.5 dB`**：`3OA = +7.3 dB / +212 μs` vs `Eary = +11.2 dB / +516 μs`（**`-3.9 dB`，ITD 仅 Eary 的 41%！**）；
  - **`+6.0 dB`**：`3OA = +10.1 dB / +422 μs` vs `Eary = +13.2 dB / +652 μs`（**`-3.1 dB`，ITD 少 `-230 μs`！**）。

### 瓶颈 3（为何部分场景“不如原声 Dry”）：OBR `Ambient` 房间串音上限 + `135°` 后绕 ILD 倒挂
直接对 OBR 3OA 单点声源做 `0° → 150°` 物理极限扫描：

| 3OA 单点方位 | `Ambient`（房间）`500–1k / 1–4k / 4–12k / ITD` | `Direct`（消声）`500–1k / 1–4k / 4–12k / ITD` |
|---:|---|---|
| **`30° (FL)`** | `+6.9 / +8.0 / +11.6 dB` · `343 μs` | `+7.3 / +8.5 / +12.7 dB` · `341 μs` |
| **`60° (SL)`** | **`+6.5 / +12.1 / +15.0 dB`** · `709 μs` | **`+6.9 / +14.0 / +18.9 dB`** · `712 μs` |
| **`90°`** | `+5.6 / +7.2 / +14.7 dB` · **`775 μs`** | `+6.0 / +8.1 / +21.3 dB` · `774 μs` |
| **`120° (RL)`** | `+6.8 / +8.6 / +12.8 dB` · `681 μs` | `+7.9 / +12.3 / +18.4 dB` · `685 μs` |
| **原声 Dry 极左** | **`+∞ / +∞ / +∞ dB`**（零串耳，`IACC = 0.00`） | — |

- **虚拟房间对侧墙反射串音**：强摆位声源经 `Ambient` 房间反射灌入对侧耳，把全频宽 ILD 天花板压死在 `~8 dB`；原声超宽曲 `06_WakeUp`（Dry `IACC = 0.19`）被糊回 `0.45`，《Money》硬分离 `fILD P90` 从 `30 dB` 压成 `9.8 dB`。
- **`135°` 后绕 ILD 倒挂**：`120° (RL)` 的 `1–4 kHz ILD` 比 `60° (SL)` 倒跌 `-3.5 dB`（`+12.1 → +8.6 dB`）；而切到零混响 **`Direct` 组** 立刻在 `120°` 解放 **`+3.7 dB (1–4k)` / `+5.6 dB (4–12k)`**（`+12.3 / +18.4 dB`）。

### 瓶颈 4（补充辨析：不值得照抄的 Eary 伪增益与暂缓项）
- 在极接近单声道的 `05_RunwayShow`（`64.3%` 能量 `< 1 dB`）上，Eary 拉出 `fILD 2.01 / sILD 4.68` 的相当一部分源于 `restorePhase` 强制锁相造成的 HRTF 干涉染色——实测把原声右偏 `-0.28 dB` 的曲目硬扭成左偏 `+1.22 dB`，同时把 `09_UPZhu` 口播扭偏至 `+0.59 dB`（我们为 `+0.05 dB`），故**不照抄锁相干涉**。
- 复相干 `|covLR|` 虽可进一步压低 `06_WakeUp` 的 `IACC`，但存在反相相位扫描/抗反相边界风险，暂不纳入本轮核心改动。

---

## 二、FP11.5 v2 第一性原理精修方案（吸收外部审阅 4 项边界修正）

严格坚持**不新增经验魔数、不新增 UI 控件、不牺牲 `-138 dB` 监听纯净度、不误伤任何非目标模式**：

### 修正 1：近线性恒功率角展开（`stretchCurve (γ)` 默认 `0.50 → 0.15`，滑块下限开放至 `[0.00, 1.50]`）
- **理论与审阅修正**：
  - 保留既有前场斜率不变公式 $\theta(u) = 30^\circ u + (\theta_{\text{rl}} - 30^\circ)u^{1+\gamma}$，其原点导数为 $\theta'(u) = 30^\circ + (\theta_{\text{rl}} - 30^\circ)(1+\gamma)u^\gamma$。
  - **为何主推默认回调至 `γ = 0.15` 而非 `0.00`（吸收审阅 #3）**：任意 $\gamma > 0$ 均严格保持 $\theta'(0) \equiv 30^\circ$ 前场锁定，而恰好在 $\gamma = 0$ 时 $\theta'(0)$ 会 4 倍跳变到 `120°`，把 `09_UPZhu 1–4k` 推到 `+2.77 dB`（逼近 Eary `+2.83 dB`）并把 `+12 dB` 推至 `82.4° (34% RL)`；改用 **`γ = 0.15`** 在 5 首真流行曲（`IACC = 0.57`、`200–1k S/M = -0.85 dB`）与《Money》（`12.69 dB`）上与 `0.00` **几乎零差**，`+6 dB` 仍达 **`+13.8 dB`** 反超 Eary（`+13.2 dB`），`+7.5 dB` 保持 `0%` 甩脑后，`+12 dB` 稳在 `79° (26% RL)`，同时将 `Test 8` 微偏口播压回 **`+0.98 dB (< 1.0 dB)`**、`09_UPZhu 1–4k` 稳回 **`+2.36 dB`**！
  - 滑块下限仍开放至 **`0.00`**（纯线性角映射 $\theta = \theta_{\text{rl}} u_{\text{pw}}$），留给追求极致拉宽的高级用户。

### 修正 2：耳机专属的 `tRear` 渐变侧后半球漫射基底（严隔家庭影院，防 `90°` 单点塌缩）
- **理论依据**：具方向性的摆位声源（`u > 0`）已沿 `0° → FL(30°) → SL(58°) → RL(120°)` 连续覆盖前场（实测 `PartCoh +3 dB r=0.6` 仍有 `FL(34°)/RL(124°) = +1.96 dB > +0.5 dB`）；而落入 `u = 0` 的非相干宽立体声/双轨乐器/混响（占真曲 `60%–80%`）不应在 `135°` 全景耳机模式下被塞进与 `C (0°)` 高度重叠（`dCF = 0.87`）的正前 `±30°` 窄角。
- **双边界保护（吸收审阅 #2）**：
  1. **严格隔离家庭影院 5.1/7.1**：仅在 `applyObrEq == true`（耳机路径）生效；家庭影院物理音箱（`applyObrEq == false`）100% 保持原 Voronoi 分配，确保客厅主落地箱（FL/FR）绝不失声。
  2. **按后绕展开度平滑交接，防 `90°` 模式单点塌缩**：在耳机路径中，定义无量纲后绕占比：
     $$t_{\text{rear}} = \operatorname{clamp}\!\left(\frac{\theta_{\text{rl}} - \theta_{\text{sl}}}{\max(\theta_{\text{rl,opt}} - \theta_{\text{sl,opt}},\, 1^\circ)},\; 0,\; 1\right)$$
     将 `FL` 漫射 Voronoi 权重乘以 $(1 - t_{\text{rear}})$ 再做归一化：
     - **`30°..90°`（电影/游戏，`tRear = 0`）**：完整保留 `FL(30°) + SL(58°)` 双锚点漫射，绝不塌缩到 `±58°` 单点；
     - **`90° → 135°`**：随 `RL` 向脑后张开，平滑将 `FL` 漫射权重交接给 `RL`，全程 $C^0$ 无阶跃、零新增参数；
     - **`135°`（音乐/自定义，`tRear = 1`）**：收束为纯净的 `SL(58°) + RL(120°)` 侧后半球漫射，彻底解开 `60%–80%` 真实音乐能量的窄角枷锁。

### 修正 3：仅限 `Ambient` 音乐室的反双重混响侧向直达配比（`diffuseAmbientSend = 0.35`，保护「混响大厅」与「电影模式」）
- **理论依据**：[research_notes.md](./research_notes.md#L47)（`arXiv:2612.06005`）双组原则——在 `Ambient`（音乐室）下，`Ambient` 与 `Direct` 响度（`-0.08 dB`）及高频 `W_DF`（`+0.08 dB`）几乎重合，仅差短早期反射。让**中置（`C`）100% 走 `Ambient`** 保持客厅纵深、**侧向流（`FL/FR/SL/SR/RL/RR`）默认 `35% Ambient + 65% Direct`**，可干净消除对侧墙反射串音，将 `Hard-L (120°)` 解放 **`+2.9 dB`**（`+8.7 → +11.6 dB`）、《Money》`fILD P90` 从 `10.20 → 12.69 dB`，且保留 `35%` 房间早期反射填平 `120°` 3.5–4.2 kHz 耳廓窄谷（双源脚步测试从 `9.4 → 10.0 dB`），CPU 仅增 **`+0.52%`** 单核。
- **三处边界保护（吸收审阅 #1 & #4）**：
  1. **严禁作用于 `Reverberant`（混响大厅）**：真实 OBR HRIR 复测证实，`Reverberant` 比 `Direct` 响 `+2.12 dB`、余韵 `11.1%`、且 `roomWDf_[Reverberant]` 在 10–12 kHz 比 `Direct` 高 `+1.7 ~ +2.1 dB`，套用 `0.35` 会造成 15× 混响景深倒挂（歌手在教堂、乐队在消声室）、侧/中比暴跌 `-1.02 dB` 与高频刺耳。因此 **DSP 侧（`WideStage3OA::processChunk3OA` 与 `SpatialEngine` `< 80 Hz` 低频混合）统一限定侧向 `Direct` 分流仅在 `roomProfile == RoomProfile::Ambient` 时生效**，切入 `Reverberant` 自动以 `100%` 完整统一大厅混响渲染（并同步保持 80 Hz 分频零台阶）；高级面板「房间混响融合度」滑块标明“仅音乐室生效”并在非音乐室自动置灰。
  2. **严禁破坏 `Movie`（电影模式）对白景深**：`Movie` 默认 `vocalDirectMix = 0.20`（对白 `80%` 进房），因此 **`Movie` 槽位维持 `diffuseAmbientSend = 0.95` 不变**（确保对白永远比环绕声更直达，绝不让环境音效比对白更贴脸）；`Game` 槽位本就使用 `RoomProfile::Direct`（维持 `1.00`）；**仅 `Music` / `Custom` 槽位默认改为 `0.35`**。
  3. **严禁给 `Direct` 加正增益补偿（纠正 v1 错误归因）**：真实 OBR 1 kHz 复算表明，反相偶极子进 `Direct` 反而比 `Ambient` 响 **`+1.02 dB`**（而非变轻），加正增益会把 `Test 3` 推爆 `5.0 dB` 红线！撤销该补偿猜想后，`90°` 模式因 `tRear = 0` 保持 `~3.4 dB`，`135°` 音乐室 `Test 3` 为 `4.68 / 1.21 dB` 稳过 `< 5.0 / < 1.5 dB` 门禁。
  4. **已知架构边界显式说明**：`WideStage71OBR`（虚拟 7.1）保持单组 OBR 编码不变（同步享受修正 1 与修正 2，但不引入双组复杂度），主界面在「全景声 ↔ 虚拟 7.1」之间切换时存在轻微房间干湿感差异属预期行为。

### 明确不纳入本轮的项（防堆屎山与劣化）
- **不动 `24/65 ms + 0.45-ERB + 30 ms` 时频平滑**：保持 9 音杂音 `-58.4 / -138.5 dB` 监听级纯净度与零水声；
- **不引入复相干 `|covLR|`** 与 **`13` 流拆解**：零新增复杂度，零反相奇点风险。

---

## 三、离线全链路量化预验对照表（v2 定稿）

| 验收指标 | 现行 Phase C (`γ=0.50, fl=1, dA=1.0`) | `EaryRef`（参考） | **FP11.5 v2 主推 (`γ=0.15, tRear, dA=0.35@Amb`)** | 滑块下限参考 (`γ=0.00, tRear, dA=0.35@Amb`) |
|---|---:|---:|---:|---:|
| **`+1.0 dB` 微偏**（1–4k） | `+0.6 dB` | `+1.0 dB` | **`+1.0 dB`（严格守住 $\theta'(0)=30^\circ$）** | `+1.4 dB` |
| **`+3.0 dB` 轻偏**（1–4k） | `+4.2 dB` | `+5.7 dB` | **`+6.5 dB`（反超 Eary `+0.8 dB`）** | `+7.7 dB` |
| **`+4.5 dB` 中偏核心**（1–4k） | `+7.3 dB` | `+11.2 dB` | **`+9.9 dB`（`+2.6 dB` 跃升）** | `+11.7 dB` |
| **`+6.0 dB` 50% 摆位**（1–4k） | `+10.1 dB` | `+13.2 dB` | **`+13.8 dB`（`+3.7 dB`，反超 Eary `+0.6 dB`）** | `+14.9 dB` |
| **`+9.0 dB` 强摆位**（1–4k） | `+13.1 dB` | `+11.1 dB` | **`+13.8 dB`（反超 Eary `+2.7 dB`）** | `+13.8 dB` |
| **`+12.0 dB` 极强摆位**（1–4k / 后绕） | `+12.0` (`12%R`) | `+10.5` (`69%R`) | **`+13.3 dB`（`79° / 26%R`，稳避 `90°` 凹坑）** | `+13.3 dB` (`82° / 34%R`) |
| **`Hard-L` 135° 后绕**（1–4k） | `+8.7 dB` | `+8.8 dB` | **`+11.6 dB`（`+2.9 dB` 突破房混上限）** | `+11.6 dB` |
| **`90°` 电影模式 (`dA=0.95`, `+3/+6/HL`)** | `+2.6 / +6.3 / +12.3` | — | **约 `+3.0 / +7.0 / +12.3`（零单点塌缩、零景深倒挂）** | — |
| **5 首真流行曲均值 `IACC`**（低=宽） | `0.60` | `0.61` | **`0.57`（全线最宽）** | `0.57` |
| **5 首真流行曲 `200–1k S/M`** | `-1.81 dB` | `-1.05 dB` | **`-0.85 dB`（`+0.96 dB`，反超 Eary）** | `-0.85 dB` |
| **《Money》硬分离 `fP90 / sILD`** | `10.20 / 8.84` | `9.35 / 7.24` | **`12.69 / 9.83 dB`（`+2.49 dB`）** | `12.69 / 9.83 dB` |
| **UP 主口播 `09_UPZhu` (`sgn / 1–4k`)** | `+0.05 / +1.51` | `+0.59 / +2.83` | **`+0.16 / +2.36`（稳保 R4 优势）** | `+0.16 / +2.77` |
| **Test 8 微偏门禁 (`<2.2 / <1.0`)** | `+0.66 / +0.54` ✅ | — | **`+0.98 / +0.67` ✅（严压 `< 1.0 dB`）** | `+1.34 / +0.70` ✅ |
| **前场 `FL/RL` 密度 (`+3dB r=0.6`)** | `+4.15 dB` ✅ | — | **`> +1.96 dB` (`>+0.5`) ✅** | `+1.96 dB` ✅ |
| **双源对白偏置 / 脚步 ILD** | `0.33 / 9.4 dB` ✅ | — | **`0.33 / 10.0 dB` ✅** | `0.33 / 10.0 dB` ✅ |
| **Test 3 相位扫描 (`<5.0 / <1.5`)** | `3.97 / 1.12` ✅ | 奇点跳变 | **`90° ~3.4 dB` / `135° 4.68 / 1.21` ✅** | `4.68 / 1.21` ✅ |
| **9 音杂音 `Spur / HiGrit`** | `-58.3 / -137.6` ✅ | 差 ~60 dB | **`-58.4 / -138.5` ✅（零劣化）** | `-58.4 / -138.5` ✅ |
| **双组 OBR CPU 增量** | 基线 `0.00%` | — | **`+0.52%` 单核** | `+0.52%` 单核 |

---

## 四、实施代码范围与 `ConfigStore v10 → v11` 迁移规格

### 精确改动范围（7 个源码文件 + 2 个测试文件）
1. **[src/dsp/upmixer_widestage_3oa.h](../src/dsp/upmixer_widestage_3oa.h) / [.cpp](../src/dsp/upmixer_widestage_3oa.cpp)**：
   - `updateArcGeometry` 中仅当 `applyObrEq == true` 时，按 $t_{\text{rear}} = \operatorname{clamp}((\theta_{\text{rl}} - \theta_{\text{sl}}) / \max(\theta_{\text{rl,opt}} - \theta_{\text{sl,opt}}, 1^\circ), 0, 1)$ 将耳机漫射 `dFL` 缩放为 $(1 - t_{\text{rear}})$ 并重归一化；家庭影院（`applyObrEq == false`）100% 保持原 Voronoi 权重；
   - `stretchCurve` 夹紧区间统一更新为 `[0.00f, 1.50f]`；
   - `processChunk3OA` 中仅在 `params.roomProfile == RoomProfile::Ambient` 时应用 `params.diffuseAmbientSend`（`Reverberant` 强制 `tgtDiffAmb = 1.0f`，`Direct` 单组直走）；
   - 核验 `sideStretchComp` 在 `tRear` 渐变下跨 `30°..135°` 的等响度（确保 `calibrate_modes.exe` 跨度 `≤ 0.40 LUFS`）。
2. **[src/dsp/spatial_types.h](../src/dsp/spatial_types.h)**：
   - 默认值更新为 `stretchCurve = 0.15f`、`diffuseAmbientSend = 0.35f`。
3. **[src/dsp/spatial_engine.h](../src/dsp/spatial_engine.h) / [.cpp](../src/dsp/spatial_engine.cpp)**：
   - `WideStage3OA` `< 80 Hz` 低频混合同步采用 `const float diffAmb = (p.roomProfile == RoomProfile::Ambient) ? std::clamp(p.diffuseAmbientSend, 0.0f, 1.0f) : 1.0f;`（以及 `wantDirect` 判定同步收口，避免在 `Reverberant` 下白跑 `Direct` 组！）；
   - 重新运行 7 首真实母带标定更新 `modeTrimDb_`（锁定 `WideStage3OA` 与 `WideStage71OBR` 三房间 `0.00 dB` 残差）。
4. **[src/app/config_store.h](../src/app/config_store.h) / [config_store.cpp](../src/app/config_store.cpp)**：
   - 4 场景默认槽位精准分流：
     - `Music` & `Custom`：`stretchCurve = 0.15f`，`diffuseAmbientSend = 0.35f`；
     - `Movie`：`stretchCurve = 0.15f`，**保持 `diffuseAmbientSend = 0.95f`**（护航对白景深）；
     - `Game`：`stretchCurve = 0.15f`，**保持 `diffuseAmbientSend = 1.00f`**（本即为 `Direct`）；
   - `stretchCurve` 解析夹紧区间更新为 `[0.00f, 1.50f]`；
   - 升级 `dspTuningVersion = 11`，单次写入完成 `v<=8 → v9 → v10 → v11` 8 槽位精准迁移：
     - 仅迁移仍为旧出厂默认 `stretchCurve ≈ 0.50` 的槽位 → `0.15`；
     - **仅对 `Music` / `Custom` 槽位**迁移旧出厂默认 `diffuseAmbientSend ≈ 1.00` → `0.35`（绝不动 `Movie` / `Game`，也绝不覆盖用户手动修改）。
5. **[src/app/gui_tools_pages.cpp](../src/app/gui_tools_pages.cpp)**：
   - 「声场展开曲线 γ」滑块区间更新为 `0.00–1.50`，双击默认 `0.15`（提示文案同步更新）；
   - 「房间混响融合度」双击默认更新为 `0.35`，加注提示“仅音乐室生效（削减虚拟房间侧向串音，混响大厅自动保持完整大厅余韵）”，并在非 `Ambient` 房间自动置灰。
6. **[tests/dsp_tests.cpp](../tests/dsp_tests.cpp) & [tests/audio_bridge_tests.cpp](../tests/audio_bridge_tests.cpp)**：
   - `Test 5` 补测 `Ambient (diffAmb = 0.35)` 与 `Reverberant (diffAmb = 0.35 自动保护为 1.0)` 的 80 Hz 三房间分频连续性；
   - `Test 3` 同时检验 `90°` 与 `135° (diffAmb = 0.35)` 相位扫描稳过 `< 5.0 / < 1.5 dB`；
   - `Test 6` 检验双组 `Ambient + Direct (diffAmb = 0.35)` 满载 10 s 仍 `< 10.0%` 单核与 `0` RT 堆分配；
   - `audio_bridge_tests.cpp` 检验 HomeTheater 5.1/7.1 主箱漫射未受损 + `v10 → v11` 8 槽位精准迁移回归（验证 `Music/Custom` 迁 `0.15 / 0.35`、`Movie` 仅迁 `0.15` 保留 `0.95`、`Game` 保留 `1.00`、自定义 `0.00` / `0.70` 完整保留）。

---

## 五、外部独立审阅闭环记录（2026-12-25，v1 → v2）

| 编号 | 审阅捕获的问题 | 独立复核结果 | v2 闭环方案 |
|---|---|---|---|
| **R-1** | `diffuseAmbientSend = 0.35` 写死全局默认会做坏 `Reverberant`（15× 混响倒挂、侧/中 `-1.02 dB`、`W_DF` 高频错配 `+1.1~+2.1 dB`）与 `Movie`（侧向比对白更干） | **完全成立** | `Music/Custom` 才改 `0.35`，`Movie` 留 `0.95`；DSP 侧（`WideStage3OA` + `<80 Hz`）强制 `diffAmb` 仅在 `Ambient` 生效，`Reverberant` 保持 `100%` 完整大厅并禁用白跑 `Direct` 组；UI 标明并置灰 |
| **R-2** | 直接在 `computeHorizontalVoronoiDiffuseWeights` 归零 `dFL` 会让家庭影院 5.1/7.1 主箱 FL/FR 失声，且令 `90°` 模式塌缩到 `±58°` 单点 | **完全成立** | 用 `applyObrEq` 彻底隔离物理音箱，耳机路径改按 $t_{\text{rear}}$ 渐变：`30°..90°` 保留完整 `FL+SL` 双锚点，`90°→135°` 平滑交接至 `SL+RL` |
| **R-3** | `γ = 0.00` 使原点斜率 $\theta'(0)$ 跳变 4 倍（`30°→120°`），把 `09_UPZhu 1–4k` 推到 `+2.77 dB`，而真曲宽度与 `γ = 0.15` 几乎无差 | **完全成立** | 主推默认回调至 **`γ = 0.15`**（保住 $\theta'(0)=30^\circ$ 与 `Mic < 1.0 dB`、`09_UPZhu +2.36 dB`），滑块下限仍开放至 `0.00` |
| **R-4** | v1 推测 `Direct` 中频变轻导致 `Test 3` 涨至 `4.68 dB` 归因写反——1 kHz 反相偶极子在 `Direct` 反而更响 `+1.02 dB` | **完全成立** | 彻底撤销 `Direct` 正增益补偿猜想；依靠 `tRear` 保护 `90°` `Test 3 (~3.4 dB)`，`135°` 实测 `4.68 / 1.21 dB` 稳过门禁 |

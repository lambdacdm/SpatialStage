# OBR v2 官方音频提亮与均衡处理技术档案

> **文档用途**：永久记录 Google 与约克大学 AudioLab 官方 **Open Binaural Renderer (OBR v2)** 的高频提亮与分成分均衡（EQ）处理规范、二阶数字滤波器精确公式、本地二进制法医实测证据，以及 SpatialStage 开发者实验原型的 1:1 复刻方式。

---

## 1. 官方出处

* **论文标题**：*Perceptually-Driven Tuning of the Open Binaural Renderer*（《基于感知驱动的开源双耳渲染器 OBR 调优》）
* **作者团队**：Katarzyna Sochaczewska, Tomasz Rudzki, Luca Resti, Jan Skoglund, Felicia Lim, Jani Huoponen, Gavin Kearney（英国约克大学 AudioLab & Google LLC）
* **文献编号与链接**：
  * arXiv：[arXiv:2612.06005](https://arxiv.org/abs/2612.06005)（2026-12-03，投稿至 *Journal of the Audio Engineering Society, JAES*）
  * 开源代码库：[google/obr](https://github.com/google/obr)（SpatialStage 经 `third_party/oar` 集成）
* **背景说明**：`google/obr` 的常规 README 与 `docs/binaural_rendering.md` 仅列出 `Direct / Ambient / Reverberant` 三档名称与滤波长度，并未披露具体 EQ 参数；完整的提亮参数公布在论文 **Table 1（*Profiles and their respective parameters in OBR_v2*）** 中。

---

## 2. 为什么要做高频提亮？（OBR v1 → OBR v2 的演进原因）

1. **OBR v1 盲听暴露的问题**：早期单配置文件原型（`OBR v1`）在专家与普通听众的主观评测中，普遍被反馈**缺乏高频清晰度与通透感（lack of clarity and high-frequency definition）**、听感偏暗偏闷。
2. **心理声学与声学根源**：
   * 通用假人头（SADIE-II Neumann KU100）耳廓并非听者个人耳廓，其在 `8 kHz` 附近存在显著耳廓凹谷，经耳机重放叠加后容易产生主观“发雾/发闷”感；
   * 3 阶球谐（3OA）空间阶数截断与虚拟听音室混响叠加进一步引入高频清晰度折损；
   * `OBR v1` 在合成后的完整 BRIR 上整体处理，无法独立提亮直达声而不破坏混响平衡。
3. **OBR v2 的解法**：将虚拟听音室脉冲响应严格拆分为**直达声（Direct）**、**早期镜面反射（Specular）**与**晚尾漫射混响（Diffuse）**三个成分，分别施加精细 EQ 后再合成离线球谐双耳滤波器资产（48 kHz）。

---

## 3. OBR v2 官方 Table 1 完整均衡参数表

| 声音成分 | `Direct`（直达声档） | `Ambient`（环境反射档 · 默认主力） | `Reverberant`（混响档）$^\ast$ |
| :--- | :--- | :--- | :--- |
| **直达声 EQ（Direct EQ）** | **高架提亮（High-shelf）**：<br>`fc = 5.5 kHz`，`+1.5 dB`，`Q = 0.8` | **高架提亮（High-shelf）**：<br>`fc = 5.5 kHz`，`+1.5 dB`，`Q = 0.8` | **无（None）** |
| **早期反射 EQ（Specular EQ）** | — | 高通滤波（HPF）：`140 Hz`，5 阶 Butterworth | 高通滤波（HPF）：`140 Hz`，5 阶 Butterworth |
| **漫射尾音 EQ（Diffuse EQ）** | — | 高通滤波（HPF）：`140 Hz`，5 阶 Butterworth<br>**钟形提亮（Peak）**：`fc = 7.6 kHz`，`+1.8 dB`，`Q = 1.8` | 高通滤波（HPF）：`140 Hz`，5 阶 Butterworth |

> $^\ast$ 论文注明 `Reverberant` 档未进入主盲测调音阶段，因此未叠加 `5.5 kHz` 与 `7.6 kHz` 两条高频提亮。

---

## 4. 精确数字滤波器公式（RBJ Audio EQ Cookbook 最小相位二阶高架）

在原始资产采样率 $f_s = 48000\text{ Hz}$ 下，OBR v2 直达声提亮采用标准最小相位二阶 RBJ High-Shelf Biquad（参数：$f_c = 5500\text{ Hz}$，$G = +1.5\text{ dB}$，$Q = 0.8$）：

$$A = 10^{G/40}, \qquad \omega_0 = \frac{2\pi f_c}{f_s}, \qquad \alpha = \frac{\sin\omega_0}{2 Q}$$

$$
\begin{aligned}
b_0 &= A\left[(A+1) + (A-1)\cos\omega_0 + 2\sqrt{A}\,\alpha\right] \\
b_1 &= -2A\left[(A-1) + (A+1)\cos\omega_0\right] \\
b_2 &= A\left[(A+1) + (A-1)\cos\omega_0 - 2\sqrt{A}\,\alpha\right] \\
a_0 &= (A+1) - (A-1)\cos\omega_0 + 2\sqrt{A}\,\alpha \\
a_1 &= 2\left[(A-1) - (A+1)\cos\omega_0\right] \\
a_2 &= (A+1) - (A-1)\cos\omega_0 - 2\sqrt{A}\,\alpha
\end{aligned}
$$

归一化传递函数 $H(z) = \dfrac{(b_0/a_0) + (b_1/a_0)z^{-1} + (b_2/a_0)z^{-2}}{1 + (a_1/a_0)z^{-1} + (a_2/a_0)z^{-2}}$。

---

## 5. 本地二进制资产法医实测验证

直接解包仓库内置 OBR 3OA 资产（`third_party/oar/.../binaural_filters_3_oa_{direct,ambient,reverberant}_{l,r}.cc`），以未加提亮的 `3OAReverberant` 直达段（前 `140` 样本，避开 `2.96 ms` 早期反射）作基准，计算 `3OADirect / 3OAReverberant`（ch0 全向 W 通道）的复数频响比，并与第 4 节理论最小相位高架滤波器逐频点对照：

| 频率（Hz） | 实测幅度差（dB） | 理论高架幅度（dB） | 幅度误差（dB） | 实测相位差（°） | 理论高架相位（°） | 相位误差（°） |
| :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| `250` | `+0.0059` | `-0.0006` | `+0.0065` | `+0.27°` | `+0.27°` | `+0.00°` |
| `500` | `+0.0071` | `-0.0024` | `+0.0096` | `+0.58°` | `+0.55°` | `+0.03°` |
| `1000` | `+0.0000` | `-0.0086` | `+0.0086` | `+1.10°` | `+1.12°` | `-0.01°` |
| `2000` | `-0.0189` | `-0.0183` | `-0.0006` | `+2.56°` | `+2.53°` | `+0.02°` |
| `4000` | `+0.2215` | `+0.2116` | `+0.0099` | `+6.37°` | `+6.40°` | `-0.03°` |
| `5500` | `+0.7715` | `+0.7485` | `+0.0230` | `+7.92°` | `+7.91°` | `+0.01°` |
| `8000` | `+1.3595` | `+1.3674` | `-0.0078` | `+5.61°` | `+5.77°` | `-0.16°` |
| `10000` | `+1.5051` | `+1.4913` | `+0.0139` | `+4.00°` | `+3.96°` | `+0.05°` |
| `12000` | `+1.5240` | `+1.5170` | `+0.0070` | `+2.76°` | `+2.78°` | `-0.01°` |
| `16000` | `+1.5430` | `+1.5124` | `+0.0306` | `+1.49°` | `+1.44°` | `+0.05°` |

同时，对比 `3OAAmbient` 与 `3OAReverberant` 的晚尾段（`[300..8191]`），在 `6.3–10 kHz` 实测高出 **`+1.16 ~ +1.19 dB`**，精准印证 `Ambient` 漫射层的 `7.6 kHz, +1.8 dB, Q = 1.8` Peak 提亮。

---

## 6. SpatialStage 开发者实验原型的 1:1 复刻架构

为在不破坏非开发者模式（严格 `0.000e+00` 比特等价）的前提下，在开发者实验原型（14ch SADIE-II D1 KU100 直达 + OBR 纯尾音）中**完整复刻 OBR v2 音频提亮**：

1. **直达声端（零 RT CPU 开销）**：
   * 在 `DevDirect14Renderer::prepare()` 阶段、于原生 **48 kHz** 经 `obr::Resampler` 重采样**之前**，对全部 37 个水平角度（`0°..180°`）左右耳 HRIR 施加精确的最小相位二阶 RBJ 高架滤波（`fc = 5500 Hz, +1.5 dB, Q = 0.8`）；
   * 在重采样前以 48 kHz 施加，确保与 OBR v2 离线烘焙资产的分子/分母系数与双线性频warping完全一致，在 44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz 全采样率下保持一致的提亮曲线与 0 样本延迟接缝；
   * 预编译进 4 组预 FFT 内核表（`devObrBright ∈ {0, 1}` × `devAngleEqBright ∈ {0, 1}`），支持在开发者实验台一键实时无爆音（10 ms 升余弦交叉淡化、0 RT 堆分配）A/B 切换，**默认开启（`devObrBright = true`）**。
2. **房间尾音端（干湿同步）**：
   * `Obr3OAPool::ensurePureTailPrepared()` 从 OBR v2 原厂 `3OAAmbient - α·3OADirect` 拆出三档物理纯尾音：`ObrBright`（保留 `7.6 kHz, +1.8 dB, Q = 1.8` 漫射提亮）、`ObrNatural`（经精确逆 RBJ Peak `7600 Hz, -1.8 dB, Q = 1.8` 撤销提亮同时完整保留正面反射抑制几何）、`StudioPhysical`（基于 `ObrNatural` 的 Miki 50 mm 吸音棉 + ISO 9613-1 物理吸声室）；
   * 开发者实验原型默认 `devRoomTailMode = 2`（**原版亮墙**），且与 `OBR 提亮` 开关严格干湿同步（开则走 `ObrBright`，关则无缝 10 ms 交叉淡化至 `ObrNatural`）。
3. **解析式等响对比锁定**：
   * 通过 `DevDirect14Renderer::computeAnalyticalAutoEqDbRt()` 基于 16×16 球谐 BS.1770 Gram 与确定性 128 点复高斯立体声场实时解析计算等响补偿（零经验拟合常数），10 曲实测平均响度差 `+0.095 dB`，保证开启/关闭 `OBR 提亮` 及按 `Win+Alt+N` / `F9` 对比现版基线时无响度偏差干扰。
   * 完整 14ch 实验原型技术与实测归档见 [direct14_binaural_research_and_findings.md](./direct14_binaural_research_and_findings.md)。

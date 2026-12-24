# SpatialStage — Windows 实时耳机空间环绕声与家庭影院音频引擎

**SpatialStage** 是一款专为 Windows 10/11 打造的超低延迟、免折腾 DAW/VB-Matrix 的独立实时虚拟环绕声软件。打开 Spotify（或其他任意 2.0 立体声音乐/视频软件）与 5.1/7.1 游戏，即可一键享受高自然度的 3D 空间音频。

---

## 核心特性

1. **Direct-to-3OA 宽银幕上混引擎 (`WideStage3OA`)**
   - 直接将 2.0 立体声通过**精确正交线性 2×2 PCA/Wiener 直达-环境分离**编码进 **3 阶全向球谐全景声（3OA, 16ch ACN/SN3D）**，彻底消除经由 7.1 VBAP 中转造成的侧向梳状滤波凹陷。
   - 保留并超越「360° 声场展开」体验：支持 `30°（音乐厅）→ 90°（推荐甜点）→ 135°（全景包围）` 连续平滑展开，全行程响度漂移 `< 0.25 dB`。
   - **16-SH 因果全通扩散场**（Olli 90° Hilbert 配对 + 14 路质数 Schroeder 全通级联）：无梳状染色，反相纹波 `0.10 dB`，秩满 16 阶各向同性。
   - **LR4 100 Hz → 3OA Direct 低频保护**：低频干净紧实不浑浊，与主通道 `0.0°` 锁相（交越平坦度 `-0.09 dB`）。
   - **三档延迟模式**：包含 **2.67 ms 不对称 STFT 视频低延迟模式**（看 B站/YouTube/电影告别音画不同步）与音乐高解析模式。

2. **原汁原味 AOMedia OBR v2 双耳渲染（3OA 锁定）**
   - 原样保留 Google/AOMedia 开源 OBR v2 声学滤波器（自带面向 HD 650 / 开放式大耳调校的自然明亮补偿，搭配 **Sennheiser HD 490 Pro** 不发暗、不闷糊）。
   - 双组架构（Ambient + Direct）防止人声过湿与混响叠加，并采用无损共享 FDL 2-IFFT 优化（单核 CPU 实测仅 **3.3%**，音频线程 **0 堆内存分配**）。

3. **对标 Dolby Access + APL Virtuoso 的现代桌面体验**
   - **三大模块**：① 环绕声虚拟化（带 APL 风格实时 360° 声场雷达） ② 音量均衡器（Volume Leveler，默认关闭，内置隐藏 `-1.0 dBTP` 安全防爆音限制器） ③ 图示 10 段 EQ / AutoEq PEQ `.txt` 导入（针对 HD 490 Pro 默认关闭）。
   - **全局快捷键 `Win+Alt+V` + Windows 11 HDR 风格右侧毛玻璃弹窗**：等响度延迟对齐平滑淡入淡出切换；弹窗渐隐后自动 `SW_HIDE` 保护 VRR/MPO，真独占全屏游戏自动静默。
   - **耳机 / 家庭影院（5.1/7.1）一键切换**：自动识别 2ch 耳机 DAC（如 SMSL）并禁用家庭影院开关；接 5.1/7.1 功放/音箱时自动启用 3OA max-rE 多声道矩阵与 LFE `-10 dB` 校准。

4. **Windows 免折腾自动路由 + 崩溃防失联看门狗**
   - 应用级自动路由（无需接管整个系统声音）：打开 Spotify 一键接入；自动识别并保护语音软件（Discord / 微信 / QQ / 腾讯会议直通不加延迟）。
   - **常驻 7.1 虚拟通道无缝切换**：音乐自动 3OA 上混，游戏输出 5.1/7.1 时 **150 ms 自动切入「原生 7.1 零上混延迟直通」**（20 秒粘滞防剧情暂停误切），支持预注册 Windows 游戏 7.1 预设。
   - 独立低开销 **`spatial_watchdog.exe`**（空闲 `0.00% CPU`）：即使主程序被任务管理器强杀或异常崩溃，看门狗毫秒级还原所有被路由应用至系统默认设备，绝不留“没声音的孤儿应用”。

---

## 快速上手（针对已有 VB-Matrix / VB-Cable 用户）

1. **一次设为常驻 7.1 / 48 kHz（推荐，音乐与游戏从此免切换）**：
   - 点击软件底部「**7.1 面板**」打开 Windows `mmsys.cpl`。
   - 选中你的虚拟通道（如 `CABLE Input` 或 `VBMatrix In 1`）→ 点击「配置」→ 选择 **7.1 环绕声**；并在「属性 → 高级」设为 **24 位 / 48000 Hz**。
   - 如尚未安装虚拟声卡，软件首页会自动展示「3 步安全引导」（含安装前默认设备快照与一键还原，防止安装器劫持默认耳机/麦克风）。
2. **启动 `build/SpatialStage.exe`**：
   - 软件自动锁定物理耳机 DAC（如 `耳机 (SMSL USB AUDIO)`，开启 WASAPI `RAW` 模式），并在「正在播放的应用」中列出 `Spotify.exe`。
   - 勾选 `Spotify.exe` 即刻享受 3OA + OBR 实时空间环绕声；按 **`Win+Alt+V`** 随时等响度盲听对比原声与环绕声！

---

## 离线无损盲听对比工具 (`render_wav_bench.exe`)

想先用 HD 490 Pro 离线盲听对比原声、`WideStage3OA (90° / 135° / 30° / 视频低延迟)`、`Eary Ref` 与 `2.0 虚拟监听` 的真实听感？

```powershell
.\build\render_wav_bench.exe "D:\path\to\your_song.wav" ".\audition_out"
```

生成的 7 个等响度 32-bit Float WAV 可直接拖入播放器盲听对比。

---

## 编译与自检测试

需 Visual Studio 2022 Build Tools (MSVC C++20) + CMake + Ninja：

```cmd
call C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DOBR_EMBED_3OA_ONLY=ON
cmake --build build -j
```

自动化验证套件：
- `build\dsp_tests.exe`：3OA SH 精度、对称/不对称 STFT 精确延迟、0°–180° 相位扫描、16-SH 全通各向同性与反相平坦度、LR4 100 Hz 锁相、**0 实时堆内存分配**与 CPU 性能门禁。
- `build\audio_bridge_tests.exe`：`±200 ppm` 时钟漂移 + 500 ms 断流拷机、家庭影院 7.1 通道与 LFE `-10 dB` 验证、零 `OpenProcess` 会话解析与语音过滤测试。
- `build\calibrate_modes.exe`：多风格音乐频谱 BS.1770 LUFS 标定与 3 信号 4 频段明暗中性检查。

完整技术研究与红队审计归档见 [`docs/`](docs/) 目录。

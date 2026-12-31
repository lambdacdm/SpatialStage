(() => {
  const TRACKS = {
    t1_vocal: {
      title: "Never Again — raja_ffm (CC BY 3.0)",
      hallZh: ["商业影院大厅", "物理混响 · 4.5 m"],
      hallEn: ["Cinema Hall", "Hall Reverb · 4.5 m"],
      wsZh: ["创意工坊 · 8D 绕头", "双箱 60° 顺时针"],
      wsEn: ["Workshop · 8D Orbit", "Dual 60° Orbit"],
      hintsZh: {
        dry: "原声：声音基本缩在两耳中间。",
        passive71: "传统被动 7.1：听听人声，有点发空、发虚。",
        fp12: "SpatialStage 135°：人声还在正前面，吉他和鼓往两边散开了。",
        hall: "影院大厅（4.5 m 混响）：能明显听出大片影厅的环绕空间和距离感，但人声没糊。",
        workshop: "8D 绕头：两只虚拟音箱隔着 60° 围着脑袋顺时针转圈。"
      },
      hintsEn: {
        dry: "Dry stereo: standard headphone playback, mostly inside the head.",
        passive71: "Passive 7.1 matrix: listen to the vocal, slightly hollow and phasey.",
        fp12: "SpatialStage 135°: lead vocal stays up front while guitars and drums open outward.",
        hall: "Cinema Hall (4.5 m): real movie-theater room space and distance without washing out the vocal.",
        workshop: "8D Orbit: two virtual speakers 60° apart circling clockwise around your head."
      }
    },
    t2_orchestra: {
      title: "Ride The Wind — Scott Buckley (CC BY 4.0)",
      hallZh: ["交响音乐厅", "物理混响 · 6.0 m"],
      hallEn: ["Concert Hall", "Hall Reverb · 6.0 m"],
      wsZh: ["创意工坊 · 教堂穹顶", "头顶聚声 · 宏伟石壁"],
      wsEn: ["Workshop · Cathedral", "Overhead Stone Dome"],
      hintsZh: {
        dry: "原声：大编制在耳机里还是挤在一起。",
        passive71: "传统被动 7.1：弦乐拉宽了，但听着有点反相发虚。",
        fp12: "SpatialStage 135°：乐器铺开了，主唱还是干干净净的。",
        hall: "交响音乐厅（6.0 m 混响）：像坐在音乐厅中前排听现场，残响和纵深一下就出来了。",
        workshop: "教堂穹顶：声音往头顶上飘，石墙回音很明显。"
      },
      hintsEn: {
        dry: "Dry stereo: even a full orchestra still feels cramped inside headphones.",
        passive71: "Passive 7.1 matrix: wider strings, but noticeably hollow.",
        fp12: "SpatialStage 135°: instruments open up while the solo vocal stays clear.",
        hall: "Concert Hall (6.0 m): feels like sitting mid-front in a real symphony hall.",
        workshop: "Cathedral Dome: sound rises overhead with stone reflections."
      }
    },
    t3_synth: {
      title: "Falls Through Walls (80s edit) — dotjot (CC BY 3.0)",
      hallZh: ["商业影院大厅", "物理混响 · 4.5 m"],
      hallEn: ["Cinema Hall", "Hall Reverb · 4.5 m"],
      wsZh: ["创意工坊 · 节拍罗盘", "随鼓点步进 8 方位"],
      wsEn: ["Workshop · Beat Compass", "8-Step Beat Sync"],
      hintsZh: {
        dry: "原声：先听听底鼓有多干脆，合成器有多宽。",
        passive71: "传统被动 7.1：鼓点变软了，高频边缘有点飘。",
        fp12: "SpatialStage 135°：底鼓没糊，高频没水声，周围一圈都包住了。",
        hall: "影院大厅（4.5 m 混响）：整个大厅空间拉开了，低频收得还是利落。",
        workshop: "节拍罗盘：跟着鼓点走，每拍顺时针跳 45° 绕一圈。"
      },
      hintsEn: {
        dry: "Dry stereo: check how tight the kick is and how wide the synths sit.",
        passive71: "Passive 7.1 matrix: drums soften and synth edges go phasey.",
        fp12: "SpatialStage 135°: punchy kick, clean highs with no grit, wide surround wrap.",
        hall: "Cinema Hall (4.5 m): larger room while keeping the low end tight.",
        workshop: "Beat Compass: locks to the beat and steps 45° clockwise on every hit."
      }
    }
  };

  const MODES = ["dry", "passive71", "fp12", "hall", "workshop"];

  const I18N_EN = {
    nav_listen: "Listen A/B",
    nav_workshop: "Workshop",
    nav_details: "Features",
    nav_bench: "Benchmarks",
    btn_dl_short: "Download",
    hero_h1: "Open-source spatial audio for Windows",
    hero_sub: "Put on your headphones and experience top-tier real-time spatial audio that steps outside your head. Built-in Spatial Workshop lets you shape sound any way you want using plain language, alongside 8,849 AutoEq headphone profiles and Cinema & Concert Hall rooms. Free, MIT open source, portable.",
    hero_dl: "Download for Windows (v1.9.0)",
    hero_ab: "Put on headphones, listen A/B ↓",
    hero_facts: "Windows 10/11 · ~11 MB portable · MIT · Headphones & 5.1/7.1 speakers",
    ab_h2: "Put on headphones and flip the switches",
    ab_p: "All 3 clips below were recorded straight from the app and loudness-matched so louder never fools your ears. Click any mode or press 1–5 while playing.",
    tr1: "Vocal Pop · Never Again",
    tr2: "Orchestral · Ride The Wind",
    tr3: "80s Synth · Falls Through Walls",
    m_dry: "Dry Stereo",
    m_dry_s: "Unprocessed",
    m_p71: "Passive 7.1",
    m_p71_s: "Legacy matrix",
    m_fp12: "SpatialStage 135°",
    m_fp12_s: "Default Music",
    deck_keys: "SPACE Play · 1–5 Switch",
    ws_h2: "Spatial Workshop",
    ws_p: "Alongside everyday Music, Movie, and Game presets, the Workshop comes with 14 playful 3D effects. Describe any spatial idea in plain words, copy the prompt to any AI (ChatGPT, DeepSeek, Claude, Gemini), and paste the script back to hear it live as sources move on the 3D dome.",
    ws_14_t: "14 built-in effects",
    ws_14_p: "8D Dual-Speaker Orbit, Canyon Echo, Doppler Flyby, Beat Compass, ASMR, Cathedral Dome, Silent Chamber, 3D Spiral, 7.1 Orbit, Next Door Wall, Campus Horn, Downstairs Sub-Bass, and more. Your slider tweaks stay remembered.",
    jmp_8d: "Hear 8D Orbit ↑",
    jmp_dome: "Hear Cathedral Dome ↑",
    jmp_beat: "Hear Beat Compass ↑",
    ws_ai_t: "Don't code? Let any AI write it, paste it back and listen",
    d1_h: "Music, movies, and games",
    d1_1_t: "Wide soundstage, no metallic grit",
    d1_1_p: "Most virtual surround makes vocals hollow and highs splashy. SpatialStage uses a custom separation engine so lead vocals and drums stay solid up front while ambience spreads naturally without listening fatigue.",
    d1_2_t: "Cinema and Concert Hall",
    d1_2_p: "Beyond the default listening room, switch to Cinema or Symphony Concert Hall and drag the distance anywhere from 0.8 to 10 m. Movies and orchestral tracks breathe instead of feeling boxed in.",
    d1_3_t: "Low-latency gaming, clean voice chat",
    d1_3_p: "Games outputting 5.1/7.1 automatically run through a low-latency direct path (~18–22 ms Exclusive). Pick specific apps or toggle Global while Discord, WeChat, and meetings stay dry. Press Win+Alt+V anytime to compare, and system audio automatically restores if the app ever closes unexpectedly.",
    d2_h: "Headphones, hearing, and ear models",
    d2_lead: "No need to juggle Equalizer APO and scattered config files.",
    dt_eq: "Pro-Q EQ",
    dt_ear: "Hearing & Ears",
    dt_app: "Apps & Diag",
    d2_1_t: "8,849 AutoEq + Pro-Q",
    d2_1_p: "Search your headphones for instant HD 650, Harman, or Flat curves. Drag nodes and scroll Q on the 16-band canvas with auto loudness balance so extra gain never tricks your ears.",
    d2_2_t: "1-Minute L/R Hearing Balance",
    d2_2_p: "Feel like vocals pull slightly left or right? Run the 6-band L/R test to gently recenter the vocal image. (Listening preference only; not medical advice.)",
    d2_3_t: "4 Ear Models + Personal .sofa",
    d2_3_p: "Everyone's ears hear front-to-back space differently. Pick from 4 measured ear models (KU100, KEMAR, SADIE II) or load your own .sofa file, all working with Cinema and Concert Hall rooms.",
    bm_h2: "Benchmarks & paper",
    bm_p: "For the math and objective measurements, the repo includes a 10-page technical paper and reproducible scripts. Every release is checked automatically so default music playback stays unchanged.",
    bm_pdf: "Read Paper PDF ↗",
    tb_m: "Metric (48 kHz · Compiled C++20)",
    tb_p71: "Passive 7.1",
    tb_sub: "Subtractive 7.1",
    tb_1: "7-Track Envelopment IACC (lower = wider)",
    tb_2: "6–10 kHz Timbre Deviation (lower = truer)",
    tb_3: "9-Tone Grit Full / >4 kHz (lower = cleaner)",
    tb_4: "+6 dB Pop Pan Separation (ILD / ITD)",
    tb_5: "90° Cinema Hard-L Localization (monotonic)",
    dl_h2: "Getting started",
    dl_s1: "Grab the portable zip from GitHub Releases, unzip, and open SpatialStage.exe.",
    dl_s2: "On first run, install a free virtual cable (VB-CABLE or Voicemeeter) and set it to 7.1 in Windows Sound.",
    dl_s3: "Pick your headphones, check the apps you want (or turn on Global), and press Win+Alt+V anytime to compare.",
    dl_main: "Download SpatialStage v1.9.0",
    dl_gh: "Source on GitHub",
    ft_mit: "MIT open source",
    ft_lic: "Third-Party & Dataset Licenses",
    ft_aud: "Demo audio (CC BY, loudness-matched & spatially processed):"
  };

  const I18N_ZH = {};
  document.querySelectorAll("[data-i18n]").forEach((el) => {
    I18N_ZH[el.dataset.i18n] = el.innerHTML;
  });

  let lang = (navigator.language || "zh").toLowerCase().startsWith("zh") ? "zh" : "en";
  let currentTrack = "t1_vocal";
  let currentMode = "fp12";

  // Web Audio 5-stem sample-locked player
  let ctx = null;
  let masterGain = null;
  let splitter = null;
  let analyserL = null;
  let analyserR = null;
  const cache = {};
  let sources = null;
  let isPlaying = false;
  let startedAt = 0;
  let offsetSec = 0;
  let durationSec = 22.0;

  const playBtn = document.getElementById("playBtn");
  const seekBar = document.getElementById("seekBar");
  const volBar = document.getElementById("volBar");
  const timeReadout = document.getElementById("timeReadout");
  const activeTrackTitle = document.getElementById("activeTrackTitle");
  const ledDot = document.getElementById("ledDot");
  const srStateText = document.getElementById("srStateText");
  const modeListenHint = document.getElementById("modeListenHint");
  const hallModeName = document.getElementById("hallModeName");
  const hallModeSub = document.getElementById("hallModeSub");
  const wsModeName = document.getElementById("wsModeName");
  const wsModeSub = document.getElementById("wsModeSub");
  const scopeCanvas = document.getElementById("scopeCanvas");
  const scopeCtx = scopeCanvas.getContext("2d");
  const widthMeter = document.getElementById("widthMeter");

  function fmtTime(sec) {
    const s = Math.max(0, Math.floor(sec));
    return `${String(Math.floor(s / 60)).padStart(2, "0")}:${String(s % 60).padStart(2, "0")}`;
  }

  function updateTrackLabels() {
    const tr = TRACKS[currentTrack];
    activeTrackTitle.textContent = tr.title;
    const h = lang === "zh" ? tr.hallZh : tr.hallEn;
    const w = lang === "zh" ? tr.wsZh : tr.wsEn;
    hallModeName.textContent = h[0];
    hallModeSub.textContent = h[1];
    wsModeName.textContent = w[0];
    wsModeSub.textContent = w[1];
    modeListenHint.textContent = (lang === "zh" ? tr.hintsZh : tr.hintsEn)[currentMode];
  }

  function applyLang(nextLang) {
    lang = nextLang;
    document.documentElement.lang = lang === "zh" ? "zh-CN" : "en";
    const dict = lang === "zh" ? I18N_ZH : I18N_EN;
    document.querySelectorAll("[data-i18n]").forEach((el) => {
      const k = el.dataset.i18n;
      if (dict[k] !== undefined) el.innerHTML = dict[k];
    });
    document.getElementById("langToggle").textContent = lang === "zh" ? "EN" : "中文";
    updateTrackLabels();
  }

  function ensureAudioContext() {
    if (!ctx) {
      const AC = window.AudioContext || window.webkitAudioContext;
      ctx = new AC();
      masterGain = ctx.createGain();
      masterGain.gain.value = Number(volBar.value) / 100;
      splitter = ctx.createChannelSplitter(2);
      analyserL = ctx.createAnalyser();
      analyserR = ctx.createAnalyser();
      analyserL.fftSize = 256;
      analyserR.fftSize = 256;
      analyserL.smoothingTimeConstant = 0.78;
      analyserR.smoothingTimeConstant = 0.78;
      masterGain.connect(ctx.destination);
      masterGain.connect(splitter);
      splitter.connect(analyserL, 0);
      splitter.connect(analyserR, 1);
    }
    if (ctx.state === "suspended") ctx.resume();
  }

  async function loadTrackBuffers(trackId) {
    if (cache[trackId]) return cache[trackId];
    ensureAudioContext();
    ledDot.className = "led is-loading";
    srStateText.textContent = "LOADING...";
    const entries = await Promise.all(
      MODES.map(async (m) => {
        const res = await fetch(`audio/${trackId}_${m}.mp3?v=4`);
        if (!res.ok) throw new Error(`HTTP ${res.status}`);
        const buf = await ctx.decodeAudioData(await res.arrayBuffer());
        return [m, buf];
      })
    );
    const map = {};
    entries.forEach(([m, buf]) => { map[m] = buf; });
    cache[trackId] = map;
    return map;
  }

  function stopSources() {
    if (!sources) return;
    Object.values(sources).forEach(({ src, gain }) => {
      try { src.stop(); } catch (_) {}
      try { src.disconnect(); gain.disconnect(); } catch (_) {}
    });
    sources = null;
  }

  function getCurrentPos() {
    if (!isPlaying || !ctx) return offsetSec;
    return (offsetSec + (ctx.currentTime - startedAt)) % durationSec;
  }

  function startPlaybackAt(trackId, posSec) {
    const map = cache[trackId];
    if (!map) return;
    stopSources();
    durationSec = map.dry.duration || 22.0;
    const clampedPos = ((posSec % durationSec) + durationSec) % durationSec;
    const t0 = ctx.currentTime + 0.02;
    sources = {};
    MODES.forEach((m) => {
      const src = ctx.createBufferSource();
      src.buffer = map[m];
      src.loop = true;
      src.loopStart = 0;
      src.loopEnd = durationSec;
      const g = ctx.createGain();
      g.gain.setValueAtTime(m === currentMode ? 1.0 : 0.0, t0);
      src.connect(g);
      g.connect(masterGain);
      src.start(t0, clampedPos);
      sources[m] = { src, gain: g };
    });
    startedAt = t0;
    offsetSec = clampedPos;
    isPlaying = true;
    playBtn.classList.add("is-playing");
    ledDot.className = "led is-live";
    srStateText.textContent = "LIVE · 48 kHz · -14.0 LUFS";
    startScopeLoop();
  }

  function pausePlayback() {
    if (!isPlaying) return;
    offsetSec = getCurrentPos();
    stopSources();
    isPlaying = false;
    playBtn.classList.remove("is-playing");
    ledDot.className = "led";
    srStateText.textContent = "PAUSED · -14.0 LUFS";
    stopScopeLoop();
    drawScopeFrame();
  }

  function selectMode(mode) {
    if (!MODES.includes(mode)) return;
    currentMode = mode;
    document.querySelectorAll(".mode-key-btn").forEach((b) => {
      const active = b.dataset.mode === mode;
      b.classList.toggle("is-active", active);
      b.setAttribute("aria-checked", active ? "true" : "false");
    });
    updateTrackLabels();
    if (isPlaying && sources && ctx) {
      const now = ctx.currentTime;
      MODES.forEach((m) => {
        const g = sources[m].gain.gain;
        g.cancelScheduledValues(now);
        g.setValueAtTime(g.value, now);
        g.linearRampToValueAtTime(m === mode ? 1.0 : 0.0, now + 0.018);
      });
    }
  }

  async function selectTrack(trackId, autoPlay = false) {
    if (!TRACKS[trackId]) return;
    const wasPlaying = isPlaying || autoPlay;
    if (isPlaying) pausePlayback();
    currentTrack = trackId;
    offsetSec = 0;
    seekBar.value = "0";
    document.querySelectorAll(".deck-tab").forEach((b) => {
      const active = b.dataset.track === trackId;
      b.classList.toggle("is-active", active);
      b.setAttribute("aria-selected", active ? "true" : "false");
    });
    updateTrackLabels();
    timeReadout.textContent = "00:00 / 00:22";
    if (wasPlaying) {
      try {
        await loadTrackBuffers(trackId);
        if (currentTrack === trackId) startPlaybackAt(trackId, 0);
      } catch (_) {
        ledDot.className = "led";
        srStateText.textContent = "AUDIO LOAD ERROR";
      }
    }
  }

  playBtn.addEventListener("click", async () => {
    if (isPlaying) { pausePlayback(); return; }
    try {
      await loadTrackBuffers(currentTrack);
      startPlaybackAt(currentTrack, offsetSec);
    } catch (_) {
      ledDot.className = "led";
      srStateText.textContent = "AUDIO LOAD ERROR";
    }
  });

  seekBar.addEventListener("input", () => {
    const pos = (Number(seekBar.value) / 1000) * durationSec;
    timeReadout.textContent = `${fmtTime(pos)} / ${fmtTime(durationSec)}`;
    if (isPlaying && cache[currentTrack]) startPlaybackAt(currentTrack, pos);
    else offsetSec = pos;
  });

  volBar.addEventListener("input", () => {
    if (masterGain && ctx) masterGain.gain.setTargetAtTime(Number(volBar.value) / 100, ctx.currentTime, 0.015);
  });

  document.querySelectorAll(".deck-tab").forEach((b) => {
    b.addEventListener("click", () => selectTrack(b.dataset.track, false));
  });

  document.querySelectorAll(".mode-key-btn").forEach((b) => {
    b.addEventListener("click", () => selectMode(b.dataset.mode));
  });

  document.querySelectorAll(".inline-jump").forEach((b) => {
    b.addEventListener("click", async () => {
      document.getElementById("listen").scrollIntoView({ behavior: "smooth" });
      selectMode(b.dataset.jumpMode || "workshop");
      await selectTrack(b.dataset.jumpTrack, true);
    });
  });

  document.querySelectorAll(".shot-tab").forEach((b) => {
    b.addEventListener("click", () => {
      document.querySelectorAll(".shot-tab").forEach((x) => {
        x.classList.toggle("is-active", x === b);
        x.setAttribute("aria-selected", x === b ? "true" : "false");
      });
      document.getElementById("detailShotImg").src = b.dataset.detailImg;
    });
  });

  document.getElementById("langToggle").addEventListener("click", () => {
    applyLang(lang === "zh" ? "en" : "zh");
  });

  window.addEventListener("keydown", (e) => {
    const tag = (e.target && e.target.tagName) || "";
    if (tag === "INPUT" || tag === "TEXTAREA") return;
    if (e.key >= "1" && e.key <= "5") {
      selectMode(MODES[Number(e.key) - 1]);
    } else if (e.code === "Space") {
      const r = document.getElementById("listen").getBoundingClientRect();
      if (r.top < window.innerHeight && r.bottom > 0) {
        e.preventDefault();
        playBtn.click();
      }
    }
  });

  const bufL = new Float32Array(256);
  const bufR = new Float32Array(256);
  let smSmooth = -6.0;
  let scopeRafId = 0;

  function drawScopeFrame() {
    const w = scopeCanvas.width;
    const h = scopeCanvas.height;
    scopeCtx.clearRect(0, 0, w, h);

    scopeCtx.strokeStyle = "#222733";
    scopeCtx.lineWidth = 1;
    scopeCtx.beginPath();
    scopeCtx.moveTo(0, h * 0.5);
    scopeCtx.lineTo(w, h * 0.5);
    scopeCtx.stroke();

    const waveW = w * 0.74;
    const cx = w * 0.87;
    const cy = h * 0.5;
    const rad = Math.min(w * 0.1, h * 0.42);
    scopeCtx.strokeStyle = "#262c3a";
    scopeCtx.beginPath();
    scopeCtx.arc(cx, cy, rad, 0, Math.PI * 2);
    scopeCtx.stroke();

    if (isPlaying && analyserL && analyserR) {
      const pos = getCurrentPos();
      seekBar.value = String(Math.round((pos / durationSec) * 1000));
      timeReadout.textContent = `${fmtTime(pos)} / ${fmtTime(durationSec)}`;

      analyserL.getFloatTimeDomainData(bufL);
      analyserR.getFloatTimeDomainData(bufR);

      let eM = 1e-8, eS = 1e-8;
      for (let i = 0; i < bufL.length; i++) {
        const m = 0.5 * (bufL[i] + bufR[i]);
        const s = 0.5 * (bufL[i] - bufR[i]);
        eM += m * m;
        eS += s * s;
      }
      smSmooth = 0.86 * smSmooth + 0.14 * Math.max(-24, Math.min(12, 10 * Math.log10(eS / eM)));
      widthMeter.textContent = `S/M ${smSmooth >= 0 ? "+" : ""}${smSmooth.toFixed(1)} dB`;

      scopeCtx.lineWidth = 1.5;
      scopeCtx.strokeStyle = "rgba(143, 152, 171, 0.5)";
      scopeCtx.beginPath();
      for (let i = 0; i < bufL.length; i++) {
        const x = (i / (bufL.length - 1)) * waveW;
        const y = h * 0.5 - bufL[i] * h * 0.42;
        if (i === 0) scopeCtx.moveTo(x, y); else scopeCtx.lineTo(x, y);
      }
      scopeCtx.stroke();

      scopeCtx.strokeStyle = "#36d1ff";
      scopeCtx.beginPath();
      for (let i = 0; i < bufR.length; i++) {
        const x = (i / (bufR.length - 1)) * waveW;
        const y = h * 0.5 - bufR[i] * h * 0.42;
        if (i === 0) scopeCtx.moveTo(x, y); else scopeCtx.lineTo(x, y);
      }
      scopeCtx.stroke();

      scopeCtx.fillStyle = "rgba(54, 209, 255, 0.85)";
      for (let i = 0; i < bufL.length; i += 2) {
        const mid = 0.5 * (bufL[i] + bufR[i]);
        const side = 0.5 * (bufL[i] - bufR[i]);
        const px = cx + Math.max(-1, Math.min(1, side * 2.2)) * rad;
        const py = cy - Math.max(-1, Math.min(1, mid * 1.9)) * rad;
        scopeCtx.fillRect(px - 1, py - 1, 2, 2);
      }
    } else {
      scopeCtx.strokeStyle = "rgba(143, 152, 171, 0.35)";
      scopeCtx.lineWidth = 1.2;
      scopeCtx.beginPath();
      scopeCtx.moveTo(0, h * 0.5);
      scopeCtx.lineTo(waveW, h * 0.5);
      scopeCtx.stroke();
      widthMeter.textContent = "S/M —";
    }
  }

  function scopeTick() {
    drawScopeFrame();
    if (isPlaying) scopeRafId = requestAnimationFrame(scopeTick);
    else scopeRafId = 0;
  }

  function startScopeLoop() {
    if (!scopeRafId) scopeRafId = requestAnimationFrame(scopeTick);
  }

  function stopScopeLoop() {
    if (scopeRafId) {
      cancelAnimationFrame(scopeRafId);
      scopeRafId = 0;
    }
  }

  applyLang(lang);
  drawScopeFrame();
})();

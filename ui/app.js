// FrameForge UI. Talks to the native app through WebView2 messages:
//   UI -> app:  {type: "mode", mode}, {type: "split", on}, {type: "splitPos", x}, {type: "fullscreen"},
//               {type: "snapshot"}, {type: "statsOverlay", on}, {type: "pickWindow"}, {type: "setting", key, value},
//               {type: "slot", x, y, w, h}   (where the live picture goes, in CSS pixels)
//   app -> UI:  {type: "stats", ...}, {type: "source", name, live}, {type: "mode", mode}
// Opened in a normal browser (no WebView2), it runs on demo numbers so the design can be checked.

const host = window.chrome && window.chrome.webview;
const send = (msg) => host && host.postMessage(msg);
const $ = (id) => document.getElementById(id);

const MODE_TEXT = {
  fast: "Follows the motion between frames. Sharpest in-between frames.",
  blend: "Cross-fades between real frames. Never tears; fast motion can look doubled.",
  off: "Real frames only, for comparing. No in-between frames.",
};
const MODE_NAME = { fast: "Fast", blend: "Blend", off: "Off" };

// ---- Navigation ----
document.querySelectorAll(".nav-item").forEach((b) =>
  b.addEventListener("click", () => {
    document.querySelectorAll(".nav-item").forEach((x) => x.classList.toggle("active", x === b));
    document.querySelectorAll(".page").forEach((p) => p.classList.toggle("active", p.id === "page-" + b.dataset.page));
    send({ type: "page", name: b.dataset.page });
    reportSlot();
  })
);

// ---- Mode ----
function showMode(mode) {
  document.querySelectorAll("#mode button").forEach((x) => x.classList.toggle("on", x.dataset.mode === mode));
  $("mode-text").textContent = MODE_TEXT[mode];
  $("lbl-mode").textContent = MODE_NAME[mode];
  // Ghost reduction only applies to Blend.
  $("ghost-row").classList.toggle("hidden", mode !== "blend");
  $("ghost").classList.toggle("hidden", mode !== "blend");
  $("fade-row").classList.toggle("hidden", mode === "off");
}
// Fade: Quick finishes each fade in half the time (less delay), Full spreads it evenly (smoothest).
document.querySelectorAll("#fade-seg button").forEach((b) =>
  b.addEventListener("click", () => {
    document.querySelectorAll("#fade-seg button").forEach((x) => x.classList.toggle("on", x === b));
    send({ type: "fade", value: Number(b.dataset.fade) });
  })
);
// Output frame rate: quick switch here, same setting as Settings > Output frame rate.
function showFps(v) {
  document.querySelectorAll("#fps-seg button").forEach((x) => x.classList.toggle("on", x.dataset.fps === String(v)));
  $("set-fps").value = String(v);
}
document.querySelectorAll("#fps-seg button").forEach((b) =>
  b.addEventListener("click", () => { showFps(b.dataset.fps); send({ type: "setting", key: "fps", value: b.dataset.fps }); })
);
$("set-fps").addEventListener("change", (e) => showFps(e.target.value));
$("ghost").addEventListener("input", (e) => {
  $("ghost-val").textContent = e.target.value + "%";
  send({ type: "ghost", value: e.target.value / 100 });
});
$("tg-pacing").addEventListener("click", (e) => {
  const on = !e.currentTarget.classList.contains("on");
  e.currentTarget.classList.toggle("on", on);
  send({ type: "pacing", on });
});
$("tg-calm").addEventListener("click", (e) => {
  const on = !e.currentTarget.classList.contains("on");
  e.currentTarget.classList.toggle("on", on);
  send({ type: "calmMotion", on });
});
$("tg-deband").addEventListener("click", (e) => {
  const on = !e.currentTarget.classList.contains("on");
  e.currentTarget.classList.toggle("on", on);
  send({ type: "deband", on });
});
document.querySelectorAll("#mode button").forEach((b) =>
  b.addEventListener("click", () => { showMode(b.dataset.mode); send({ type: "mode", mode: b.dataset.mode }); })
);

// ---- Before/after split ----
const preview = $("preview");
let splitX = 0.5;
function placeSplit() {
  $("split-line").style.left = splitX * 100 + "%";
  $("split-handle").style.left = splitX * 100 + "%";
}
function setSplit(on) {
  preview.classList.toggle("no-split", !on);
  $("btn-split").classList.toggle("on", on);
  send({ type: "split", on });
}
$("btn-split").addEventListener("click", () => setSplit(preview.classList.contains("no-split")));

// ---- Sharpen (AMD FSR 1) ----
$("tg-sharpen").addEventListener("click", (e) => {
  const on = !e.currentTarget.classList.contains("on");
  e.currentTarget.classList.toggle("on", on);
  showSharpenOn(on);
  send({ type: "sharpen", on });
});
$("sharpness").addEventListener("input", (e) => send({ type: "sharpness", value: e.target.value / 100 }));
$("split-handle").addEventListener("pointerdown", (e) => {
  const h = e.currentTarget;
  h.setPointerCapture(e.pointerId);
  const move = (ev) => {
    const r = preview.getBoundingClientRect();
    splitX = Math.min(0.95, Math.max(0.05, (ev.clientX - r.left) / r.width));
    placeSplit();
    send({ type: "splitPos", x: splitX });
  };
  const up = () => { h.removeEventListener("pointermove", move); h.removeEventListener("pointerup", up); };
  h.addEventListener("pointermove", move);
  h.addEventListener("pointerup", up);
});
placeSplit();

// ---- Clicking the game picture clicks the stream at the same spot ----
$("preview-slot").addEventListener("click", (e) => {
  if (!isLive || isFullscreen) return;
  const r = e.currentTarget.getBoundingClientRect();
  send({ type: "gameClick", u: (e.clientX - r.left) / r.width, v: (e.clientY - r.top) / r.height });
});

// ---- Toggles and buttons ----
$("tg-stats").addEventListener("click", (e) => {
  const on = !e.currentTarget.classList.contains("on");
  e.currentTarget.classList.toggle("on", on);
  send({ type: "statsOverlay", on });
});
$("btn-snap").addEventListener("click", () => send({ type: "snapshot" }));
$("btn-full").addEventListener("click", () => send({ type: "fullscreen" }));
$("btn-play").addEventListener("click", () => send({ type: "fullscreen" }));
$("btn-pick").addEventListener("click", () => send({ type: "pickWindow" }));
$("btn-refresh").addEventListener("click", () => send({ type: "pickWindow" }));
// Deband and calm-in-motion are part of the sharpening pass: they do nothing while Sharpen is off.
function showSharpenOn(on) {
  $("sharpness").disabled = !on;
  for (const id of ["tg-deband", "tg-calm"]) {
    $(id).disabled = !on;
    $(id).title = on ? "" : "Turn Sharpen on to use this";
  }
}
// Saved settings from the app (sent once the page is ready).
function applySettings(s) {
  showMode(s.mode);
  showFps(s.fps);
  $("tg-sharpen").classList.toggle("on", s.sharpen);
  $("sharpness").value = Math.round(s.sharpness * 100);
  $("tg-calm").classList.toggle("on", s.calm);
  $("tg-deband").classList.toggle("on", s.deband);
  showSharpenOn(s.sharpen);
  $("tg-pacing").classList.toggle("on", s.pacing);
  document.querySelectorAll("#fade-seg button").forEach((b) => b.classList.toggle("on", Number(b.dataset.fade) === s.fade));
  $("ghost").value = Math.round(s.ghost * 100);
  $("ghost-val").textContent = Math.round(s.ghost * 100) + "%";
  $("tg-stats").classList.toggle("on", s.stats);
  $("set-search").value = String(s.search);
  $("set-thr").value = s.thr.toFixed(2);
  $("set-crop").value = s.crop;
}
["set-fps", "set-search", "set-thr", "set-crop"].forEach((id) =>
  $(id).addEventListener("change", (e) => send({ type: "setting", key: id.slice(4), value: e.target.value }))
);

// ---- Where the native picture goes ----
// The app draws the game underneath this page, so the page background gets a hole cut at the preview.
let isLive = false, isFullscreen = false;
function reportSlot() {
  const visible = $("page-stream").classList.contains("active");
  const r = $("preview-slot").getBoundingClientRect();
  send({ type: "slot", x: r.left, y: r.top, w: visible ? r.width : 0, h: visible ? r.height : 0, dpr: devicePixelRatio });
  const bg = $("bg");
  if (host && visible && isLive && !isFullscreen) {
    const L = r.left, T = r.top, R = r.right, B = r.bottom;
    bg.style.clipPath = `polygon(evenodd, 0 0, 100% 0, 100% 100%, 0 100%, 0 0, ${L}px ${T}px, ${R}px ${T}px, ${R}px ${B}px, ${L}px ${B}px, ${L}px ${T}px)`;
  } else {
    bg.style.clipPath = "none";
  }
}
new ResizeObserver(reportSlot).observe(document.body);
window.addEventListener("resize", reportSlot);

// ---- Live numbers ----
const history = { out: [], unique: [], gpu: [] };
function fmt(n, d = 1) { return Number(n).toFixed(d); }
function showStats(s) {
  $("n-out").textContent = fmt(s.output);
  $("chip-fps").textContent = Math.round(s.output);
  $("n-unique").innerHTML = fmt(s.unique) + "<small>fps</small>";
  $("n-rep").textContent = Math.round(s.repeats) + "%";
  $("n-gpu").innerHTML = fmt(s.gpu) + "<small>ms</small>";
  $("n-nomatch").textContent = s.noMatch == null ? "–" : Math.round(s.noMatch) + "%";
  if (s.delay != null) $("n-delay").innerHTML = Math.round(s.delay) + "<small>ms</small>";
  $("src-in").textContent = Math.round(s.capture);
  $("lbl-in").textContent = fmt(s.unique, 0) + " fps";
  $("lbl-out").textContent = fmt(s.output, 0) + " fps";
  if (skipSamples > 0) { skipSamples--; return; }
  for (const [k, v] of [["out", s.output], ["unique", s.unique], ["gpu", s.gpu]]) {
    history[k].push(v);
    if (history[k].length > 60) history[k].shift();
  }
  drawSpark();
  drawGraph($("graph-fps"), [[history.out, "var(--accent)"], [history.unique, "#9C7BC4"]], 0, 80);
  drawGraph($("graph-gpu"), [[history.gpu, "var(--accent)"]], 0, Math.max(4, ...history.gpu) * 1.2);
}
// Small output-fps line in the Live card: a flat line means steady pacing.
function drawSpark() {
  const svg = $("spark"), d = history.out;
  const w = svg.clientWidth || 280, h = svg.clientHeight || 60;
  svg.setAttribute("viewBox", `0 0 ${w} ${h}`);
  if (d.length < 2) return;
  const lo = Math.min(...d) - 2, hi = Math.max(...d) + 2;
  const pts = d.map((v, i) => `${(i / 59) * w},${h - 4 - ((v - lo) / (hi - lo)) * (h - 8)}`).join(" ");
  svg.innerHTML = `<polyline points="${pts}" fill="none" stroke="var(--accent)" stroke-width="2" stroke-linejoin="round"/>`;
  $("spark-range").textContent = `${fmt(Math.min(...d))}–${fmt(Math.max(...d))}`;
}
function drawGraph(svg, series, lo, hi) {
  const w = svg.clientWidth || 600, h = svg.clientHeight || 220;
  svg.setAttribute("viewBox", `0 0 ${w} ${h}`);
  let out = "";
  for (let g = 0; g <= 4; g++) {
    const y = h - (g / 4) * h;
    out += `<line x1="0" x2="${w}" y1="${y}" y2="${y}" stroke="#3B2D49" stroke-width="1"/>`;
    out += `<text x="4" y="${Math.max(12, y - 4)}" fill="#A898B8" font-size="11">${fmt(lo + (g / 4) * (hi - lo), 0)}</text>`;
  }
  for (const [data, color] of series) {
    if (data.length < 2) continue;
    const pts = data.map((v, i) => `${(i / 59) * w},${h - ((v - lo) / (hi - lo)) * h}`).join(" ");
    out += `<polyline points="${pts}" fill="none" stroke="${color}" stroke-width="2" stroke-linejoin="round"/>`;
  }
  svg.innerHTML = out;
}

function updatePreviewState() {
  const showPicture = isLive && !isFullscreen;
  preview.classList.toggle("live", showPicture);
  $("placeholder-text").textContent = isFullscreen
    ? "Playing fullscreen. Ctrl+Alt+F brings you back."
    : isLive ? "Live game picture" : "Pick your stream window. It can't be minimized.";
  reportSlot();
}
let skipSamples = 0;
function showSource(name, live) {
  if (live && !isLive) {  // new source: start the graphs fresh and skip the half-empty first second
    for (const k in history) history[k].length = 0;
    skipSamples = 1;
  }
  isLive = live;
  $("src-name").textContent = name || "No window picked";
  $("chip-src").textContent = name || "";
  $("src-status").classList.toggle("off", !live);
  $("src-status").querySelector("b").textContent = live ? "Capturing" : "Not capturing";
  if (!live) $("src-in").textContent = "0";
  updatePreviewState();
}

// ---- Window picker ----
function showWindows(list) {
  const menu = $("menu");
  menu.innerHTML = "";
  if (!list.length) {
    menu.innerHTML = '<div class="empty">No windows to capture. If your stream is minimized, restore it and refresh.</div>';
  }
  for (const w of list) {
    const b = document.createElement("button");
    b.textContent = w.title;
    b.addEventListener("click", () => { menu.classList.remove("open"); send({ type: "pick", id: w.id }); });
    menu.appendChild(b);
  }
  menu.classList.add("open");
}

// ---- Notices ----
let toastTimer;
function toast(text) {
  const t = $("toast");
  t.textContent = text;
  t.classList.add("show");
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => t.classList.remove("show"), 3500);
}

// ---- PC check (NVIDIA / Chrome / Windows settings, read by the app) ----
function showChecks(items) {
  const box = $("checks");
  box.innerHTML = "";
  for (const c of items) {
    const row = document.createElement("div");
    row.className = "check " + c.state;
    const icon = c.state === "ok" ? "✓" : c.state === "warn" ? "!" : "i";
    row.innerHTML = `<span class="check-icon"></span><div><b></b><span class="card-text"></span></div>`;
    row.querySelector(".check-icon").textContent = icon;
    row.querySelector("b").textContent = c.name;
    row.querySelector(".card-text").textContent = c.text;
    if (c.fix) {
      const b = document.createElement("button");
      b.className = "btn small";
      b.textContent = c.state === "warn" ? "Fix" : "Open";
      b.addEventListener("click", () => send({ type: "fix", target: c.fix }));
      row.appendChild(b);
    }
    box.appendChild(row);
  }
  const bad = items.filter((c) => c.state === "warn").length;
  $("nav-check").textContent = bad ? String(bad) : "";
  $("nav-check").classList.toggle("hidden", !bad);
}
$("btn-recheck").addEventListener("click", () => send({ type: "checks" }));

if (host) {
  document.body.classList.add("hosted");
  host.addEventListener("message", (e) => {
    const m = e.data;
    if (m.type === "stats") showStats(m);
    else if (m.type === "source") { showSource(m.name, m.live); send({ type: "checks" }); }
    else if (m.type === "mode") showMode(m.mode);
    else if (m.type === "windows") showWindows(m.list);
    else if (m.type === "fullscreen") { isFullscreen = m.on; updatePreviewState(); }
    else if (m.type === "snapshot") toast("Snapshot saved");
    else if (m.type === "error") toast(m.text);
    else if (m.type === "checks") showChecks(m.items);
    else if (m.type === "settings") applySettings(m.s);
  });
  send({ type: "checks" });
  showSource("", false);
  send({ type: "ready" });
} else {
  preview.classList.add("live");
  showChecks([
    { name: "RTX Video Super Resolution", state: "ok", text: "On, quality 4 (the highest).", fix: "" },
    { name: "Stream window fullscreen", state: "warn", text: "No. Press F11 in Chrome so VSR upscales the stream.", fix: "" },
    { name: "GPU scheduling (Windows)", state: "info", text: "Windows default.", fix: "graphics" },
  ]);
  // Demo numbers for checking the design in a browser.
  setInterval(() => showStats({
    capture: 59 + Math.random(), unique: 29.6 + Math.random() * 0.8, repeats: 49 + Math.random() * 2,
    output: 59.8 + Math.random() * 0.4, gpu: 1.2 + Math.random() * 0.4, noMatch: 1 + Math.random() * 2, delay: 33,
  }), 1000);
}

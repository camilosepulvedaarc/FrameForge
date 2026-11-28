# FrameForge: smoother GTA 6 through Xbox Remote Play

**Play GTA 6 from your Xbox on your PC, smoother and sharper.** GTA 6 runs at 30 fps on console. Streamed to your PC with Xbox Remote Play, it arrives as uneven, compressed 30 fps video. FrameForge turns that into a steady 60 or 120 fps picture, sharpened for your screen. It's free and open source.

I built it because I play GTA 6 this way myself, on a 240 Hz PC screen, and the raw stream felt choppy. It works with any game you stream through xbox.com/play, and with any other window you can see on screen.

> **No login, no account, no "GTA 6 PC" download.** FrameForge never asks for your Microsoft, Xbox or Rockstar details. It only looks at the stream window you already have open. All the code is here to read. If someone sends you a "GTA 6 PC" or "GTA 6 DLSS" tool that asks for logins or disables your antivirus, don't run it.

What it does for GTA 6:

- **Drops repeated frames.** A 30 fps game in a 60 fps stream sends every picture twice. FrameForge spots the repeats and keeps only the real frames.
- **Adds in-between frames.** It turns those 30 real frames into 60 or 120 frames a second.
- **Evens out the timing.** Streams deliver frames unevenly (17, 50, 33 ms apart). Smooth pacing shows them on a steady beat.
- **Upscales and sharpens** with AMD FSR 1, and smooths the banding that compression leaves in skies and dark areas.
- **Checks your PC.** A short list shows whether the NVIDIA, Chrome and Windows settings that matter are set right.

Every number in the app is measured live on your PC. Nothing is estimated.

## Download

1. Go to [Releases](../../releases) and download **FrameForge-Setup.exe**.
2. Run it. It installs for your user only, so you don't need admin rights.
3. Windows may show **"Windows protected your PC"**, because the installer isn't code-signed. Click **More info → Run anyway**.

**To uninstall:** Settings → Apps → Installed apps → FrameForge → Uninstall. That removes everything, including logs, snapshots and saved settings.

## What you need

| | |
|---|---|
| **Windows** | Windows 11, 64-bit (tested). Windows 10 version 2004 or newer should work but isn't tested, and Windows may draw a yellow border around the captured window there. |
| **Graphics card** | Any DirectX 11 GPU. NVIDIA RTX cards also get RTX Video Super Resolution (see below). |
| **Screen** | A high refresh rate screen is best: 120, 144, 165 or 240 Hz. On a 60 Hz screen, only *Off* and *60 fps* make sense. |
| **WebView2** | Already part of Windows 11. On Windows 10, install the [WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/) if FrameForge asks for it. |
| **The stream** | Xbox Remote Play at xbox.com/play in Chrome or Edge, or any other game or video window. |

## How to use it

1. **Open FrameForge first**, from the desktop shortcut or the Start menu.
2. **Start GTA 6 on your Xbox through Remote Play** at xbox.com/play in Chrome, and press **F11** so it fills the screen. NVIDIA's RTX Video Super Resolution only upscales the video when Chrome is fullscreen.
   - FrameForge picks the window with "Xbox" in its title on its own. If it doesn't, click **Change window** and choose your stream.
   - Once FrameForge is capturing the stream, its window stays on top, even over fullscreen Chrome, so you can still reach its buttons.
   - **If Chrome is already fullscreen and you can't see FrameForge:** press the **Windows key**, type "FrameForge" and press Enter. **Alt+Tab** also works if it's already open.
3. **Pick your settings** (see the recommendations below). The live preview has a before/after split, so you can drag the handle and compare.
4. Click **Play fullscreen**. FrameForge's picture now covers the screen, and your controller still talks to the stream underneath. The mouse cursor hides after 2 seconds without moving.
5. To leave fullscreen, press **Ctrl+Alt+F**, or move the mouse and click the round **✕** in the top-right corner.

### Read this about fullscreen

FrameForge only *shows* the picture. The stream window (Chrome) keeps the focus, which is how your controller keeps working. FrameForge works to keep it that way:

- **Clicking FrameForge's own window is fine.** As soon as you let go of the mouse button, FrameForge hands focus straight back to Chrome, so you don't have to Alt+Tab. The Settings page is the exception, because it needs focus so you can type.
- **Clicks in fullscreen go to the stream,** even while the cursor is hidden.
- **Leaving fullscreen keeps the focus on the stream,** so the game doesn't pause.
- **FrameForge closes fullscreen on its own** if another app stays in front for more than a second and a half, or if the stream window is minimized, so it never hides what you're doing.

If the stream ever stops taking your controller, click the stream once or press Alt+Tab to get back to Chrome. **Ctrl+Alt+F** always gets you out of fullscreen.

## Recommended settings for GTA 6

This is what I use for GTA 6 (Xbox, 30 fps, streamed to a 1440p 240 Hz screen):

| Setting | Value |
|---|---|
| Frame generation | **Blend** |
| Output | **60 fps** |
| Sharpen (AMD FSR 1) | **On, 90%** |
| Calm in fast motion | **Off** |

Leave everything else at its default: Fade **Quick**, Smooth pacing **on**, Ghost reduction **60%**, Smooth gradients **on**.

For NVIDIA RTX cards, also turn on **RTX Video Super Resolution**: NVIDIA App → System → Video → Super Resolution, Quality **4**. Keep Chrome's "Use graphics acceleration when available" on. The **PC check** on FrameForge's Settings page shows whether all of this is set, and its **Fix** buttons open the right place.

FrameForge remembers your settings between launches.

## Hotkeys

| Keys | What it does |
|---|---|
| **Ctrl+Alt+F** | Leave fullscreen (or enter it) |
| **Ctrl+Alt+M** | Switch mode: Fast → Blend → Off |
| **Ctrl+Alt+S** | Save a snapshot (pictures for checking quality) |

If another app already uses Ctrl+Alt+F, FrameForge won't go fullscreen, because there would be no way back. Close that app and try again.

## What the settings do

- **Fast:** follows the motion between frames. It's the sharpest in-between frame, but it can tear or wobble at the edges of moving things.
- **Blend:** a smart cross-fade between real frames. It never tears. Very fast motion can look a bit doubled, and *Ghost reduction* cuts that down.
- **Off:** real frames only, with even pacing.
- **Output 60 / 120 fps:** how many frames a second are shown. 120 adds three in-between frames per real one.
- **Fade Quick / Full:** *Quick* finishes each fade in half the time (less delay). *Full* spreads it evenly (smoothest).
- **Smooth pacing:** shows real frames on a steady beat. It costs a few milliseconds of delay.
- **Sharpen:** AMD FSR 1. It upscales the stream to your screen when needed and sharpens it.
- **Calm in fast motion:** sharpens less during fast camera moves, where compression breaks the picture into blocks.
- **Smooth gradients:** removes banding in skies, smoke and dark areas. It only works while Sharpen is on.
- **Stats in fullscreen:** a small corner readout of fps and delay.

## Honest limits

- **It adds a little delay.** Measured on my PC (RTX 5070, 1440p 240 Hz, fullscreen), the added delay is about 14–19 ms with Off, 19–23 ms with Blend 60 and 25–27 ms with Blend 120. The app shows your own number under *Added delay*.
- **In-between frames are made from the stream.** They can't add detail that isn't there, and very fast motion can show traces of the doubling.
- **Developed and tested on one PC.** If something looks wrong on yours, open an issue and attach `session.log` from `%LOCALAPPDATA%\Programs\FrameForge`.

## Troubleshooting

- **"Windows protected your PC" when installing:** click *More info → Run anyway*. The installer isn't signed.
- **No picture / "Pick your stream window":** the stream window can't be minimized while FrameForge captures it.
- **The game stops responding to the controller:** the stream lost focus. Click the stream window or Alt+Tab to Chrome. FrameForge's `session.log` records what took the focus ("Stream lost focus to: …"), which helps if you report it.
- **Something else:** FrameForge writes `session.log` next to itself (`%LOCALAPPDATA%\Programs\FrameForge`) with one line of numbers per second.

## Build it yourself

You need Visual Studio 2022 Build Tools (C++), the Windows 10/11 SDK and CMake 3.20 or newer. For the installer, you also need [Inno Setup 6](https://jrsoftware.org/isinfo.php).

```
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
build\Release\FrameForge.exe
```

To build the installer, run `installer\build-installer.ps1`. It writes `installer\Output\FrameForge-Setup.exe`.

The code is C++17 and Direct3D 11, and the app window is a WebView2 page (`ui/`). Some starting points:

- `src/engine.cpp`: the frame pipeline.
- `src/interp/`: in-between frames and pacing.
- `src/present/`: drawing, FSR 1 and deband.
- `src/system_check.cpp`: the PC check.

## Credits and licence

FrameForge is MIT licensed (see `LICENSE`). It includes:

- AMD FidelityFX Super Resolution 1 (MIT)
- The Microsoft Edge WebView2 SDK (BSD-style)
- The Inter and Space Grotesk fonts (SIL OFL 1.1)

Their notices are in `THIRD-PARTY-NOTICES.txt`.

FrameForge is a fan-made tool. It isn't affiliated with or endorsed by Rockstar Games, Take-Two Interactive, Microsoft, Xbox, NVIDIA or AMD. Grand Theft Auto and GTA are trademarks of Take-Two Interactive. FrameForge doesn't touch the game itself: it only processes the video of the stream on your own PC.

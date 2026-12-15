# MoonSR Suite — Known Issues

Updated: 2026-11-28

The missing notice and warning close buttons in 1.1.0 were restored in 1.1.1.
Version 1.1.3 remembers closed messages across restarts; 1.1.4 provides a Restore notices button. The Neural rendering About description remains visible when notices are dismissed. Restore them with Settings > Application > Restore dismissed notices. Changed message text appears again.

## MoonSR temporal upscaling (experimental)

- On two 720p to 1080p test sequences (House and Forest), V3 Delta lowered perceptual error
  (LPIPS) by 2.24% against native and 2.10% against supersampled frames compared with Harbor.
  Motion-compensated error rose by 0.36% and 0.39% respectively. Results vary by scene.
  In separate Bistro and Metro replay tests on RTX 5060 and 3050, Delta required 22–26% more GPU
  time than Harbor. Manual sharpening disables Delta's finishing passes.

- The capture path receives composited frames without engine depth, motion vectors or camera jitter.
  Still scenes supply no new subpixel samples. Rotation, zoom, thin geometry and HUD elements remain
  weak points in the synthetic baseline.
- Real-game quality comparisons against in-game DLSS, FSR and XeSS are pending synchronized captures.
  The Helldivers 2 replay uses aligned area downsampling of the native recording for repeatable
  regression checks. Differences in the original camera paths limit comparisons across takes.
- The per-pixel two-tone seed (opt-in) loses 0.133 dB and adds 1.0 level of error
  flicker on the synthetic thin_pan 2x area sequence; it gains
  on raw-render capture sets and is neutral on game TAA input.
- The default temporal path (2026-11-28) loses 0.03-0.10 dB and adds 0.9-1.6 levels of error flicker on aliased thin lines.
- HUD edges can still show faint dark halos while the camera moves (reduced 2026-11-28; still-camera case fixed).
- On 720p TAA input MoonSR trails bicubic by 0.15-0.25 dB with more error flicker (three scenes).

## Smart parallax

- The effect estimates surface detail from SDR colour and can read differently by game or material. Static shots
  can show almost no difference between Shading and Parallax.
- Parallax assumes wall-like surfaces above the centre and ground-like surfaces lower on screen. Angled surfaces or
  pure turns can make texture displacement look different from the game's own parallax.
- Motion depth uses Parallax when frame-generation flow is unavailable or incompatible.
  A different Smart parallax GPU adds capture and colour transfers. Rotation
  alone supplies no new depth, and unreliable motion fades prior depth.
- Near the edge of a silhouette, translucent HUD, smoke, and foliage can still be misclassified. In 1.1.1, the
  owner observed generated-frame Parallax flicker in ATLYSS at 4× and in Helldivers 2 at 2× and 4×. The owner
  also observed Motion depth shimmer on bright surfaces. In the first live retest, shimmer remained after frame
  generation. The owner saw better stability with Smart parallax before frame generation. The follow-up filter
  made the remaining shimmer less apparent in the owner's live retest. The next playtest improves height
  alignment on confidently tracked generated surfaces in offline replay. Its effect on visible shimmer in games
  remains unverified.

## Frame generation (iteration 1)
- Screen capture can include the final output as of 1.1.3. Game-only capture still records the original game image; use display capture for the processed output. Capture-tool compatibility beyond the tested desktop screenshot and WGC paths may vary.
- Interpolation holds every real frame back by (M - 1) / M of a frame time (16.6 ms at 30 fps, 2X). This is added
  latency by design and is included in the reported latency.
- Small fast objects (smaller than ~2 coarse blocks, moving more than their own size) are not tracked: they
  appear as two half-transparent copies, like a plain blend.
- Sub-pixel motion: at t <= 1/3 the result is worse than simply repeating the nearest frame (resampling blur).
- Semi-transparent overlays and anti-aliased overlay edges tear or ghost. Animated HUD elements are warped.
- Zoom / rotation: edge misregistration (per-cell translation model).
- flowScale 0.25 is 4-6 dB worse than 0.5 on most synthetic sequences.
- Cost is too high for entry-level GPUs: Radeon iGPU 13.8 ms per real frame + 2.6 ms per generated frame at
  720p Performance / flowScale 0.5; RTX A400 3.0 ms + 0.6 ms.
- Multipliers above 3X are untested live: the development machine caps presents near 72/s, so 4X of a 30 fps
  source backs off to 2X (as designed). 3X ran live on a 24 fps source (72 displayed fps, hold-back 27-28 ms).
- V-Sync together with frame generation paces badly: on the 60 Hz monitor 2X of a 30 fps source showed only
  about 21 generated frames/s with ~5 late skips per second. The scheduler is not aligned to vblank yet.
  Use V-Sync off with frame generation for now.
- Frames whose arrival time does not fit the frame-time estimate (hitch, compositor jitter) are shown immediately
  without generated frames. On the test pattern this shows as 26-30 generated frames/s instead of a steady 30.
- Pacing is by CPU submit time. GPU work for a generated frame is submitted before its slot, but the first
  generated frame can still queue behind the motion analysis on slow GPUs, so display intervals are not verified
  to be even. Needs present-time statistics (PresentMon) and a GPU-completion estimate.
- Pacing runs on the pipeline thread (timer + up to 1.5 ms spin per present); no dedicated pacing thread.
- Scene cuts: the picture is correct (the shader outputs the nearer real frame), but the scheduler cannot see
  the cut in time, so it still holds the new frame back and shows copies. Duplicate frames from the game (e.g.
  30 fps content presented at 60 Hz) are not detected.
- Generator review items still open (owner: frame-generation-engineer): temporal candidate survives a scene cut;
  motion-statistic overflow at 4K / flowScale 1 with very large motion (diagnostic only); development profiler
  query misuse; fgbench times only one sequence and its quality sequences are the ones the parameters were tuned on.

## Unimplemented
- Adaptive multi-frame generation beyond the automatic limiting; dedicated pacing controller.
- Temporal upscaling, neural upscaling, quality presets.
- Addon framework and game integration bridge.
- DXGI Desktop Duplication fallback capture.
- Game profiles, persisted settings.
- HDR capture and output (pipeline is SDR BGRA8, gamma-space processing).
- GPU-time measurement per pass (only CPU-side pipeline time and capture-to-present latency are tracked).

## Functional limitations
- Cursor (software mode, default): MoonSR draws the cursor at the mapped position and asks Windows to hide the
  system cursor over the game (Magnification API). The drawing is verified pixel-for-pixel against GDI; **whether
  the system cursor is actually hidden on screen is NOT verified** (`GetCursorInfo` still reports it as showing,
  and the output cannot be screenshotted). Needs a look by a human.
- The software cursor only updates when MoonSR presents: with a game frame, or within about 4 ms polling when
  the game image is static.
- Animated cursors show their first frame only. Cursor size at high DPI / non-default cursor size is untested.
- Cursor confinement (`src/cursor/cursor_confine.h`, "Keep cursor in the game window", default on) limits the cursor to the
  game's client area while the game is in front and does not cover the output monitor. Consequences and limits:
  - Title bar, borders and menu bar of a windowed game, notifications and other monitors cannot be reached with the mouse;
    use Alt+Space, Alt or Alt+Tab, stop scaling (Ctrl+Alt+S, if the hotkey could be registered), or turn the setting off.
  - Windows moves a cursor that is outside to the nearest edge when the clip is set. A game that recentres the cursor
    outside its client area would be affected (none known).
  - A game that calls `ClipCursor(NULL)` all the time is re-clipped at most every 50-100 ms, so the cursor can leave briefly
    and is brought back. A wider clip the game sets after ours is left alone, so such a game is not confined.
  - A clip the game sets to exactly its client area cannot be told from ours and is removed when scaling stops.
  - A clip tightened to a part of the client area is widened to the whole of it when the window moves.
  - A window move is followed within about 50 ms.
  - Windows keeps a clip when the process that set it dies. A guard process (a second MoonSR.exe without a window, only
    while scaling) removes it when MoonSR ends in any way, or after about 2 s without a sign of life. If both are ended
    together (`taskkill /IM MoonSR.exe`), any change of the foreground window, for example Alt+Tab, removes it.
  - A game that does not respond for 5 s is not confined until it does.
  - Not verified: real games, elevated games (menu and move detection may not work), the lock screen and UAC prompt while
    confined, unplugging a monitor, monitor layouts with gaps, Windows 10.
- Exclusive-fullscreen games cannot be captured through WGC; use windowed or borderless.
- When the game image does not change, nothing is presented (the last frame stays on screen).
- Recovery from device loss is a full pipeline rebuild; the output blanks briefly.

## Unverified
- Behaviour on Windows 10 builds older than 2004 (capture exclusion and cursor capture toggles are newer APIs).
- Whether the output window achieves independent flip on each GPU vendor.
- End-to-end latency. The reported figure is frame arrival (WGC `FrameArrived`) to `Present()` return: MoonSR's
  own processing delay. It excludes game render, DWM composition/capture delay and display scan-out. WGC's
  `SystemRelativeTime` was observed about one composition interval in the future on build 26300 and is not used
  as a capture time. True end-to-end latency needs external measurement.

## Research gaps
- "Apex Compute ANR FG", named in the project brief as a quality benchmark, could not be found in any public
  source (see `research/capture_tools_and_algorithms.md` section 1.3). It is not used as a target until a
  reference is supplied.
- AMD FidelityFX SDK licence is per-file; nothing from it may be reused before a file-level check.

## Open items from the Phase 2 code review (2026-11-13)
Fixed in the same session: unbounded recovery loop, frame-latency wait off by one, stale source-view cache,
stop-during-recovery reported as failure, missing exception barrier on the pipeline thread, no adapter fallback
for display-only adapters, unvalidated source rectangle, silent shader fallbacks.

Still open:
- Settings: negative window coordinates are not restored (`GetPrivateProfileInt` returns 0). Owner: ui-engineer.
- Output monitor is held as an `HMONITOR`; a display change during recovery may invalidate it. Should be resolved
  from the device name. Owner: lead + ui-engineer.
- Capture frame is released to WGC right after `Present`; under heavy GPU load the OS could in theory overwrite
  it before our draw executed. Not observed. Needs a frame-counter stress test.
- `WS_EX_LAYERED` on the output window may prevent independent flip. Needs a PresentMon check.
- Client-area crop is untested for DPI-unaware target windows on scaled monitors, and for maximised windows.
- MoonSR Spatial: anisotropic weight sum is not proven positive for all inputs (output is bounded by the soft
  clamp, so no NaN, but a pixel could snap to a bound). Add an isotropic fallback for small sums in v0.2.
- Dropped-frame accounting counts frames discarded during a capture-pool resize as game frames dropped.

## Environment notes
- On the development machine every present path measured about 72 presents/s regardless of settings while RTSS
  / MSI Afterburner were running; a global frame limiter is the likely cause (unverified). Uncapped presentation
  rate and WGC delivery above 72 fps are therefore unmeasured.

## External frame limiters (found 2026-11-14 from a user report)
- RivaTuner Statistics Server (RTSS / MSI Afterburner) injects into every Direct3D process, including MoonSR.
  A frame limit in its **Global** profile therefore caps MoonSR's own presents. With a 30 fps global limit, 2X
  cannot be displayed: every real frame is shown late, the engine backs off to 1X ("Off (limited from 2X)"), and
  even at 1X each present blocks for a full limiter interval (measured 33 ms CPU per frame, 46 ms latency).
  This also explains the "72 presents/s cap" measured on 2026-11-13.
- Fix on the user's side: in RTSS add `MoonSR.exe` and set "Application detection level" to None (RTSS's own
  template for OBS does the same with `EnableHooking = 0`), or set the limit in the game's profile, not Global.
- MoonSR now detects `RTSSHooks64.dll` in its process, warns in the log and explains the fix in the status note.
- MoonSR does not exclude itself automatically (that would mean writing into RTSS's profile folder).

## Frame generation hand-over (2026-11-16, frame-generation-engineer; uncommitted)
- Jaggedness fixes: half-res hypothesis selection (fg_pixsel_cs), smooth motion upsampling + evidence-weighted
  boundary blending (fg_interpolate_ps), guided edge AA on generated frames only (fg_aa_ps). Search: near-best
  shortest-shift rule. Balanced: no propagation, 4 refine candidates, level-0 radius 1.
- Cost RTX 5060 1080p fs 0.5 (fgbench --time, idle GPU): Push/Interp ms P 1.14/0.30, B 1.25/0.41, Q 2.32/0.55.
  2X ceiling 1.45 ms: Performance meets (1.44), Balanced 1.66 and Quality 2.87 exceed. 4X ceiling 2.43: P, B meet.
- Open: Balanced still 0.2 ms over the 2X ceiling (HUD mask pass 0.25 ms is the next target); pixsel 0.2 ms;
  motion items 2-6 of research/ls_reference_motion_depth.md not done; thin moving structures (pillar edge) still
  have wrong motion; quality measured on synthetic and real-texture/synthetic-motion sequences only (no 60 fps
  real recording exists).

## GPU priority (2026-11-21)
- MoonSR now runs at GPU scheduling class REALTIME. Its work always goes ahead of the game's, so when MoonSR's own
  work needs more than the whole GPU (high multipliers or many NR passes on a small GPU) the game's frame rate drops
  instead of MoonSR's. Not verified: whether the desktop compositor or other windows stutter in that overload case.
- REALTIME was granted to an unelevated process on the development machine (Windows 11 26300). Other Windows builds
  may refuse it; MoonSR then falls back to HIGH and logs a warning. Under HAGS, HIGH gives no measurable benefit.
- Measured on NVIDIA (RTX 5060) only. AMD (AMDNR on its own D3D12 queue) and the RTX A400 are not measured.
- Residual NR slowdown under full load: about 0.85 ms per frame, in the optical-flow stage (driver-owned NVOFA queue).
- `moonsr_fgbench --selftest` fails "full-context comparison defers its second GPU submission". Pre-existing:
  the same failure occurs in the binary built at session start, before the priority change.

## Neural rendering on AMD and Intel (2026-11-21)
- Intel (DLSS5_INTEL) has not run on an Intel GPU: the development machine has none, and has neither the Vulkan SDK
  nor the extracted weights. Verified only with the stand-in runtime: bit-exact data path through the real bridge,
  settings, reset, resize, picture pass, and the Vulkan driver filter (with `*nv*` / `*amd*` patterns on this
  machine).
- Not verified: that Intel's Windows Vulkan driver manifest matches `*igvk*` (expected `igvk64.json`). If an Intel
  GPU is not found, set `MOONSR_INTEL_NR_DRIVERS` to a pattern matching its manifest file name.
- Intel throughput is far below real time (DLSS5_INTEL reports about 0.2 s per frame at 960x576 on an Arc Pro B50),
  and the runtime's C ABI forces a CPU readback and upload per frame.
- AMD: the bridge path passes with the AMD fixture on the Radeon 610M. The real AMDNR runtime cannot run on this
  machine: it needs AMD's HIP runtime (`amdhip64_7.dll`, not installed), and the 610M (RDNA 2) is outside AMDNR's
  supported GPUs (RX 7000, RX 9000, RDNA 3-class APUs).

## GPU per stage (2026-11-22)
- NVIDIA neural rendering on another GPU runs in the helper process `MoonSR_NrHost.exe` (see NR_BRIDGE.md). Not
  tested in the GUI. Per-frame cost of the helper path is not measured.
- AMD and Intel neural rendering on a GPU other than the Upscaling GPU: allowed but not verified on hardware.
- Frame generation on another GPU: MoonSR (formerly Moon ALSR) then runs its own motion estimator on the main GPU (one extra motion
  analysis per real frame); the remote generator's motion field is not shared across GPUs.
- Frame generation's hardware acceleration (tensor, matrix or XMX cores): slower than the shaders on the RTX 5060 and RTX A400. Never
  run on AMD or Intel matrix hardware. Builds without the Vulkan SDK do not contain it. The first use in a session can hitch briefly.
- Frame generation on another GPU above 50% flow scale uses a faster motion search. Repeating patterns and HUD areas can be slightly
  worse than at 50% or on a single GPU (synthetic tests; held-out real frames are equal on average).
- On a single GPU, frame generation's hardware acceleration is not used while MoonSR v2 or v3, temporal anti-aliasing or Smart parallax
  is on, because they read the same motion. No bar is shown then.
- If MoonSR is killed while the lock screen or a UAC prompt is up, its cursor guard (a second MoonSR.exe) can stay for a while and
  hold up an update until the desktop is back.
- Frame generation on a slower second GPU can be choppy with V-Sync although the GPU is fast enough in benchmarks. Owner, ATLYSS
  1080p, 70 fps, 2x, 140 Hz, RTX A400: smooth to about 35% flow scale, choppy above; fine on the RTX 5060. Reproduced with a test
  pattern: 126 of 140 fps at 70% flow, 131-135 at 50%, 139.7 at 25%. Cause not found. Lower the flow scale or use the faster GPU.
- Each GPU switch costs one copy per frame (generated frames included), about 1.3-1.8 ms of latency per 1080p BGRA8
  frame on this machine; measured on idle GPUs only, not under game load.
- Not verified by interaction: reordering stages with the GPU pickers, dropdown placement, narrow windows, and the
  migration of an old single "Processing GPU" setting into the three stage settings (code path read, not run).
- Software adapters (WARP) are still listed in the GPU pickers, as in the old Processing GPU list.

## NVIDIA neural rendering helper (2026-11-22)
- Helper log files `%LOCALAPPDATA%\MoonSR\moonsr_nrhost_<pid>.log` accumulate: one per run, no pruning yet.
- The helper's per-frame cost is not measured.
- The automatic fallback from in-process to the helper detects the refusal by the error text "create=0xBAD00002". If
  the runtime changes that text, the fallback does not trigger.
- Not tested: use in the GUI.

## Output window and tray (2026-11-22)
- The output window is no longer topmost. It stays directly above the captured game window (WinEvent hooks + 100 ms
  poll). While another window overlaps it, DWM composes, so independent flip / tearing is unavailable then. A
  one-frame flash is possible after clicking into the game. Popups owned by the game appear above the output.
- The taskbar is hidden by Windows itself while the game is foreground (observed shell behaviour, not guaranteed).
- Not tested: elevated games, a real game.
- Close to system tray: a scripted test passed. A real mouse click on the icon and an Explorer restart were not tested.

## Frame generation Fixed/Auto modes (2026-11-22)
- Auto presents a few percent below its target: 117.4 of 120 fps (`--fg-auto 120`), 286.5 of 300 (`--fg-auto 300`).
  Source: BENCHMARKS.md, "Frame generation Fixed/Auto modes (2026-11-22)".
- Auto latency with fractional ratios stays at about 14-17 ms (Auto 144: 15.8 ms; Auto 300: 16.0 ms; Auto 90: 14.6 ms),
  against 8.4 ms for Fixed 2x and about 10.7 ms for Auto 120. Figures are MoonSR arrival-to-present
  from the frame-generation agent's runs; they exclude game render, DWM and display scan-out.
- Auto needs about one second for the grid to lock. The first second runs at higher latency.
- Auto GPU-limit controller (lowering the target when more than 10% of generated slots are skipped in two consecutive
  windows): tested only in the fgbench simulation. Not triggered live on the RTX 5060, so the live lowering path is
  unverified.
- At 300 fps the note "active on only 68% of frames: irregular frame times" can appear on a steady test pattern. The
  wording is misleading in that case; the cause is not diagnosed.
- With V-Sync on, the Fixed-mode note suggests capping the game at very low frame rates (e.g. 7 fps) for 20X. The suggestion
  has not been verified as useful advice and needs review.
- `--fg-auto 300` on V-Sync-off shows 50 late and 2 skipped presents over the 8 s run; `--fg-auto 120` shows 7 late and 0
  skipped. Late generated frames are presented late by design (not skipped).
- With V-Sync on, Auto 300 is capped to the 144 Hz refresh (137.4 fps measured, 24 late). Live V-Sync toggling
  re-evaluates the cap; no measurement of that is recorded in BENCHMARKS.md.
- Only the RTX 5060 at 1920x1080 / 144 Hz was measured for these modes. No other GPU, no real game.

## Performance test (Benchmark page, 2026-12-01)
- The numbers are for a GPU that does nothing else and a test picture, not a game. A game lowers the number of frames that can be
  generated, and a program that uses the GPU during the test changes the result. MoonSR Spatial and generated frames depend on
  the picture content (10 to 18% between two test pictures).
- Upscaling, anti-aliasing and Smart parallax are measured without the capture, the copies between GPUs and the presentation.
- Neural rendering, a second GPU and hardware acceleration are timed as finished frames, so waits between devices are included.
  NVIDIA models run in the helper process even where MoonSR would run them in its own.
- The maximum for Auto is calculated from the two parts for a game at 60 fps. Local frame generation uses the full motion search,
  a second GPU the faster one above 50% flow.
- Stopping takes effect between measurements. Starting or ending a vendor runtime cannot be interrupted (775 ms measured).
- A test with hardware acceleration leaves three handles per run in the process on NVIDIA GPUs (Vulkan side, found 2026-12-01).
- The clipboard, the Save and the Open folder buttons were not clicked by a person. Not run: AMD and Intel neural rendering,
  matrix hardware other than NVIDIA's, Windows 10.

## Settings page and themes (2026-11-22)
- Terminal themes: the "Auto (target frame rate)" combo label is truncated with an ellipsis.
- Saving the theme choice to `settings.ini`, and the import, export and remove dialogs for themes, were not clicked
  through live. The theme logic is covered by a 36-check self-test (`--test-theme-selftest`) only.
- The app no longer follows the Windows light/dark setting. The default theme is Windows 11 Dark.

## 1.0.2 notes (2026-11-22)

- Fixed: with V-Sync on, neural rendering plus frame generation dropped to about 95 fps (60 fps game, 2X, 144 Hz):
  the two-buffer swapchain blocked the pipeline in Present whenever the per-frame GPU work exceeded one refresh. The
  presenter now uses three buffers (measured 120 fps, same as V-Sync off).
- Open: load order Frame generation > Neural rendering > Upscaling with Auto 144 and V-Sync reaches about 127 fps,
  not 144 (neural rendering then runs on every displayed frame, about 6.5 ms each on an RTX 5060 at 1080p).
- The FP16 requirement on RTX 20/30/40 cards is checked in the setup panel by PCI device ID and model hash; the
  "Use the FP16 model" button and the start-time message were not exercised live.

## Smart parallax, relief shading (unreleased, 2026-11-23)

- Shading tier (T1) works; Parallax and Motion depth fall back to shading. Tuned on synthetic scenes only; awaiting
  the owner's real-game A/B (go/no-go for parallax).
- Cost on the RTX 5060: 0.15 ms at 720p -> 1080p, 0.28 ms at 1080p -> 1080p (budget 0.25 ms; slightly over).
- On fine-grained surfaces (synthetic bricks) the effect partly roughens surface grain rather than bevelling borders.
- The flat-paint protection removes relief from smooth textures (wood coverage about 0.55); HUD protection also
  removes relief from about 4-5 game pixels of surface around static overlays.

## Anti-aliasing, spatial + Directional + Temporal T3a (unreleased, 2026-11-27)

- Experimental. Spatial is the default, Directional is a 45-degree corner prototype, and Temporal is a T3a
  motion-compensated history scaffold. There is still no depth, no MSAA sample reconstruction and no per-pixel motion
  refinement.
- The spatial tier is a three-pass pattern-based morphological filter (MLAA family): edge mask, run-length coverage
  weights, neighbourhood blend. Straight runs are not touched; only the ends of a staircase receive a weighted blend.
  It is original HLSL written from the published descriptions; no third-party shader code or lookup texture is bundled.
- ATLYSS material exists too: four 1920x1080 captures (no AA, MoonSR Balanced, MoonSR Quality, game 8x MSAA) from the
  same character and camera. They are at different in-game times, so only the isolated pass on the no-AA capture and the
  per-image edge metrics are comparable. The game's 8x MSAA is smoother on geometry in the 4x crop, as expected; the
  capture is not a like-for-like score. See BENCHMARKS.md.
- The ground-truth suite (`--aa-sweep`, 36 candidates) ranks strength 0.60 first (score 53.0, +1.99 dB GT PSNR),
  0.70 a close second (52.9, +1.59 dB, more step reduction) and the previous 1.00 default third (31.5, -0.23 dB). The
  spatial default is now 0.70; existing settings files keep their saved strength. The suite also shows subpixel straight
  bars untouched, the 4.6-degree roofline at 0.876, and the 1.5 px text scene at 6.61 % changed (the fast 1 px test is
  0 %). See BENCHMARKS.md.
- Directional gates a one-texel 45-degree corner only when **both** crossing runs are one texel; a shallow roofline
  step has a long crossing run and stays on the spatial rule. It improves the area ground truth from +1.59 to +5.18 dB,
  passes the fast regression, and now passes the 4.6-degree roofline gate at 0.8616 (bound 0.90). It is eligible and
  the suite's top candidate (score 82.9 vs 52.9), but it is still experimental and not the product default until the
  owner reviews the 4x crops and real captures. The next refinement is the full SMAA-style Z/U area lookup.
- Temporal T3a/T3b/T3c is implemented as an experimental mode: `AaMotionInput`, destination-format history, slice-1
  reprojection, five-tap cross clamp plus centre-mismatch guard, confidence/residual, HUD mask, scene-cut reset and a
  thin/low-confidence five-candidate per-pixel refinement. It runs on real frames only and keeps the history across
  generated frames, which are spatial-only. The moving gates pass: exact 4 px pan mean 0.000, zero-vector mismatch
  mean 0.015 / max 7 / changed 0.29 %, zoom mean 0.307, rotation mean 0.389, stop/start max 0, static overlay protected
  max 0, and the unmasked railing band mean 0.030/max 7 with **116 refined pixels**. Static cost is 0.290 ms at 1080p
  and 0.566 ms at 1440p; moving railing is 0.234/0.407 ms. Live 1280x720 reported 0.211 ms, 366 captured / 365
  presented, 0 dropped. See BENCHMARKS.md and `documentation/research/aa_temporal.md`.
- T3d generated-frame policy: a generated frame passes a non-null `AaMotionInput` with `realFrame=false`; the pass
  returns the spatial result, leaves the real history untouched and does not increment the frame count. The gate
  real → generated → real vs real → real → real measures final max 0, generated spatial max 0 and history 2 → 3. The
  per-phase vector contract is deferred.
- Temporal limits: the frame generator's field is 8 px cells. T3c's five-candidate search corrects a one-texel
  cell-vector miss on thin strokes and low-confidence edges, but cannot follow a one-pixel feature with a larger
  relative motion. On the edge-dense moving zoom the whole stage is 0.412/0.751 ms: Spatial alone is 0.307/0.568 ms,
  so the 1440p whole-stage figure is spatial-bound and over the 0.6 ms bound; the temporal delta is 0.105/0.183 ms.
  Performance Temporal is 0.375/0.714 ms and still over 0.6, and Spatial alone exceeds the 0.3 ms 1080p bound on this
  scene. **No automatic quality drop** (D12); the railing and static cases meet 0.3/0.6, the zoom is a reported stress
  case, and the user can disable Temporal or accept the cost. A content-adaptive quality switch needs an owner
  decision. A local generator on the AA GPU is required: a remote generator, frame generation on another GPU, or AA on
  another GPU falls back to Spatial with a reason. Real-capture review is still open; the static suite marks Temporal
  ineligible because it has no motion field. T3a/T3b/T3c and the T3d fallback are not the default and are not a
  DLAA-class claim.
- Real-game material exists: 120-frame recordings of Helldivers 2 (game AA off, TAA, DLAA, two MoonSR AA runs) and
  Black Mesa (game AA off, two MoonSR AA runs), measured in BENCHMARKS.md. Two games, no ground truth, and the runs are
  not the same camera pose, so there is no objective quality score and no head-to-head against the game's TAA.
- On the recorded no-AA frames the filter changes 1.5 % of Helldivers 2 pixels (mean 0.21/255, high-pass energy 0.989)
  and 2.9 % of Black Mesa pixels (mean 0.53, energy 0.960). The earlier FXAA-style build changed 15.7-17.7 % by a mean of
  about 2.9 and removed 21-24 % of the energy. The new filter touches fewer pixels but moves each one further where it
  acts; this is not a like-for-like quality comparison and the owner has not yet judged it in a real game.
- Text/HUD protection is geometric, not a HUD mask: a sign-based one-texel-stroke mask, dilated by one texel, drops the
  coverage weights on glyphs, thin lines and HUD strokes. Both page toggles drive the same guard in this tier. On the
  synthetic text-over-checker stress scene no stroke pixel changes. On the real ATLYSS HUD, bright text pixels
  (luma > 200) change 11.6-22.6 % by a mean of 4.6-11.2/255; the 3x crops still read crisply. A two-texel guard was
  tried and rejected because it cut the whole ATLYSS effect from 3.55 % to 0.94 % changed and removed the visible
  weapon smoothing. Thicker/translucent/animated HUD and two-texel stems can still be softened; a static-overlay mask
  needs frame history (T2).
- One-texel game features (railings, wires, fine highlights) are protected rather than anti-aliased. That is the price
  of leaving text intact without a history mask.
- A 4 px checker keeps 100 % of its luma contrast and high-pass energy; a 2 px checker is effectively preserved
  (0.998 / 1.001) because the stroke mask and the run length leave it alone. It is printed by the bench but not judged.
- Shallow staircases get a small weight: `0.5 / sqrt(runLength)` is stronger than the exact triangle area `1/(2L)` but
  is still 0.125 at a 16-texel run. If the owner sees roof lines and curbs still stepping, the next tool is the SMAA-style
  area lookup (Directional tier), not more blend weight.
- The edge threshold (10 %) and dark-scene floor (3 %) are internal constants. The "reduce when already smooth" option
  was removed: the coverage number is a density, not a measure of how well the edges are resolved, so it is shown on Home
  but never changes the strength.
- The "already anti-aliased" detector counts long, slanted, hard steps on a 128x128 sample grid with a 2/4-texel
  coherence test. It reads 0.0-0.1 % on synthetic slanted edges, 0.0 % on the text and checker scenes, and 1.1-1.5 % on
  the real no-AA recordings. That is a hard-edge density; a frame with one aliased silhouette reads lower than a
  text-heavy frame with smooth text. It is displayed on Home only.
- Everything runs on gamma-encoded SDR, like the rest of the pipeline. Dark scenes rely on the absolute edge floor
  (0.03). No HDR or linear-light path.
- Load order: when Anti-aliasing and Smart parallax both run, the engine always applies anti-aliasing first so relief
  shading is not blurred. A custom order with Relief before Anti-aliasing is not honoured.
- GPU per stage is supported for the AA stage. Isolated pass on the reference hardware: RTX 5060 0.152 ms at 1080p and
  0.280 ms at 1440p; RTX A400 1.144 / 1.989 ms; Radeon 610M iGPU 3.943 / 6.489 ms. The iGPU is far over the RTX 5060
  budget and is used for correctness only. The fixed three passes dominate on low-end GPUs, so the Performance preset
  does not make the filter cheap there.
- Presets differ only in the run-search length (8 / 12 / 16 texels). On a 45-degree edge and on the tested HD2 frame
  their output is identical; the difference appears on shallow staircases whose run exceeds 12 texels.
- The debug views (edge mask, blend weight, split) are developer tools with no control on the page: they are selected
  with `moonsr_cli --aa-view`, and the split view is also reachable as A/B compare on Home. The setting is not persisted,
  so a debug view can never survive a restart.
- The AA page and its glyph were rendered and checked in all four themes (Windows 11 Light, Windows 11 Dark, Retro,
  Retro Amber) through the `--test-page` / `--test-theme` harness and a window capture after the rebuild. The controls
  were not clicked through live with the new filter, and the debug views were not looked at in a running pipeline.
- The live engine was exercised on a 1280x720 -> 1080p test pattern: 485 frames, AA active at 0.12 ms, no drops,
  clean stop. Real-game validation is still the owner's A/B.

- **Windowed games can be squeezed by Windows before capture (2026-11-29).** Cyberpunk 2077 at 1280x720 windowed has a
  1280x709 visible client area, which blurs the input vertically and adds 8-pixel output bars. MoonSR always corrects this when scaling starts (no setting, owner's
  decision 2026-11-29): it enlarges the window with SetWindowPos; MoonSR does not shrink it again afterwards. Tested on test
  windows only (moonsr_window_size_smoke, 17 checks); on 2026-11-29 the owner confirmed
  it in Cyberpunk 2077 and its client area then measured 1280x720. The squeeze signature fell from 22.9 to 0.03 times noise. See
  BENCHMARK_FRAMEWORK.md, "Cyberpunk 2077 owner captures".

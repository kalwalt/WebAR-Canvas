# Full-screen display, separated from tracking (#30) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The camera image fills the screen at device resolution in both orientations (cover by default, contain as a setting), with the 3D locked to the marker, portrait camera frames tracked correctly, and taps in tracking-frame pixels.

**Architecture:** A pure header, `src/core/ARDisplay.h`, computes everything from the tracking frame, the video's size, the canvas's CSS size, the DPR, the cap and the fit mode: buffer size, viewport, video UV crop, the display projection (`crop · rotation · P`) and the client → tracking-frame mapping. `ARBaseEngine` polls the display state every tick, applies a new layout to the canvas and to the renderer (`IARRenderer::setDisplay`), and turns portrait frames back to landscape in the capture. Both renderers only apply numbers.

**Tech Stack:** C++17, Emscripten 4.0.17 (Docker, `build-docker.js`), WebGL 2, Filament (`matc` material), sokol_gfx (GLSL ES 3.00), the Node runner `core_tests`.

**Spec:** `docs/superpowers/specs/2026-12-14-fullscreen-display-design.md` (read it first; this plan does not repeat its reasoning).

## Global Constraints

- Tracking frame fixed at `ARAppConfig::videoWidth × videoHeight` (640×480); the tracker, the capture canvas and `camera_para.dat` never change size or reload on rotation.
- Default fit **cover**; `Module.webarConfig.fit` `'cover' | 'contain'`; anything else: one warning line, default kept.
- Default cap `maxBufferPixels = 2073600` (1920×1080), uniform downscale, buffer at least 1×1; `Module.webarConfig.maxBufferPixels` overrides it.
- `quarterTurns` is 0 or 1, from the frame's shape only (portrait video with a landscape tracking frame → 1); 1 means the displayed frame is the tracking frame turned 90° clockwise. `screen.orientation` is not used.
- Pixel conventions: tracking pixel `(u, v)`, `v` down ↔ NDC `x = 2u/W − 1`, `y = 1 − 2v/H`. Viewport origin bottom-left (GL), in buffer pixels.
- UV transform about the centre: `videoUV = (viewportUV − 0.5) · scale + 0.5 + offset`.
- No Embind, `-fno-rtti`, no Filament/sokol types in `ARBaseEngine` or `ARDisplay.h` (AGENTS.md 2A/2B).
- Conventional Commits (`feat`, `fix`, `perf`, `doc`, `refactor`, `test`, `style`, `chore`), each ending with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`; plain `git commit`, never `--author`.
- Builds only through `node build-docker.js` in the worktree `D:/kalwalt-github/WebAR-Canvas-wt/feat-30-fullscreen`; run builds in the background, never two on one build folder; logs to `D:/kalwalt-github/WebAR-Canvas-runs/issue-30/`.

## Review Focus

- **Canvas with no size yet** (CSS 0×0 before layout or while hidden): the layout is invalid, nothing is applied, the previous layout stays; never a 0-sized canvas. Test in Task 1.
- **Video not started** (0×0 before the first frame): the tracking frame's size stands in, `quarterTurns` 0. Test in Task 1.
- **Fractional DPR** (2.625 on many Androids, 412×915 CSS): buffer `round(css·dpr)`, aspect kept, within the cap. Test in Task 1.
- **Non-4:3 camera** (1280×720, 720×480): centre-cropped effective frame, same crop for capture and UV. Test in Task 1 (layout) and Task 5 (capture, browser).
- **Taps on the exact edges** (contain: `x == viewport.x + width` is outside; cover: a point off the canvas element is rejected unless clamped). Test in Task 2.

---

### Task 1: `ARDisplay.h`: effective frame, buffer size and layout

**Files:**
- Create: `src/core/ARDisplay.h`
- Test: `tests/core_tests.cpp` (add `#include "core/ARDisplay.h"`, new test functions, call them from `main`)

**Interfaces:**
- Produces (all `inline`, header-only, no dependencies beyond `<cmath>`):
  ```cpp
  enum class ARFit { Cover, Contain };
  struct ARRect { double x = 0, y = 0, w = 0, h = 0; };              // pixels
  struct ARViewport { int x = 0, y = 0, width = 0, height = 0; };    // buffer pixels, origin bottom-left
  struct ARDisplayInput {
    int trackWidth = 640, trackHeight = 480;
    int videoWidth = 0, videoHeight = 0;        // 0×0: not started, the tracking size stands in
    double cssWidth = 0, cssHeight = 0, devicePixelRatio = 1.0;
    long long maxBufferPixels = 2073600;
    ARFit fit = ARFit::Cover;
  };
  struct ARDisplayLayout {
    bool valid = false;
    int bufferWidth = 0, bufferHeight = 0;
    ARViewport viewport;
    int quarterTurns = 0;
    ARRect frame;                                // effective displayed frame, video pixels
    int videoWidth = 0, videoHeight = 0;         // as used (after the 0×0 substitution)
    float uvScale[2] = {1, 1}, uvOffset[2] = {0, 0};
    double clipScaleX = 1, clipScaleY = 1;
    int trackWidth = 0, trackHeight = 0;
    double cssWidth = 0, cssHeight = 0;
  };
  ARRect effectiveFrame(int videoWidth, int videoHeight, int trackWidth, int trackHeight, int &quarterTurns);
  void displayBufferSize(double cssWidth, double cssHeight, double dpr, long long maxPixels, int &width, int &height);
  ARDisplayLayout computeDisplayLayout(const ARDisplayInput &in);
  ```
- Rules: `effectiveFrame` = largest centred rectangle of aspect `trackW/trackH` (or `trackH/trackW` when the video is portrait and the tracking frame landscape, which sets `quarterTurns = 1`). Cover: `k = max(vpW/frameW, vpH/frameH)`, visible fractions `fx = vpW/(frameW·k)`, `fy = vpH/(frameH·k)`; `clipScale = 1/f`; `uvScale = (frame.w/videoW)·fx, (frame.h/videoH)·fy`; `uvOffset = frame centre / video size − 0.5`. Contain: viewport = largest centred rectangle of `frame.w/frame.h` in the buffer (rounded), `clipScale` 1, `uvScale = frame.w/videoW, frame.h/videoH`. Invalid (`valid = false`) when the CSS size or DPR is ≤ 0.

- [ ] **Step 1: Write the failing tests** in `tests/core_tests.cpp`:
  - `display_effective_frame_landscape`: `effectiveFrame(640,480,640,480,t)` → `{0,0,640,480}`, `t==0`.
  - `display_effective_frame_portrait`: `effectiveFrame(480,640,640,480,t)` → `{0,0,480,640}`, `t==1`.
  - `display_effective_frame_crops_16_9`: `effectiveFrame(1280,720,640,480,t)` → `{160,0,960,720}`, `t==0`; `effectiveFrame(720,1280,640,480,t)` → `{0,160,720,960}`, `t==1`.
  - `display_buffer_uncapped`: `displayBufferSize(360,607,3.0,2073600,w,h)` → `1080×1821`.
  - `display_buffer_capped_fractional_dpr`: `displayBufferSize(412,915,2.625,2073600,w,h)` (uncapped it would be 1082×2402, 2.6 MP) → `w*h <= 2073600`, `w*h > 2000000`, `abs(double(w)/h − 412.0/915) < 0.002`.
  - `display_buffer_minimum`: `displayBufferSize(0.2,0.2,1.0,2073600,w,h)` → `1×1`.
  - `display_buffer_capped_desktop`: `(1920,1080,2.0,2073600)` → `1920×1080`.
  - `display_cover_portrait_phone`: input 640×480 video, CSS 412×915, dpr 1, cover → `viewport == {0,0,412,915}`, `abs(uvScale[0] − (412.0/915)/(640.0/480)) < 1e-4` (≈ 0.3377), `uvScale[1] == 1`, `clipScaleX ≈ 1/uvScale[0]`, `clipScaleY == 1`.
  - `display_cover_rotated_portrait`: video 480×640, CSS 360×607, dpr 3 → `quarterTurns == 1`, buffer 1080×1821, `uvScale[0] ≈ (1080.0/1821)/(480.0/640)` (≈ 0.7908), `uvScale[1] == 1`.
  - `display_contain_letterbox`: video 640×480, CSS 1280×480, dpr 1, contain → `viewport == {320,0,640,480}`, `uvScale == {1,1}`, `clipScale == 1`.
  - `display_invalid_without_size`: CSS 0×0 → `!valid`; dpr 0 → `!valid`.
  - `display_video_not_started`: video 0×0 → `valid`, `quarterTurns == 0`, `frame == {0,0,640,480}`, `videoWidth == 640`.
- [ ] **Step 2: Run to see it fail.** `node build-docker.js --renderer sokol --test -j 8 > D:/kalwalt-github/WebAR-Canvas-runs/issue-30/t1-red.log 2>&1` (background). Expected: compile error `'core/ARDisplay.h' file not found`.
- [ ] **Step 3: Implement** `src/core/ARDisplay.h` with the interfaces and rules above; a header comment states the pixel and UV conventions from Global Constraints.
- [ ] **Step 4: Run the tests.** Same command → `core_tests`: `N checks, 0 failed`; `nft_tests` and `kpm_worker_tests` unchanged at 0 failed.
- [ ] **Step 5: Commit** `feat(core): ARDisplay layout for a full-screen display (#30)` with `src/core/ARDisplay.h tests/core_tests.cpp`.

### Task 2: `ARDisplay.h`: display projection and tap mapping

**Files:**
- Modify: `src/core/ARDisplay.h`
- Test: `tests/core_tests.cpp`

**Interfaces:**
- Consumes: `ARDisplayLayout`, `computeDisplayLayout` (Task 1).
- Produces:
  ```cpp
  // out = diag(clipScaleX, clipScaleY, 1, 1) · R(quarterTurns) · in; column-major; R for 1 turn: (x, y) → (y, −x).
  void adjustProjection(const double in[16], const ARDisplayLayout &layout, double out[16]);
  // CSS client point → tracking-frame pixel (0..trackW, 0..trackH). rectLeft/Top: the canvas's client
  // rectangle origin (its size is layout.cssWidth/cssHeight). False, x/y untouched, for a point off the
  // canvas or (contain) off the viewport, unless clamped, which maps it to the frame's nearest edge.
  bool clientToTrackingFrame(double clientX, double clientY, double rectLeft, double rectTop,
                             const ARDisplayLayout &layout, bool clamped, float &x, float &y);
  ```
- Mapping chain: client → CSS local → buffer pixel (`· buffer/css`) → viewport NDC (`xn = 2(bx − vp.x)/vp.w − 1`, `yn = 1 − 2(by − vpTop)/vp.h`, `vpTop = bufferH − vp.y − vp.h`) → `÷ clipScale` → inverse `R` (1 turn: `x = −y′, y = x′`) → tracking pixel. A false layout (`!valid`) returns false.

- [ ] **Step 1: Write the failing tests:**
  - Helper `projectToPixel(P, X, W, H, &u, &v)`: `clip = P·X`, NDC = `clip/w`, `u = (x+1)/2·W`, `v = (1−y)/2·H`.
  - Helper `ndcToClient(layout, xn, yn, &cx, &cy)`: the forward of the mapping chain's viewport step (buffer pixel then `· css/buffer`), rect origin (10, 20).
  - `display_round_trip`: an off-centre perspective `P` (fx = fy = 600 px, principal point (330, 230), W×H 640×480, near 10, far 10000), camera points `(0,0,−500)`, `(80,−40,−400)`, `(−120,90,−700)`. For each of: cover 412×915 (video 640×480), cover 915×412 (640×480), cover 360×607 dpr 3 (video 480×640, 1 turn), contain 1280×480 (640×480), contain 360×607 (480×640): `u,v` from `P` in the tracking frame; `P′ = adjustProjection(P)`; NDC of `P′·X` → client → `clientToTrackingFrame` → within `1e-3` of `u,v`. Skip points whose display NDC falls outside [−1, 1] (cropped away).
  - `display_projection_contain_unrotated_is_identity`: contain, 640×480 into 640×480 → `out == in` for every element.
  - `display_tap_centre`: for each layout of `display_round_trip`, the canvas's centre maps to (320, 240) within `1e-3`.
  - `display_tap_contain_bar`: contain 1280×480: client (100, 240) → false; clamped → `x == 0`, `y ≈ 240`; client `x == rectLeft + 960` (viewport right edge) → false.
  - `display_tap_off_canvas`: cover: client left of `rectLeft` → false; clamped → true, inside `[0,640]×[0,480]`.
- [ ] **Step 2: Run to see it fail** (`t2-red.log`): compile errors for `adjustProjection` / `clientToTrackingFrame`.
- [ ] **Step 3: Implement** both functions in `src/core/ARDisplay.h`.
- [ ] **Step 4: Run the tests** (`t2.log`): all runners 0 failed.
- [ ] **Step 5: Commit** `feat(core): display projection and tap mapping in ARDisplay (#30)`.

### Task 3: Configuration: fit mode and cap

**Files:**
- Modify: `src/core/ARAppConfig.h`, `src/core/ARBaseApp.cpp` (`applyPageConfig`), `src/core/ARBaseApp.h` (its comment)
- Test: `tests/core_tests.cpp`

**Interfaces:**
- Consumes: `ARFit` (Task 1). `ARAppConfig.h` includes `core/ARDisplay.h`.
- Produces: `ARAppConfig::fit` (`ARFit::Cover`), `ARAppConfig::maxBufferPixels` (`long long`, 2073600); `inline bool parseFitMode(const std::string &value, ARFit &fit)` in `ARAppConfig.h` (true and sets `fit` for `"cover"`/`"contain"`, false otherwise, `fit` untouched).

- [ ] **Step 1: Failing tests**: `config_defaults` also checks `fit == ARFit::Cover` and `maxBufferPixels == 2073600`; `config_parse_fit`: `"contain"` → true, Contain; `"cover"` → true, Cover; `"fill"` and `""` → false, unchanged.
- [ ] **Step 2: Run** (`t3-red.log`): compile errors.
- [ ] **Step 3: Implement** the fields and `parseFitMode`. In `applyPageConfig`: `fit` through `webar_config_string` + `parseFitMode` (on false with a present value: `std::cerr` line `Module.webarConfig.fit must be 'cover' or 'contain'; using cover`); `maxBufferPixels` through a new `EM_JS(double, webar_config_number, (const char *key, double fallback))` accepting an integer in `[1, 67108864]` (`webar_config_int` caps at 16384, too low). Update the `applyPageConfig` comment in `ARBaseApp.h`.
- [ ] **Step 4: Run** (`t3.log`): 0 failed.
- [ ] **Step 5: Commit** `feat(core): fit mode and drawing-buffer cap in the app configuration (#30)`.

### Task 4: Renderers apply the layout

**Files:**
- Modify: `src/core/IARRenderer.h`, `src/core/FilamentRenderer.h/.cpp`, `src/core/SokolRenderer.h/.cpp`, `materials/video_background.mat`, `src/core/ARBaseEngine.cpp` (the `init()` call only)

**Interfaces:**
- Consumes: `ARDisplayLayout` (Task 1).
- Produces:
  ```cpp
  virtual bool init(const char *canvasSelector, int bufferWidth, int bufferHeight,
                    int videoWidth, int videoHeight) = 0;
  // Buffer size (the caller has already set the canvas element's size), viewport, video UV transform.
  virtual void setDisplay(const ARDisplayLayout &layout) = 0;
  ```
- Filament: `video_background.mat` parameter `float4 uvTransform` (xy scale, zw offset), fragment samples `(getUV0() − 0.5) · uvTransform.xy + 0.5 + uvTransform.zw`; default set in `createVideoBackground` to `(1,1,0,0)`. `setDisplay` → `view->setViewport({x, y, width, height})` + the parameter.
- sokol: video shader gets a vertex-stage uniform block `vec4 uv_transform` (`glsl_name` set, AGENTS.md 2B pitfall), applied after the existing flip; `width/height` members = buffer; `render()` calls `sg_apply_viewport(x, y, w, h, false)` (bottom-left origin) after `sg_begin_pass`.

- [ ] **Step 1:** Change the interface and both backends; in `ARBaseEngine::init()` call `init(selector, width, height, width, height)` and then `setDisplay` with an identity layout (`computeDisplayLayout` with CSS = tracking size, dpr 1, contain) so behaviour is unchanged at this point.
- [ ] **Step 2: Build both** (`t4-filament.log` with `node build-docker.js --test -j 8`, the first Filament build in this worktree also builds `uberz`, ~15–30 min; `t4-sokol.log` with `--renderer sokol --test`). Expected: both build, all runners 0 failed.
- [ ] **Step 3: Browser smoke check, both renderers** (`python -m http.server 8000 --directory build-wasm[-sokol]`, synthetic source per AGENTS.md section 6): the video and cube look as on `dev` (same framing, `Rendered frame` lines, no `WebGL Error`). Temporarily setting a `uvTransform` scale of (0.5, 1) shows the middle half stretched on both: confirms the crop's direction matches; revert.
- [ ] **Step 4: Commit** `feat(render): renderers take the display layout: viewport and video crop (#30)`.

### Task 5: Engine, capture, input and shell

**Files:**
- Modify: `src/core/ARBaseEngine.h/.cpp`, `src/core/ARInput.h/.cpp`, `src/core/ARBaseApp.h` (input hook comment), `src/shell.html`
- Test: `tests/core_tests.cpp` (remove the `clientToCanvas*` tests if those functions go; their cases are covered by Task 2's)

**Interfaces:**
- Consumes: Tasks 1–4.
- Produces: `ARBaseEngine::getDisplayLayout() const → const ARDisplayLayout &` (protected); `ARBaseEngine` keeps the tracker's lens (`double trackerProjection[16]`), the canvas selector and the config's fit/cap.

- [ ] **Step 1: Display poll.** `EM_JS(int, webar_display_state, (const char *selector, double *out))` writes CSS width, height (`getBoundingClientRect`), `devicePixelRatio`, `video.videoWidth`, `video.videoHeight`. At the start of `tick()` and `profiledTick()` (`applyDisplayState()`): build an `ARDisplayInput`; if the layout's inputs differ from the last applied and the new layout is valid: `emscripten_set_canvas_element_size(selector, bufferW, bufferH)`, `getRenderer().setDisplay(layout)`, `getRenderer().setProjection(adjustProjection(trackerProjection))`, one log line `display: buffer %dx%d, video %dx%d, turns %d, %s`. `init()` computes the first layout from the same poll (video 0×0 → tracking size).
- [ ] **Step 2: Capture.** `capture_video_frame` reads `video.videoWidth/Height`, applies the `effectiveFrame` rule (a JS copy with a comment naming `effectiveFrame` in `ARDisplay.h`), and draws: turns 0 → `drawImage(video, fx, fy, fw, fh, 0, 0, W, H)`; turns 1 → `ctx.setTransform(0, −1, 1, 0, 0, H)`, `drawImage(video, fx, fy, fw, fh, 0, 0, H, W)`, then `ctx.setTransform(1, 0, 0, 1, 0, 0)`. (Derivation: tracking pixel `(u, v) = (v″, H − u″)` for displayed pixel `(u″, v″)`, the inverse of the clockwise turn.)
- [ ] **Step 3: Input.** `ARInputBridge::toCanvas` uses `webar_canvas_rect` for the origin and `clientToTrackingFrame(…, app->getDisplayLayout(), clamped, x, y)`. Remove `clientToCanvas` / `clientToCanvasClamped` from `ARInput.h` and their tests. Update the hook comment in `ARBaseApp.h`: coordinates are tracking-frame pixels.
- [ ] **Step 4: Shell.** `<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">`; canvas CSS `width: 100vw; height: 100vh; height: 100dvh; display: block; touch-action: none;`, no `object-fit`, no `width`/`height` attributes; `?fit=contain` sets `Module.webarConfig.fit` like `?kpmWorker=0`.
- [ ] **Step 5: Build and test both** (`t5-*.log`): all runners 0 failed.
- [ ] **Step 6: Browser check, both renderers.** Synthetic sources: 640×480 canvas drawing `pinball-demo.jpg`, and 480×640 drawing it turned 90° clockwise. Viewports via `resize_window`: 375×812, 812×375, desktop. Expected: no bars (cover), black bars with `?fit=contain` on both renderers (if Filament leaves the area outside its viewport uncleared, clear the whole target, e.g. a full-buffer clear pass, and note how in the commit), the portrait texture shown complete (the imported texture's declared 640×480 size does not limit it), cube on the marker in all, one `display:` line per change, no `setCamera`/marker-load/worker lines after start; synthetic taps on the canvas centre log ≈ (320, 240) and on two marker corners log their tracking-frame coordinates. Filament vs sokol: projected marker centre from the mean pose over a run, within 2 buffer pixels. Screenshots to `D:/kalwalt-github/WebAR-Canvas-runs/issue-30/`.
- [ ] **Step 7: Commit** `feat(engine): fill the screen with the display separated from tracking (#30)`.

### Task 6: Documentation

**Files:**
- Modify: `AGENTS.md` (2C input coordinates, fit and cap in config; 2D capture turns portrait frames back and crops non-4:3; 2E display projection; section 3 `ARDisplay.h`; section 6 the portrait synthetic source and `?fit=contain`), `CHANGELOG.md` (`[Unreleased]`: Added / Fixed portrait tracking / Changed input coordinates), `README.md` if it describes the 640×480 window or input coordinates.

- [ ] **Step 1:** Edit the three files.
- [ ] **Step 2:** `node --test scripts/build-docker.test.js scripts/check-wasm-debug.test.js .claude/hooks/guard-submodules.test.js` passes.
- [ ] **Step 3: Commit** `doc: full-screen display, fit mode and portrait frames (#30)`.

### Task 7: Measurements and the device run

**Files:**
- Create: `D:/kalwalt-github/WebAR-Canvas-runs/issue-30/device-checklist.md` (outside the repository; the results go in the PR description)

- [ ] **Step 1: Desktop, real webcam or synthetic:** frames in 10 s and the #15 probe (`Module.webarProfile`) `render` and `tick` columns, `dev` build against this branch, Filament, alternating runs.
- [ ] **Step 2: Write the device checklist** for the maintainer (served over `adb reverse`): no bars both orientations and URL bar shown/hidden; cube on the marker both orientations; no reinit lines on rotation (marker lost/found recorded); `display: buffer 1080x1821` in portrait; side-by-side screenshots against `dev` for sharpness; taps on marker corners; frames in 10 s searching and tracking, `dev` against branch at the default cap. If the frame count drops measurably, try `maxBufferPixels` 1 MP and record both.
- [ ] **Step 3:** Hand the checklist to the maintainer; record the results in the PR description and the cap's justification.

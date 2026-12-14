# Full-screen display, separated from tracking (#30): design

Issue: [#30](https://github.com/kalwalt/WebAR-Canvas/issues/30). Branch `feat/30-fullscreen-display`, from `dev`.

## Intent

On a phone the demo should look like a native AR app: the camera image fills the screen in both orientations, at the device's own resolution, with no black bars, and the 3D stays locked to the marker. Tracking keeps its own 640×480 landscape frame and its calibration (`camera_para.dat`); only the display follows the screen. This comes before the mobile performance work (#24), so the app is judged on a phone as a user would see it.

## What we found

- **Display today**: `src/shell.html` gives the canvas a fixed 640×480 drawing buffer, shown with `width: 100vw; height: 100vh; object-fit: contain`, and the page has no `<meta name="viewport">` (Chrome on Android lays it out ~980 px wide and scales it down). Both renderers set their viewport once in `init()` (Filament `view->setViewport`, sokol `pass.swapchain.width/height`); nothing resizes it. Both video quads sample the whole texture.
- **The camera rotates its frames on Android** (measured on the maintainer's phone, Chrome, with a probe page using `shell.html`'s exact `getUserMedia` request): landscape delivers **640×480**, portrait delivers **480×640**, and on rotation the `<video>` element changes size live (its `resize` event fires; no reload). Portrait: `portrait-primary`, window 360×607, `devicePixelRatio` 3.
- **Consequence, a bug today**: `capture_video_frame` (`ARBaseEngine.cpp`) draws the video into a fixed 640×480 capture canvas, so in portrait the tracker gets the 480×640 frame squashed sideways, and the calibration no longer matches it. Portrait tracking is wrong today, independently of the bars.
- **The display side already follows the rotation**: `update_webgl_texture` (`ARVideoTexture.cpp`) uploads with `texImage2D(..., video)`, which reallocates the texture at the video's own size, so the texture is the upright 480×640 image in portrait.
- **Input**: `clientToCanvas()` / `clientToCanvasClamped()` (`ARInput.h`, tested) assume the drawing buffer *is* the tracking frame and undo `object-fit: contain`. That assumption ends with this change.

## Goals

1. The page fills the screen in both orientations on Android Chrome, with the URL bar shown and hidden.
2. The drawing buffer follows the canvas's CSS size × `devicePixelRatio`, up to a cap.
3. A fit mode: **cover** (default; fills the viewport, the overflow is cropped) or **contain** (today's look: the whole frame, letterboxed). Set by `Module.webarConfig.fit = 'cover' | 'contain'` and `ARAppConfig::fit`.
4. The 3D stays locked to the marker in both orientations and both fit modes.
5. Portrait tracking is correct: the tracker always gets an upright-for-the-sensor 640×480 frame.
6. Rotating the device does not reinitialise anything: no camera reload, no tracker or detector recreation, no marker reload, no WebGL context recreation.
7. A tap arrives in tracking-frame pixels (0..640, 0..480), in both orientations and both fit modes.
8. Filament and sokol frame the scene identically, by construction (they get the same numbers) and by check.

## Non-goals

- The capture resolution and the camera aspect do not change (640×480; the calibration is 4:3, `arParamChangeSize()` does not recalibrate).
- No change to marker loading or the tracker's configuration.
- No orientation lock: both orientations are supported.
- Capturing larger (e.g. 1280×960, tracking on a reduced frame) is a later change.
- `landscape-secondary` / `portrait-secondary`: the frame arrives upright for the screen; the sensor image is then rotated 180° relative to the calibration, which mirrors the principal point. That is today's behaviour in landscape-secondary and is not addressed here.
- Issues #26, #24 and #2 are out of scope (see "Afterwards").

## Anti-goals

- A full-screen picture with the 3D visibly off the marker: alignment is the point, not the absence of bars.
- Anything that restarts the tracker or the camera on rotation.
- Desktop behaviour that silently changes beyond what the fit mode implies: with `fit: 'contain'` the desktop looks as today; with the default cover a 16:9 desktop window crops the top and bottom of the 4:3 webcam, which is the accepted consequence of cover.

## Approaches considered

- **A. The engine computes the framing once, the renderers apply it (chosen).** A pure header computes the buffer size, viewport, video UV crop, adjusted projection and the client → tracking-frame mapping; both backends receive the same numbers. One place for the math, testable in `core_tests` without a browser; identical framing by construction.
- **B. Each renderer computes its own crop.** Smaller interface change, but the same math twice, which is what the cross-renderer tolerance check exists to catch. Rejected.
- **C. CSS crops (`object-fit: cover`) a 4:3 buffer at device resolution.** Least code, no projection or UV change, but in portrait it draws ~3× the visible pixels on a phone that already spends ~31 ms per frame tracking (#24), and the buffer would not match the device's pixels. Rejected.
- For the rotated portrait frame: **rotate the captured frame back to landscape before tracking (chosen)**, versus tracking the portrait frame with a rotated calibration, which needs the tracker rebuilt on every rotation (forbidden by goal 6). Rejected.

## Design

### Frames and transforms

Three sizes matter:
- the **tracking frame**: 640×480, fixed for the session (`ARAppConfig::videoWidth/Height`);
- the **displayed frame**: the video's current size, 640×480 or 480×640 (`video.videoWidth/Height`);
- the **drawing buffer**: the canvas's pixels, following the screen.

`quarterTurns` (0 or 1) is the rotation from the tracking frame to the displayed frame, **derived from the frame's own shape only**: 0 when the displayed frame has the tracking frame's orientation, 1 when the displayed frame is portrait and the tracking frame landscape. `screen.orientation.angle` is not used. (Design call, after the builder check.) Why the direction hardly matters: the capture and `adjustProjection` use the same `quarterTurns`, so if the chosen quarter turn is the opposite of the camera's, the tracker gets the sensor frame turned 180°, still tracks it, and `R · P` still puts the 3D exactly on the marker. The only residual error is a mirrored principal point (a few pixels for a near-centred `camera_para.dat`), the same error already accepted for the secondary orientations. The expected camera convention is that the portrait frame is the sensor frame turned 90° clockwise; the constant follows it, and the device check notes the pose's stability in portrait against landscape but does not need to "confirm the direction".

**Frames that are neither 640×480 nor 480×640.** `getUserMedia` uses `ideal` constraints, so a camera may deliver 1280×960, 16:9, 720×480 and so on. The **effective displayed frame** is the largest centred rectangle of the tracking frame's aspect (4:3, or 3:4 when portrait) inside the video. The capture crops to it and scales it to 640×480 (after the quarter turn), and the layout computes the video UV transform from the same rectangle (crop offset included), so the tracker and the display always see the same part of the image. A 4:3 video of any size is therefore just scaled, as today. (Design call, after the builder check; today a non-4:3 camera is squashed.)

**Marker continuity on rotation.** The capture derives `quarterTurns` and the crop **from the video's size at capture time** (inside the capture `EM_JS`), not from the polled layout, so no frame is ever captured with a rotation that disagrees with its own shape. The display layout may lag by a tick, which only affects the picture for one frame. A marker-lost/found pair during a rotation is acceptable (the phone physically moves); the device check records the marker events across a rotation as information, not as a pass/fail criterion. (Design call, after the builder check.)

### `src/core/ARDisplay.h` (new, pure C++, tested in `core_tests`)

Input: tracking frame size, the video's size (from which the effective displayed frame and `quarterTurns` follow), canvas CSS size, `devicePixelRatio`, the buffer cap, the fit mode.

Output (`ARDisplayLayout`):
- **buffer size**: `round(css × dpr)`, scaled down uniformly when its pixel count exceeds the cap; at least 1×1.
- **viewport** (x, y, w, h in buffer pixels): the whole buffer for cover; for contain, the largest rectangle of the displayed frame's aspect, centred (the rest is cleared black).
- **video UV transform**: scale and offset about the centre (0.5, 0.5), so Filament's `flipUV` and sokol's manual flip cannot diverge. Cover: with `k = max(vw/fw, vh/fh)`, the visible fractions are `vw/(fw·k)` and `vh/(fh·k)` (≤ 1); contain: scale 1 (the viewport carries the letterbox).
- **clip-space crop** `sx, sy` = 1 / visible fraction (cover), 1 (contain).
- `adjustProjection(P, layout)` → `diag(sx, sy, 1, 1) · R(quarterTurns) · P`, where `R` rotates clip-space x/y by the quarter turns. The tracker's own `P` is not modified.
- `clientToTrackingFrame(client, canvasRect, layout, clamped)`: CSS point → buffer pixel → viewport-local → displayed-frame pixel (through the crop) → tracking-frame pixel (through the inverse rotation). For contain, a point outside the viewport returns false (down/move) or is clamped to the frame's edge (up/cancel), as today. For cover every point on the canvas maps inside the frame.

Reference checks for the tests:
- 640×480 displayed into a 412×915 viewport with cover shows ≈ 0.337 of the frame's width (`(412/915) / (640/480)`).
- Contain with matching aspect: projection unchanged, viewport = buffer.
- **Round trip**: a camera-space point projected with `adjustProjection` to a buffer pixel, mapped back with `clientToTrackingFrame`, lands on the pixel the tracker's own `P` gives in the tracking frame (within 1e-3 px). Run for both fit modes, quarterTurns 0/1/3, landscape and portrait viewports. This is the math-level proof of "3D locked" and "tap maps right".
- UV: the viewport centre samples the displayed frame's centre; the viewport's edges sample `0.5 ± fraction/2`.
- The cap: 360×607 @ dpr 3 (1080×1821, ~1.97 MP) passes uncapped with the chosen cap; a 3840×2160 @ 2 desktop is scaled down to the cap with its aspect kept.

### The cap

Expressed as a maximum pixel count (uniform downscale), default **2,073,600 (1920×1080)**: it covers the maintainer's phone at full density (1080×1821) and a 1080p desktop at dpr 1, and stops a 4K/HiDPI desktop from drawing ~8 MP for a 640×480 video. Configurable as `Module.webarConfig.maxBufferPixels` / `ARAppConfig::maxBufferPixels`. The value is confirmed by measurement (see Verification); if the phone's frame rate drops measurably against today's 640×480 buffer, lower it and record why.

### Config (`ARAppConfig`, `Module.webarConfig`)

- `fit`: `ARFit::Cover` (default) or `ARFit::Contain`; `Module.webarConfig.fit` `'cover'`/`'contain'` (anything else: a warning, default kept).
- `maxBufferPixels`: as above.
- `videoWidth/Height` keep their meaning: the tracking frame.

### The shell page (`src/shell.html`)

- `<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">`.
- Canvas: `width: 100vw; height: 100vh; height: 100dvh;` (the second declaration wins where `dvh` is supported), no `object-fit`, `display: block`, `touch-action: none`. No fixed `width`/`height` attributes needed (the engine sets the buffer).
- `100dvh` is chosen over the visual-viewport API: it is pure CSS, and the engine reads the canvas's resulting box, so either source of the height works the same downstream. If the device check shows the canvas lagging the URL bar, switch the height to `visualViewport` in the shell only.
- `?fit=contain` sets `Module.webarConfig.fit`, as `?kpmWorker=0` does, for A/B checks.

### Engine (`ARBaseEngine`)

- **Display state, polled per tick**: at the start of each tick one `EM_JS` call reads the canvas's CSS box, `devicePixelRatio` and `video.videoWidth/Height`. When any differs from the last applied values, the engine computes a new `ARDisplayLayout`, sets the canvas element size (`emscripten_set_canvas_element_size`, which clears the canvas, so it happens before the render of the same tick), calls `IARRenderer::setDisplay()` and `setProjection(adjustProjection(P, layout))`, and logs one line (`display: buffer WxH, video WxH, turns N, fit cover`). Polling instead of events: one cheap read per tick avoids ordering problems between `resize`, the video's `resize`, URL-bar changes and DPR changes. The video's size before its first frame (0×0) is ignored.
- **Capture**: `capture_video_frame` reads the video's size itself, derives `quarterTurns` and the effective-frame crop from it (the same rule as `ARDisplay.h`), and draws the cropped video into the 640×480 capture canvas through a rotation transform (`ctx.setTransform` + `drawImage` with a source rectangle), so the tracker always receives the landscape frame. The capture canvas and the tracker never change size. The rule's JavaScript copy is kept next to a comment naming its C++ twin, and the browser check exercises both.
- `getProjectionMatrix()` keeps returning the tracker's projection (tracking-frame space), so apps that use it are unchanged.
- The app's `windowResized(w, h)` hook is unchanged (window inner size, once per change).

### Renderer interface (`IARRenderer`)

- `init(canvasSelector, bufferWidth, bufferHeight, videoWidth, videoHeight)`: the buffer and the video texture's initial size are separate.
- New `setDisplay(const ARDisplayLayout &layout)`: buffer size, viewport, video UV transform. Called after `init()` and on every layout change.
- `setProjection()` receives the adjusted projection.
- **Filament**: `video_background.mat` gets a `float4 uvTransform` parameter (scale.xy, offset.xy) applied about the centre in the fragment; `view->setViewport(viewport)`; the clear colour covers the letterbox in contain (to be checked: if Filament clears only the viewport, clear the whole target another way). The imported texture's declared size does not limit sampling after `texImage2D` reallocates it; confirm on the device that the portrait texture shows complete.
- **sokol**: a uniform block for the UV transform in the video shader; `pass.swapchain.width/height` = buffer size; `sg_apply_viewport(viewport)` before the video and mesh draws. The injected image's declared size is likewise only descriptive (verify).

### Input (`ARInput.*`)

`ARInputBridge::toCanvas` maps through `clientToTrackingFrame` with the current layout (shared from the engine). The contract becomes: **coordinates are tracking-frame pixels** (0..640, 0..480), not drawing-buffer pixels; on today's desktop setup the values are the same. Down/move outside the image (contain bars only) are not delivered; up/cancel are delivered clamped, as today. `clientToCanvas` / `clientToCanvasClamped` are removed or reduced to the contain case of the new function; their tests move to the new function's.

### Documentation

`AGENTS.md`: section 2C (input coordinates are tracking-frame pixels; fit mode and cap in config), 2D (capture rotates portrait frames), 2E (display projection = crop · rotation · tracker projection), section 3 (`ARDisplay.h`), section 6 (how to check with a portrait synthetic source). `README` / `CHANGELOG` as usual for a feature.

## Verification

1. **TDD, `core_tests`**: `ARDisplay.h` as listed above, written test-first. `node build-docker.js --renderer sokol --test` (all three runners pass).
2. **Browser, built-in pane, both renderers**: synthetic camera sources via `captureStream()` from a canvas drawing `pinball-demo.jpg`, one 640×480 (landscape) and one 480×640 (the same image rotated 90°, as the phone delivers in portrait). Emulated viewports: mobile portrait (375×812) and landscape (812×375), desktop. Check: no bars in cover, letterbox in contain, the cube on the marker, one `display:` log line per change and no tracker/camera reinit lines on a size change, taps logged at the expected tracking-frame coordinates (tap the marker's known corners).
3. **Filament vs sokol**: the same synthetic sources and viewports; compare the cube's on-screen position (screenshots of both, the projected marker centre computed from the mean pose over a run). Tolerance: 2 buffer pixels, stated in the PR.
4. **Device (maintainer's Android phone, over `adb reverse`)**: no bars in both orientations and with the URL bar shown/hidden; the cube locked on the marker in both orientations; rotation produces no reinit lines in the log (marker-lost/found lines during a rotation are recorded, not failed); the buffer is 1080×1821 in portrait at dpr 3 and the image is visibly sharper than today (side-by-side screenshots); taps on the marker's corners log the expected coordinates.
5. **Desktop with a real webcam**: `fit=contain` looks as today on both renderers; `fit=cover` fills the window.
6. **Cost**: on the phone, frames in 10 s (as #24) and the #15 probe's tick and render columns, today's build against the new one at the cap, searching and tracking. The probe times only main-thread work, so the fill-rate cost shows in frames per 10 s, not in the probe.

## Left to the builder

- Names of types and functions beyond those above; how the layout is shared between the engine and the input bridge.
- Whether `clientToCanvas*` are removed or kept as thin wrappers.
- How Filament's clear covers the letterbox in contain, if `setViewport` alone does not.
- The exact rotation transform in the capture `EM_JS` (it must agree with `R(quarterTurns)` in `adjustProjection`, which the browser check with the rotated synthetic source exercises).

## Afterwards (not in this branch)

- #26: make the KPM-worker fallback log why (its first step), as a separate PR.
- #24: AR2 cost on mobile, after on-device profiling.
- #2: its six phases look done; closing it is the maintainer's call.

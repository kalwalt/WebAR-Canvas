#include "core/ARBaseEngine.h"
#include "WebARCanvasVersion.h"
#include "nft/ARNFTTracker.h"
#include <emscripten.h>
#include <emscripten/html5.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>

// Captures the <video> frame into WASM memory as the tracking frame (width x height, fixed).
// The video may differ (#30): its effective frame is the largest centred rectangle of the
// tracking aspect, turned back by a quarter turn when the video is portrait and the tracking
// frame landscape (an Android phone held upright delivers 480x640). The same rule as
// effectiveFrame() in core/ARDisplay.h: keep the two in step. Read from the video's own size
// here, so no frame is captured with a turn that disagrees with its shape.
EM_JS(int, capture_video_frame, (uint8_t *dest, int width, int height), {
  const video = document.getElementById('ar-video');
  if (!video || video.readyState < video.HAVE_CURRENT_DATA) {
    return 0;
  }

  if (!Module._captureCanvas) {
    Module._captureCanvas = document.createElement('canvas');
    Module._captureCanvas.width = width;
    Module._captureCanvas.height = height;
    Module._captureCtx = Module._captureCanvas.getContext('2d', { willReadFrequently: true });
  }

  var ctx = Module._captureCtx;
  var profile = Module.webarProfile && Module.webarProfile.enabled;
  var t0 = profile ? performance.now() : 0;
  var vw = video.videoWidth || width, vh = video.videoHeight || height;
  var turned = vh > vw && width >= height;
  var aspect = turned ? height / width : width / height;
  var fw = vw, fh = vw / aspect;
  if (vw / vh > aspect) { fh = vh; fw = vh * aspect; }
  var fx = (vw - fw) * 0.5, fy = (vh - fh) * 0.5;
  if (turned) {
    // Tracking pixel (u, v) = (v'', H - u'') for displayed pixel (u'', v''): the inverse of the
    // clockwise quarter turn in adjustProjection().
    ctx.setTransform(0, -1, 1, 0, 0, height);
    ctx.drawImage(video, fx, fy, fw, fh, 0, 0, height, width);
    ctx.setTransform(1, 0, 0, 1, 0, 0);
  } else {
    ctx.drawImage(video, fx, fy, fw, fh, 0, 0, width, height);
  }
  var t1 = profile ? performance.now() : 0;
  var imgData = ctx.getImageData(0, 0, width, height);
  var t2 = profile ? performance.now() : 0;
  HEAPU8.set(imgData.data, dest);
  if (profile) {
    Module.webarProfile.capture = [t1 - t0, t2 - t1, performance.now() - t2];
  }
  return 1;
});

// Returns 1 when the <video> has presented a frame since the last call, so the texture
// upload, the capture and the tracking run once per camera frame instead of once per display
// frame (a 30 fps camera on a 60-144 Hz display). Without requestVideoFrameCallback it always
// returns 1, as before. If the video plays but no callback has arrived for 250 ms (an engine
// that does not fire it for this hidden 1 px element), it also returns 1 on every tick until
// callbacks arrive again, so the texture and the tracking never freeze.
EM_JS(int, video_frame_due, (), {
  var video = document.getElementById('ar-video');
  if (!video || !('requestVideoFrameCallback' in video)) {
    return 1;
  }
  var watch = Module._videoFrameWatch;
  if (!watch || watch.video !== video) {
    watch = Module._videoFrameWatch = { video: video, pending: true, last: performance.now() };
    var onFrame = function() {
      if (Module._videoFrameWatch !== watch) {
        return; // the element was replaced: stop watching the old one
      }
      watch.pending = true;
      watch.last = performance.now();
      video.requestVideoFrameCallback(onFrame);
    };
    video.requestVideoFrameCallback(onFrame);
  }
  if (watch.pending) {
    watch.pending = false;
    return 1;
  }
  var playing = !video.paused && video.readyState >= video.HAVE_CURRENT_DATA;
  return (playing && performance.now() - watch.last > 250) ? 1 : 0;
});

// Opt-in frame timing probe (#4): with Module.webarProfile = { enabled: true }, every tick
// appends one row (milliseconds, wall time of the main thread) to Module.webarProfile.samples.
EM_JS(int, webar_profile_enabled, (), {
  return (Module.webarProfile && Module.webarProfile.enabled) ? 1 : 0;
});

EM_JS(void, webar_profile_record,
      (double upload, double capture, double luma, double track, double appUpdate,
       double render, double tick, int captured, int tracked), {
  var p = Module.webarProfile;
  if (!p.samples) p.samples = [];
  if (!p.columns || !p.columns.length) {
    p.columns = ['upload', 'capture', 'draw', 'getImageData', 'heapSet', 'luma', 'track',
                 'appUpdate', 'render', 'tick', 'captured', 'tracked'];
  }
  var c = (captured && p.capture) || [0, 0, 0];
  p.samples.push([upload, capture, c[0], c[1], c[2], luma, track, appUpdate, render, tick,
                  captured, tracked]);
  p.capture = null;
});

// The display state for ARDisplay.h (#30): the canvas's CSS size, devicePixelRatio and the
// video's size (0 x 0 before its first frame) into out[0..4]. 0 if the canvas is missing.
EM_JS(int, webar_display_state, (const char *selector, double *out), {
  var canvas = document.querySelector(UTF8ToString(selector));
  if (!canvas) return 0;
  var rect = canvas.getBoundingClientRect();
  var video = document.getElementById('ar-video');
  HEAPF64[(out >> 3) + 0] = rect.width;
  HEAPF64[(out >> 3) + 1] = rect.height;
  HEAPF64[(out >> 3) + 2] = window.devicePixelRatio || 1;
  HEAPF64[(out >> 3) + 3] = video ? video.videoWidth : 0;
  HEAPF64[(out >> 3) + 4] = video ? video.videoHeight : 0;
  return 1;
});

// A canvas with no CSS size takes its box from its own width/height attributes, which the engine
// sets from that box times devicePixelRatio: it would grow (or shrink) every tick. Such a canvas
// gets its CSS size pinned to the box it has now; a canvas sized by CSS is left alone.
EM_JS(void, webar_pin_canvas_css_size, (const char *selector), {
  var canvas = document.querySelector(UTF8ToString(selector));
  if (!canvas) return;
  var before = canvas.getBoundingClientRect();
  var w = canvas.width, h = canvas.height;
  canvas.width = w + 1;
  canvas.height = h + 1;
  var after = canvas.getBoundingClientRect();
  canvas.width = w;
  canvas.height = h;
  if (after.width !== before.width || after.height !== before.height) {
    canvas.style.width = before.width + 'px';
    canvas.style.height = before.height + 'px';
  }
});

ARBaseEngine::ARBaseEngine() = default;

ARBaseEngine::~ARBaseEngine() {
  if (nftTracker) {
    nftTracker->teardown();
  }
  // renderer is released after this body: the app's own entities are gone by then.
}

bool ARBaseEngine::init(const ARAppConfig &config) {
  printf("WebAR-Canvas v%s\n", WEBAR_CANVAS_VERSION_STRING);
  const int width = config.videoWidth;
  const int height = config.videoHeight;

  // --- STEP 1: The rendering backend (WebGL 2 context, scene, video background) ---
  // The display (#30): the first layout from the canvas as laid out now; the tracking frame in
  // a buffer of its size if the canvas has no size yet. pollDisplay() follows it every tick.
  canvasSelector = config.canvasSelector;
  webar_pin_canvas_css_size(canvasSelector.c_str());
  displayInput = ARDisplayInput();
  displayInput.trackWidth = width;
  displayInput.trackHeight = height;
  displayInput.fit = config.fit;
  displayInput.maxBufferPixels = config.maxBufferPixels;
  ARDisplayInput first = displayInput;
  ARDisplayLayout layout;
  if (pollDisplay(first)) layout = computeDisplayLayout(first);
  if (layout.valid) {
    displayInput = first;
  } else {
    ARDisplayInput fallback = displayInput;
    fallback.cssWidth = width;
    fallback.cssHeight = height;
    layout = computeDisplayLayout(fallback);
  }
  renderer = createRenderer();
  if (!renderer || !getRenderer().init(canvasSelector.c_str(), layout.bufferWidth,
                                       layout.bufferHeight, width, height)) {
    return false;
  }
  applyDisplayLayout(layout);

  // --- STEP 2: Initialize NFT Subsystem (Setup & setCamera) ---
  printf("Initializing ARNFTTracker...\n");
  nftTracker = std::make_unique<ARNFTTracker>();
  int cameraID = nftTracker->loadCamera(config.cameraParamPath);
  if (cameraID < 0) {
    printf("ERROR: Failed to load camera parameter file %s\n", config.cameraParamPath.c_str());
    return false;
  }

  if (nftTracker->setup(width, height, cameraID) < 0) {
    printf("ERROR: Failed to setup ARNFTTracker with cameraID %d\n", cameraID);
    return false;
  }

  if (nftTracker->setupAR2() < 0) {
    printf("ERROR: Failed to setup AR2 / KPM in ARNFTTracker\n");
    return false;
  }

  // --- STEP 3: Load the NFT marker datasets ---
  for (const std::string &markerPath : config.markerPaths) {
    if (markerPath.empty()) continue;
    printf("Loading NFT marker from: %s\n", markerPath.c_str());
    int markerId = nftTracker->loadMarker(markerPath);
    if (markerId < 0) {
      printf("ERROR: Failed to load NFT marker from: %s\n", markerPath.c_str());
      return false;
    }
    const auto &markerData = nftTracker->getMarkerData(markerId);
    printf("NFT Marker [%d] loaded successfully: %dx%d @ %d DPI\n",
           markerId, markerData.width, markerData.height, markerData.dpi);
  }
  markerEvents.reset();
  markerTracked.assign(nftTracker->getMarkerCount(), false);

  // Retrieve calculated OpenGL camera frustum projection matrix
  const ARdouble *lens = nftTracker->getCameraLens();
  for (int i = 0; i < 16; ++i) {
    projectionMatrix[i] = static_cast<float>(lens[i]);
  }

  printf("NFT Camera Frustum Projection Matrix (Column-Major):\n");
  for (int r = 0; r < 4; ++r) {
    printf("  [%9.4f %9.4f %9.4f %9.4f]\n",
           projectionMatrix[0 * 4 + r],
           projectionMatrix[1 * 4 + r],
           projectionMatrix[2 * 4 + r],
           projectionMatrix[3 * 4 + r]);
  }
  for (int i = 0; i < 16; ++i) trackerProjection[i] = lens[i];
  nearPlane = nftTracker->getNearPlane();
  farPlane = nftTracker->getFarPlane();
  projectionKnown = true;
  applyDisplayLayout(displayLayout); // the display projection, now that the lens is known

  // 4. App hook
  setup();

  return true;
}

void ARBaseEngine::updateTracking() {
  if (!nftTracker) return;

  uint8_t *frameBuf = nftTracker->getVideoFrame();
  int w = nftTracker->getWidth();
  int h = nftTracker->getHeight();

  frameCaptured = frameBuf && capture_video_frame(frameBuf, w, h);
  if (frameCaptured) {
    nftTracker->update();

    if (nftTracker->getMarkerCount() > 0 && nftTracker->isMarkerTracked(0)) {
      isTracking = true;
      nftTracker->getTransformMatrix(0, modelViewMatrix);
    } else {
      isTracking = false;
      std::fill(modelViewMatrix, modelViewMatrix + 16, 0.0f);
    }
    dispatchMarkerEvents();
  }
}

// onMarkerFound / onMarkerLost for every marker whose tracked state changed on this frame.
void ARBaseEngine::dispatchMarkerEvents() {
  // Also covers markers the app loads after init() (getNFTTracker()->loadMarker()).
  markerTracked.resize(nftTracker->getMarkerCount(), false);
  markerPoses.resize(markerTracked.size());
  for (std::size_t i = 0; i < markerTracked.size(); ++i) {
    markerTracked[i] = nftTracker->isMarkerTracked(static_cast<int>(i));
    nftTracker->getTransformMatrix(static_cast<int>(i), markerPoses[i].data()); // zeros if lost
  }
  markerEvents.update(markerTracked, [this](int i) { onMarkerFound(i); },
                      [this](int i) { onMarkerLost(i); });
}

bool ARBaseEngine::getMarkerPose(int markerIndex, float out[16]) const {
  const bool known = markerIndex >= 0 && markerIndex < static_cast<int>(markerTracked.size());
  const bool tracked = known && markerTracked[markerIndex];
  for (int i = 0; i < 16; ++i) out[i] = tracked ? markerPoses[markerIndex][i] : 0.0f;
  return tracked;
}

void ARBaseEngine::tick(void *arg) {
  auto *app = static_cast<ARBaseEngine *>(arg);
  app->applyDisplayState(); // the screen, the URL bar or the camera's frame may have changed
  if (webar_profile_enabled()) {
    app->profiledTick();
    return;
  }
  app->updateVideoFrame();     // New camera frame only: texture upload, capture, NFT tracking
  app->beforeUpdate();         // ARBaseApp: marker anchors
  app->update(app->nextDeltaTime()); // App hook: logic and animation
  app->draw();                 // App hook: just before the render
  app->getRenderer().render(); // Draw the video background and the scene
}

void ARBaseEngine::updateVideoFrame() {
  if (!video_frame_due()) {
    // Same camera frame as last tick: keep the texture, the pose and the tracking state.
    frameCaptured = false;
    return;
  }
  getRenderer().updateVideoTexture(); // GPU path: update the video texture
  updateTracking();                   // CPU path: capture video frame & run NFT tracking
}

// The same steps as tick() and updateVideoFrame(), timed (milliseconds, wall time of the main
// thread; GPU work runs asynchronously and is not included). Keep it in step with them.
// The appUpdate column covers update() and draw().
void ARBaseEngine::profiledTick() {
  const double t0 = emscripten_get_now();
  const bool due = video_frame_due();
  if (due) getRenderer().updateVideoTexture();
  const double t1 = emscripten_get_now();
  if (due) {
    updateTracking();
  } else {
    frameCaptured = false;
  }
  const double t2 = emscripten_get_now();
  beforeUpdate();
  update(nextDeltaTime());
  draw();
  const double t3 = emscripten_get_now();
  getRenderer().render();
  const double t4 = emscripten_get_now();

  double luma = 0.0, track = 0.0;
  if (frameCaptured && nftTracker) {
    const NFTUpdateTimings timings = nftTracker->getLastUpdateTimings();
    luma = timings.lumaMs;
    track = timings.trackMs;
  }
  // capture = updateTracking() - luma - track: the JS capture plus the pose read-out.
  webar_profile_record(t1 - t0, (t2 - t1) - luma - track, luma, track, t3 - t2, t4 - t3,
                       t4 - t0, frameCaptured ? 1 : 0, isTracking ? 1 : 0);
}

float ARBaseEngine::nextDeltaTime() {
  const double now = emscripten_get_now();
  const double seconds = computeDeltaSeconds(lastTickMs, now);
  lastTickMs = now;
  return static_cast<float>(seconds);
}

bool ARBaseEngine::pollDisplay(ARDisplayInput &input) const {
  double state[5];
  if (!webar_display_state(canvasSelector.c_str(), state)) return false;
  input.cssWidth = state[0];
  input.cssHeight = state[1];
  input.devicePixelRatio = state[2];
  input.videoWidth = static_cast<int>(state[3]);
  input.videoHeight = static_cast<int>(state[4]);
  return true;
}

void ARBaseEngine::applyDisplayState() {
  if (!renderer) return;
  ARDisplayInput input = displayInput;
  if (!pollDisplay(input)) return;
  if (input.cssWidth == displayInput.cssWidth && input.cssHeight == displayInput.cssHeight &&
      input.devicePixelRatio == displayInput.devicePixelRatio &&
      input.videoWidth == displayInput.videoWidth &&
      input.videoHeight == displayInput.videoHeight) {
    return; // nothing changed
  }
  const ARDisplayLayout layout = computeDisplayLayout(input);
  if (!layout.valid) return; // e.g. no size while hidden: keep the current layout
  displayInput = input;
  applyDisplayLayout(layout);
}

void ARBaseEngine::applyDisplayLayout(const ARDisplayLayout &layout) {
  if (layout.bufferWidth != displayLayout.bufferWidth ||
      layout.bufferHeight != displayLayout.bufferHeight) {
    // Resizing clears the canvas; this tick's render follows.
    emscripten_set_canvas_element_size(canvasSelector.c_str(), layout.bufferWidth,
                                       layout.bufferHeight);
  }
  const bool changed = !displayLayout.valid || layout.bufferWidth != displayLayout.bufferWidth ||
                       layout.bufferHeight != displayLayout.bufferHeight ||
                       layout.videoWidth != displayLayout.videoWidth ||
                       layout.videoHeight != displayLayout.videoHeight ||
                       layout.viewport.width != displayLayout.viewport.width ||
                       layout.viewport.height != displayLayout.viewport.height;
  displayLayout = layout;
  getRenderer().setDisplay(layout);
  if (projectionKnown) {
    double projection[16];
    adjustProjection(trackerProjection, layout, projection);
    getRenderer().setProjection(projection, nearPlane, farPlane);
  }
  if (changed) {
    printf("display: buffer %dx%d, video %dx%d, turns %d, %s\n", layout.bufferWidth,
           layout.bufferHeight, layout.videoWidth, layout.videoHeight, layout.quarterTurns,
           displayInput.fit == ARFit::Cover ? "cover" : "contain");
  }
}

void ARBaseEngine::run() {
  emscripten_set_main_loop_arg(ARBaseEngine::tick, this, 0, 1);
}

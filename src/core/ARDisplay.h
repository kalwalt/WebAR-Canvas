#ifndef AR_DISPLAY_H
#define AR_DISPLAY_H

#include <cmath>

/**
 * The display, separated from tracking (#30): pure C++, tested in core_tests.
 *
 * Three sizes: the tracking frame (fixed, e.g. 640x480, what the tracker and camera_para.dat
 * see), the video as the camera delivers it (640x480, or 480x640 when an Android phone is held
 * in portrait), and the drawing buffer (the canvas's CSS size x devicePixelRatio, capped).
 *
 * The effective displayed frame is the largest centred rectangle of the tracking frame's aspect
 * inside the video (3:4 instead of 4:3 when the video is portrait and the tracking frame
 * landscape: quarterTurns = 1, the displayed frame is the tracking frame turned 90 degrees
 * clockwise). The capture crops the same rectangle, so tracker and display see the same image.
 *
 * Conventions:
 * - Tracking pixel (u, v), v down <-> NDC x = 2u/W - 1, y = 1 - 2v/H.
 * - The viewport is in buffer pixels with a bottom-left origin (GL).
 * - Video UV transform about the centre: videoUV = (viewportUV - 0.5) * uvScale + 0.5 + uvOffset.
 */

enum class ARFit { Cover, Contain };

struct ARRect {
  double x = 0, y = 0, w = 0, h = 0; // pixels
};

struct ARViewport {
  int x = 0, y = 0, width = 0, height = 0; // buffer pixels, origin bottom-left
};

struct ARDisplayInput {
  int trackWidth = 640, trackHeight = 480;
  int videoWidth = 0, videoHeight = 0; // 0x0: not started, the tracking size stands in
  double cssWidth = 0, cssHeight = 0, devicePixelRatio = 1.0;
  long long maxBufferPixels = 2073600; // 1920x1080
  ARFit fit = ARFit::Cover;
};

struct ARDisplayLayout {
  bool valid = false;
  int bufferWidth = 0, bufferHeight = 0;
  ARViewport viewport;
  int quarterTurns = 0;
  ARRect frame;                        // effective displayed frame, video pixels
  int videoWidth = 0, videoHeight = 0; // as used (after the 0x0 substitution)
  float uvScale[2] = {1.0f, 1.0f};
  float uvOffset[2] = {0.0f, 0.0f};
  double clipScaleX = 1.0, clipScaleY = 1.0;
  int trackWidth = 0, trackHeight = 0;
  double cssWidth = 0, cssHeight = 0;
};

/** The effective displayed frame inside a videoWidth x videoHeight video, and its quarter turns. */
inline ARRect effectiveFrame(int videoWidth, int videoHeight, int trackWidth, int trackHeight,
                             int &quarterTurns) {
  const bool turned = videoHeight > videoWidth && trackWidth >= trackHeight;
  quarterTurns = turned ? 1 : 0;
  const double aspect = turned ? static_cast<double>(trackHeight) / trackWidth
                               : static_cast<double>(trackWidth) / trackHeight;
  ARRect r;
  if (static_cast<double>(videoWidth) / videoHeight > aspect) {
    r.h = videoHeight;
    r.w = videoHeight * aspect;
  } else {
    r.w = videoWidth;
    r.h = videoWidth / aspect;
  }
  r.x = (videoWidth - r.w) * 0.5;
  r.y = (videoHeight - r.h) * 0.5;
  return r;
}

/** round(css x dpr), scaled down uniformly to at most maxPixels; at least 1x1. */
inline void displayBufferSize(double cssWidth, double cssHeight, double dpr, long long maxPixels,
                              int &width, int &height) {
  double w = cssWidth * dpr, h = cssHeight * dpr;
  width = static_cast<int>(std::lround(w));
  height = static_cast<int>(std::lround(h));
  if (maxPixels > 0 && static_cast<double>(width) * height > static_cast<double>(maxPixels)) {
    const double s = std::sqrt(static_cast<double>(maxPixels) / (w * h));
    width = static_cast<int>(std::floor(w * s));
    height = static_cast<int>(std::floor(h * s));
  }
  if (width < 1) width = 1;
  if (height < 1) height = 1;
}

/** Everything the engine and the renderers need for one display state. */
inline ARDisplayLayout computeDisplayLayout(const ARDisplayInput &in) {
  ARDisplayLayout l;
  if (!(in.cssWidth > 0.0) || !(in.cssHeight > 0.0) || !(in.devicePixelRatio > 0.0) ||
      in.trackWidth <= 0 || in.trackHeight <= 0) {
    return l;
  }
  l.trackWidth = in.trackWidth;
  l.trackHeight = in.trackHeight;
  l.cssWidth = in.cssWidth;
  l.cssHeight = in.cssHeight;
  const bool started = in.videoWidth > 0 && in.videoHeight > 0;
  l.videoWidth = started ? in.videoWidth : in.trackWidth;
  l.videoHeight = started ? in.videoHeight : in.trackHeight;
  l.frame = effectiveFrame(l.videoWidth, l.videoHeight, in.trackWidth, in.trackHeight,
                           l.quarterTurns);
  displayBufferSize(in.cssWidth, in.cssHeight, in.devicePixelRatio, in.maxBufferPixels,
                    l.bufferWidth, l.bufferHeight);

  const double bw = l.bufferWidth, bh = l.bufferHeight;
  double visibleX = 1.0, visibleY = 1.0; // fractions of the frame that the viewport shows
  if (in.fit == ARFit::Cover) {
    l.viewport = {0, 0, l.bufferWidth, l.bufferHeight};
    const double k = std::fmax(bw / l.frame.w, bh / l.frame.h);
    visibleX = bw / (l.frame.w * k);
    visibleY = bh / (l.frame.h * k);
  } else {
    const double s = std::fmin(bw / l.frame.w, bh / l.frame.h);
    const int w = static_cast<int>(std::lround(l.frame.w * s));
    const int h = static_cast<int>(std::lround(l.frame.h * s));
    l.viewport = {(l.bufferWidth - w) / 2, (l.bufferHeight - h) / 2, w, h};
  }
  l.clipScaleX = 1.0 / visibleX;
  l.clipScaleY = 1.0 / visibleY;
  l.uvScale[0] = static_cast<float>(l.frame.w / l.videoWidth * visibleX);
  l.uvScale[1] = static_cast<float>(l.frame.h / l.videoHeight * visibleY);
  l.uvOffset[0] = static_cast<float>((l.frame.x + l.frame.w * 0.5) / l.videoWidth - 0.5);
  l.uvOffset[1] = static_cast<float>((l.frame.y + l.frame.h * 0.5) / l.videoHeight - 0.5);
  l.valid = true;
  return l;
}

/**
 * The projection for the display: out = diag(clipScaleX, clipScaleY, 1, 1) * R * in, column-major,
 * where R turns clip space with the frame (one quarter turn: (x, y) -> (y, -x)). in is the
 * tracker's projection for the tracking frame; it is not modified.
 */
inline void adjustProjection(const double in[16], const ARDisplayLayout &layout, double out[16]) {
  for (int c = 0; c < 4; ++c) {
    const double x = in[c * 4 + 0], y = in[c * 4 + 1];
    const bool turned = layout.quarterTurns == 1;
    out[c * 4 + 0] = layout.clipScaleX * (turned ? y : x);
    out[c * 4 + 1] = layout.clipScaleY * (turned ? -x : y);
    out[c * 4 + 2] = in[c * 4 + 2];
    out[c * 4 + 3] = in[c * 4 + 3];
  }
}

/**
 * A CSS client point to tracking-frame pixels (0..trackWidth, 0..trackHeight). rectLeft and
 * rectTop are the canvas's client origin; its size is layout.cssWidth x cssHeight. False, with x
 * and y untouched, for a point off the canvas or (contain) off the viewport, unless clamped,
 * which maps it to the frame's nearest edge. Always false for an invalid layout.
 */
inline bool clientToTrackingFrame(double clientX, double clientY, double rectLeft, double rectTop,
                                  const ARDisplayLayout &layout, bool clamped, float &x, float &y) {
  const ARViewport &vp = layout.viewport;
  if (!layout.valid || vp.width <= 0 || vp.height <= 0) return false;
  const double localX = clientX - rectLeft, localY = clientY - rectTop;
  // Buffer pixels, then pixels from the viewport's top-left corner.
  const double vpTop = layout.bufferHeight - vp.y - vp.height;
  double px = localX * layout.bufferWidth / layout.cssWidth - vp.x;
  double py = localY * layout.bufferHeight / layout.cssHeight - vpTop;
  const bool inside = localX >= 0.0 && localY >= 0.0 && localX < layout.cssWidth &&
                      localY < layout.cssHeight && px >= 0.0 && py >= 0.0 && px < vp.width &&
                      py < vp.height;
  if (!inside && !clamped) return false;
  if (clamped) {
    px = std::fmin(std::fmax(px, 0.0), static_cast<double>(vp.width));
    py = std::fmin(std::fmax(py, 0.0), static_cast<double>(vp.height));
  }
  // Viewport NDC, then the tracking frame's NDC (undo the crop, then the quarter turn).
  const double xn = (2.0 * px / vp.width - 1.0) / layout.clipScaleX;
  const double yn = (1.0 - 2.0 * py / vp.height) / layout.clipScaleY;
  const bool turned = layout.quarterTurns == 1;
  const double tx = turned ? -yn : xn;
  const double ty = turned ? xn : yn;
  x = static_cast<float>((tx + 1.0) * 0.5 * layout.trackWidth);
  y = static_cast<float>((1.0 - ty) * 0.5 * layout.trackHeight);
  return true;
}

#endif // AR_DISPLAY_H

# KPM worker on a throttled page (#26) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A covered, throttled or background page no longer makes the app give up the KPM worker, and every fallback says exactly why.

**Architecture:** `KpmWorkerLink::poll()` counts each gap between polls against its deadlines only up to 200 ms (the rest moves the deadlines). On fallback the link builds a details string from its state and hands state, reason and details to the transport, whose browser side publishes them as `Module.webarKpmWorker`.

**Tech Stack:** C++17, Emscripten 4.0.17 in Docker (`node build-docker.js`), Node test runners, Playwright Chrome for the browser reproduction.

**Spec:** `docs/superpowers/specs/2026-12-15-kpm-worker-throttling-design.md`

## Global Constraints

- Worktree `D:/kalwalt-github/WebAR-Canvas-wt/fix-26-kpm-throttle`, branch `fix/26-kpm-worker-throttling`, PR into `dev`.
- Builds only through `node build-docker.js`; tests: `node build-docker.js --renderer sokol --test` (about 3 min; no Filament needed). Run builds in the background, never two on one build folder.
- Deadline lengths unchanged: `kLoadTimeoutMs` 15000, `kReadyTimeoutMs` 5000, `kPassTimeoutMs` 2000. New: `kMaxFrameGapMs` 200.
- A fallback stays final for the session; `onError` falls back at once.
- No Embind, `-fno-rtti`; JS-called functions in `EXPORTED_FUNCTIONS` (AGENTS.md).
- Conventional Commits, plain `git commit` (no `--author`), ending with `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.
- Bulk output (logs, screenshots, builds kept for comparison) in `D:/kalwalt-github/WebAR-Canvas-runs/issue-26/`.
- No phone testing by Claude; the phone check is the maintainer's, optional, at the end.

## Review Focus

- A pass started right after a long gap: `startPass` resets `m_lastPollMs`, so the first poll after it must not see the whole gap. Covered by `a_throttled_pass_is_not_given_up`.
- `onRuntimeLoaded` during a throttled start-up resets the ready deadline's start: the 5 s must count active time from then, not wall time. Covered by `a_throttled_start_up_is_not_given_up`.
- A fallback before any camera (constructor: disabled, no transport) must still produce details and a status without reading uninitialised times. Covered by `fallback_details_name_the_state`.
- A fallback logged once only, with the details on the same line (tooling greps `KPM worker unavailable`). Covered by the existing `falls_back_without_ready`.
- `Module.webarKpmWorker` must exist before the first frame when the page disables the worker, so a script reading it never sees `undefined` on that path. Checked in Task 4's browser run with `?kpmWorker=0`.

---

### Task 1: Baseline build and reproduction before the change

**Files:** none in the repository; output in `D:/kalwalt-github/WebAR-Canvas-runs/issue-26/`.

- [ ] **Step 1:** In the worktree: `node build-docker.js --renderer sokol -j 8` (background, log to `runs/issue-26/baseline-build.log`). Expected: exit 0, `build-wasm-sokol/videoTest.{html,js,wasm,kpm.js,kpm.wasm}`.
- [ ] **Step 2:** Run the tests on the baseline: `node build-docker.js --renderer sokol --test` (log `baseline-test.log`). Expected: all runners pass (records the count to compare).
- [ ] **Step 3:** Copy `build-wasm-sokol` to `runs/issue-26/baseline-sokol/` with the synthetic-camera harness (`runs/issue-30/harness/*`).
- [ ] **Step 4:** Serve it (`python -m http.server 8020 --directory <baseline-sokol>`), open `synthetic.html` in Playwright's Chrome, and reproduce:
  - (a) minimise the window (CDP `Browser.getWindowForTarget` + `Browser.setWindowBounds {windowState: 'minimized'}`) right after load, before `KPM worker ready`; restore after 20 s;
  - (b) once ready and searching, minimise for 30 s and restore;
  - for each, record the frame interval while minimised (a `requestAnimationFrame` counter in the page), the console's `KPM worker` lines, and whether a marker is then found.
- [ ] **Step 5:** Write `runs/issue-26/baseline-repro.md`: per case, frame interval, fallback yes/no and its reason. Expected: at least one case falls back with frames at about 1 Hz; if neither does, record it and note which episode stays unexplained (no assertion: this is the evidence).

### Task 2: Active-time deadlines

**Files:**
- Modify: `src/nft/KpmWorkerLink.h`, `src/nft/KpmWorkerLink.cpp`
- Test: `tests/nft_tests.cpp`

**Interfaces:**
- Produces: `static constexpr double KpmWorkerLink::kMaxFrameGapMs = 200.0;` and the test helper `static void runThrottledFrames(const NFTDetector &d, double ms, double intervalMs)` (advances `gFakeNowMs` by `intervalMs` and calls `d.idle()` until `ms` has passed).

- [ ] **Step 1: Write the failing tests** in `tests/nft_tests.cpp`, registered in `kTests`:

```cpp
static void a_throttled_start_up_is_not_given_up() {
  LinkFixture f;
  WorkerKpmDetector d(f.link, nullptr, kFrame);
  runThrottledFrames(d, 60000.0, 1000.0);  // module loading: 12 s active of 15
  CHECK(f.link.state() == KpmWorkerLink::State::Starting);
  f.link.onRuntimeLoaded();
  runThrottledFrames(d, 20000.0, 1000.0);  // loaded: 4 s active of 5
  CHECK(f.link.state() == KpmWorkerLink::State::Starting);
  f.ready();
  CHECK(f.link.state() == KpmWorkerLink::State::Worker);
}

static void a_throttled_pass_is_not_given_up() {
  LinkFixture f;
  WorkerKpmDetector d(f.link, nullptr, kFrame);
  f.ready();
  std::vector<unsigned char> luma(kFrame, 0);
  gFakeNowMs += 5000.0;  // a long gap just before the pass
  d.idle();
  d.start(luma.data(), nullptr, 0);
  runThrottledFrames(d, 8000.0, 1000.0);  // 1.6 s active of 2
  CHECK(!d.idle() && f.link.state() == KpmWorkerLink::State::Worker);
  f.link.onResult(f.transport->matches.back().gen, 1, {detectionAt(0)});
  std::vector<NFTDetection> out;
  int resultNum = -1;
  CHECK(d.collect(out, resultNum) && out.size() == 1);
}

static void a_throttled_pass_is_still_given_up_eventually() {
  LinkFixture f;
  WorkerKpmDetector d(f.link, nullptr, kFrame);
  f.ready();
  std::vector<unsigned char> luma(kFrame, 0);
  d.start(luma.data(), nullptr, 0);
  runThrottledFrames(d, 12000.0, 1000.0);  // 2.4 s active
  CHECK(f.link.state() == KpmWorkerLink::State::Fallback);
}

static void normal_frames_after_throttling_count_in_full() {
  LinkFixture f;
  WorkerKpmDetector d(f.link, nullptr, kFrame);
  f.ready();
  std::vector<unsigned char> luma(kFrame, 0);
  d.start(luma.data(), nullptr, 0);
  runThrottledFrames(d, 5000.0, 1000.0);  // 1 s active
  runFrames(d, 900.0);
  CHECK(f.link.state() == KpmWorkerLink::State::Worker);
  runFrames(d, 200.0);
  CHECK(f.link.state() == KpmWorkerLink::State::Fallback);
}

static void an_error_falls_back_at_once_while_throttled() {
  LinkFixture f;
  WorkerKpmDetector d(f.link, nullptr, kFrame);
  runThrottledFrames(d, 3000.0, 1000.0);
  f.link.onError("load failed");
  CHECK(f.link.state() == KpmWorkerLink::State::Fallback);
}
```

- [ ] **Step 2: Run** `node build-docker.js --renderer sokol --test`. Expected: the three "not given up" / "count in full" tests fail (`check failed` lines in `nft_tests`); `a_throttled_pass_is_still_given_up_eventually` and the error test pass already (they pin behaviour the change must keep).
- [ ] **Step 3: Implement** in `KpmWorkerLink::poll()`: `if (gap > kMaxFrameGapMs) { m_initSentMs += gap - kMaxFrameGapMs; m_matchSentMs += gap - kMaxFrameGapMs; }`, replacing the `gap > kPassTimeoutMs` rule; update the comment and the header's comment on the deadlines ("active time: a gap between frames counts up to 200 ms").
- [ ] **Step 4: Run** the tests. Expected: all runners pass, including `a_frozen_page_does_not_fall_back` and `falls_back_when_a_pass_never_answers` unchanged.
- [ ] **Step 5: Commit** `fix(nft): count only active time against the KPM worker's deadlines (#26)`.

### Task 3: Fallback details and the page status

**Files:**
- Modify: `src/nft/KpmTransport.h`, `src/nft/KpmWorkerLink.h`, `src/nft/KpmWorkerLink.cpp`, `src/nft/WorkerTransport.h`, `src/nft/WorkerTransport.cpp`
- Test: `tests/nft_tests.cpp` (`FakeTransport` records statuses)

**Interfaces:**
- Consumes: Task 2's active-time bookkeeping.
- Produces:
  - `virtual void KpmTransport::reportStatus(const char *state, const std::string &reason, const std::string &details) {}` (default no-op); `state` is `"starting"`, `"worker"` or `"fallback"`.
  - `const std::string &KpmWorkerLink::fallbackDetails() const` (empty until fallback).
  - The link calls `reportStatus("worker", "", "")` in `onReady()` when it switches, and `reportStatus("fallback", reason, details)` in `fallBack()`.
  - Details format, exact: `was <starting|worker>, module <loaded|loading>, markers pending <n>, init <n>, pass <running gen <g>|none>, waited <a> ms active / <w> ms wall, last frame gap <g> ms` where "waited" is measured from the deadline's start (`m_initSentMs` while starting with a camera, `m_matchSentMs` while a pass runs; `0 ms` for both when neither applies, e.g. a fallback in the constructor). Times are rounded to whole ms. Requires keeping the unshifted send times (`m_initSentWallMs`, `m_matchSentWallMs`).
  - The warning line: `KPM worker unavailable (<reason>; <details>): running KPM on the main thread`.
  - Browser side: `WorkerTransport::reportStatus` sets `Module.webarKpmWorker = { state, reason, details, visibility: document.visibilityState, focused: document.hasFocus(), timeMs: performance.now() }` through an EM_JS function `webar_kpm_report_status(const char *state, const char *reason, const char *details)`; it works without a started worker (the disabled path).

- [ ] **Step 1: Write the failing tests:**

```cpp
static void fallback_details_name_the_state() {
  LinkFixture f;
  WorkerKpmDetector d(f.link, nullptr, kFrame);
  f.link.onRuntimeLoaded();
  runThrottledFrames(d, 4000.0, 1000.0);  // 0.8 s active
  runFrames(d, KpmWorkerLink::kReadyTimeoutMs);
  CHECK(f.link.state() == KpmWorkerLink::State::Fallback);
  const std::string &s = f.link.fallbackDetails();
  CHECK(s.find("was starting") != std::string::npos);
  CHECK(s.find("module loaded") != std::string::npos);
  CHECK(s.find("markers pending 1") != std::string::npos);
  CHECK(s.find("pass none") != std::string::npos);
  CHECK(s.find("last frame gap 16 ms") != std::string::npos);
  CHECK(f.transport->statuses.back() == "fallback");
  // Before any camera: details exist and read no unset times.
  LinkFixture disabled(false);
  CHECK(disabled.link.fallbackDetails().find("waited 0 ms active / 0 ms wall") != std::string::npos);
  CHECK(disabled.transport->statuses == std::vector<std::string>{"fallback"});
}

static void a_pass_timeout_names_the_pass() {
  LinkFixture f;
  WorkerKpmDetector d(f.link, nullptr, kFrame);
  f.ready();
  CHECK(f.transport->statuses.back() == "worker");
  std::vector<unsigned char> luma(kFrame, 0);
  d.start(luma.data(), nullptr, 0);
  runFrames(d, KpmWorkerLink::kPassTimeoutMs + 64.0);
  const std::string &s = f.link.fallbackDetails();
  CHECK(s.find("was worker") != std::string::npos);
  CHECK(s.find("pass running gen") != std::string::npos);
  CHECK(f.link.fallbackReason() == "a pass got no result within 2 s");
}
```

`FakeTransport` gets `std::vector<std::string> statuses;` and `void reportStatus(const char *s, const std::string &, const std::string &) override { statuses.push_back(s); }`. Note: `LinkFixture(false)` builds the link with `enabled=false`, so the constructor's fallback must reach the transport (it is attached before `fallBack`).

- [ ] **Step 2: Run** the tests. Expected: compile error (`statuses`, `fallbackDetails`, `reportStatus` unknown), then, once the declarations exist with empty bodies, the new checks fail.
- [ ] **Step 3: Implement** the interfaces above; add `_webar_kpm_report_status`'s dependencies (`$UTF8ToString`) to the existing `EM_JS_DEPS`.
- [ ] **Step 4: Run** the tests. Expected: all runners pass; the Node runs show the new long warning line for trackers built with the default transport.
- [ ] **Step 5: Commit** `feat(nft): say why the KPM worker was given up, and publish its status (#26)`.

### Task 4: Browser reproduction after the change, docs, measure-fps

**Files:**
- Modify: `AGENTS.md` (the KPM worker fallback bullet, line ~62: deadlines in active time, the details line, `Module.webarKpmWorker`)
- Modify (outside the repo): `D:/kalwalt-github/WebAR-Canvas-runs/issue-30/measure-fps.js` (print `Module.webarKpmWorker` in the `measureFps` setup line; also copy to `runs/issue-26/`)

- [ ] **Step 1:** Build the branch: `node build-docker.js --renderer sokol -j 8`; copy the harness into `build-wasm-sokol`.
- [ ] **Step 2:** Repeat Task 1 Step 4's cases (a) and (b) on the branch build (port 8021), same timings. Expected: no `KPM worker unavailable` line; `Module.webarKpmWorker.state === 'worker'` after restore; the marker is found after restore.
- [ ] **Step 3:** Remove `videoTest.kpm.js` from the served copy and load. Expected: one `KPM worker unavailable (the worker failed to load or run...; was starting, module loading, ...)` line and `Module.webarKpmWorker.state === 'fallback'` with a non-empty `details`. Load `?kpmWorker=0`. Expected: `Module.webarKpmWorker.state === 'fallback'`, reason `disabled by the page`, before the first frame.
- [ ] **Step 4:** Write `runs/issue-26/branch-repro.md` beside the baseline one (same table).
- [ ] **Step 5:** Update `AGENTS.md` and `measure-fps.js`; run `node build-docker.js --renderer sokol --test` once more. Expected: all pass.
- [ ] **Step 6: Commit** `doc(nft): the KPM worker's active-time deadlines and status (#26)`.

### Final

- Whole-branch review (`requesting-code-review`, plus the `wasm-reviewer` agent for the AGENTS.md rules); fix Critical/Important test-first.
- PR into `dev`. Its description accounts for the three episodes of #26 (episode 1: `8e01e5a`; episode 2: no record, now logged; episode 3: Task 1's reproduction and this fix), the Live Server worker failure seen on the phone during #30 (`the worker failed to load or run`, no message; the python server works), and the optional phone check (background the tab while tracking, resume, `Module.webarKpmWorker.state` still `worker`).

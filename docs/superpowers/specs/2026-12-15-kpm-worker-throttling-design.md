# KPM worker on a covered, throttled or background page (#26): design

## Intent

A phone user who switches apps, gets a notification or locks the screen and comes back must still get the KPM worker, not a silent fallback to main-thread KPM (about 45 ms per pass on a desktop, 400 ms on a mid-range phone). When the app does fall back, it must say exactly why, so the next occurrence can be explained instead of filed as a harness artefact.

## What happens today

- `KpmWorkerLink` has three deadlines: 15 s for the worker's module to load, 5 s from loaded to ready, 2 s per pass. They are checked only in `poll()`, which runs on rendered frames (`WorkerKpmDetector`).
- `8e01e5a`: a gap between two polls longer than 2 s (a hidden tab, a sleeping device) moves the deadlines by the whole gap.
- A covered or throttled window still renders, at about 1 frame per second in Chrome. A 1 s gap is under the 2 s threshold, so the whole second counts against the worker; a pass slowed by the throttled page can miss its 2 s, and the fallback lasts the session.
- The fallback logs a short reason (`KPM worker unavailable (a pass got no result within 2 s)`) and nothing about the link's state; nothing outside the console records it.

## Goals

1. Time a throttled page spends between frames does not count against the worker.
2. Every fallback logs which deadline or event caused it and the link's state, and the state is readable by a page or a measurement script.
3. Browser reproduction: covered or hidden during start-up and during a pass, before and after the change.
4. The three episodes of #26 are each accounted for in the PR.

## Non-goals

- AR2 off the main thread (#24); respawning the worker after a fallback (a fallback stays final for the session).
- Changing the deadlines' lengths (15 s, 5 s, 2 s).

## Anti-goals

- A dead worker that is never detected on a page running normally. Once frames run at a normal rate again, a dead worker must still be given up within its deadline.
- An error the worker reports (`onerror`, a failed load) waiting for a deadline: it still falls back at once.

## Approaches

1. **Logging and reproduction only**, fix in a second round. Follows the issue's "what to do first"; slower to reach users.
2. **Logging plus active-time deadlines** (chosen): the same logging, and each gap between polls counts against the deadlines only up to a cap; the rest is treated as a pause. Generalises `8e01e5a` from "a freeze" to "any long gap", which covers throttling; testable with the existing fake clock.
3. **Deadlines counted in frames as well as time** (a pass fails only after 2 s and N frames). Also covers throttling, but a phone's frame rate varies 2× with heat, so N is hard to choose; dropped.

## Design

### Active time

- `poll()`: `gap = now - lastPoll`; when `gap > kMaxFrameGapMs`, the deadlines move by `gap - kMaxFrameGapMs`. This replaces the `gap > kPassTimeoutMs` rule.
- `kMaxFrameGapMs = 200` (Claude's call): about 6 frames at 30 fps, above the worst tick measured on the Oppo A72 (63 ms, #24). A page throttled to 1 Hz then spends 10 s per 2 s pass deadline and 75 s per 15 s load deadline; a normally running page is unaffected.
- A frozen page (60 s gap) still moves the deadlines (by 59.8 s): the existing test stays.

### Fallback details

- On fallback the link records: the reason; the state it was in (starting / worker); whether the module had loaded; markers messages pending; the init count; the pass generation; the deadline's elapsed active time and wall time; the gap since the previous poll.
- The warning line carries them: `KPM worker unavailable (<reason>; state starting, module loaded, markers pending 0, ...): running KPM on the main thread`.
- The page can read the status: `Module.webarKpmWorker = { state, reason, details, visibility, focused }`, set on ready and on fallback (`visibility` = `document.visibilityState`, `focused` = `document.hasFocus()` at that moment, from the JS side). measure-fps.js (local tool, not in the repo) prints it in its setup line.

### Reproduction (browser)

In Playwright's Chrome, whose hidden or covered window drops to about 1 Hz: hide the window before ready; hide it during a pass for over 10 s; restore; check `Module.webarKpmWorker.state` is still the worker and a marker is still found. Run the same on a build before the change to see the fallback. With the worker file missing, the fallback still happens, with its reason. Builds use the sokol renderer (the worker path does not depend on the renderer).

### Phone

One short check by the maintainer at the end, only if wanted: the tab backgrounded during tracking, then resumed.

## Tests (TDD, `nft_tests.cpp`, fake clock and fake transport)

- Polls every 1000 ms with no answer: no fallback for 60 s while the module loads (12 s active of 15), 20 s once it has loaded (4 s of 5), 8 s during a pass (1.6 s of 2); the answer then still counts.
- A pass throttled past its active deadline (12 s at 1 Hz) does fall back: the deadline is stretched, not removed.
- Normal-rate polls after a throttled stretch: fallback when the active time reaches the deadline.
- A 60 s freeze: no fallback (existing).
- Normal polls with no answer: fallback at the deadline, unchanged (existing).
- A fallback's details name the state, module loaded, markers pending and the deadline.
- `onError` falls back at once, throttled or not.

## Left to the builder

- Names of the status fields and of the details struct; whether the status is set through `KpmTransport` or a separate EM_JS.
- How the browser reproduction is scripted (Playwright code or the in-app browser with `window` hiding).

### M12 — GPU-native export and application ownership (post-v0.1)

**Status: planned.** This is a separate improvement phase, not a prerequisite for the
scoped Intel/software v0.1 decision. Correctness or reliability failures discovered here
may require a v0.1 fix through M7/M10; architectural preference alone does not. M11 keeps
its existing targeted UI/ownership and responsiveness checks. Do not reopen closed work.

**Problem and code evidence (2026-10-16).** `export_timeline_on` constructed
`FrameSource(nullptr)`, so export decoded in software (changed 2026-10-19 by
[ADR-0022](adr/0022-export-hardware-decode.md): hardware decode where validated). Its Vulkan branch composites those
frames, then calls `read_nv12()` for the VA-API writer or `read_display()` for software
encoding (`apps/omamovie/src/exporter.cpp`). `EncodedFrame` owns CPU pixels in a vector;
the current NV12 compute pass writes a host-visible readback buffer, not an exportable
NV12 image (`libs/compositor/src/nv12_pass.cpp`).
`EncodeStage` passes NV12 bytes to `VideoWriter::write_nv12`, which calls
`av_hwframe_transfer_data` to upload them to a VA-API surface straight from the readback
rows (`libs/media/src/video_writer.cpp`; the former row copy into an AVFrame was removed on
2026-10-21, 4K CPU 16.1 → 13.95 ms/frame, [A/B](Research/evidence/2026-10-21-va-upload-borrowed-nv12.md)). The H.264 encode itself can use VA-API; the
pixel round-trip around its encoder input is a measured, avoidable 4K export cost,
not evidence of CPU-only encoding or proof that this cost dominates wall time.
On the 4K23.976/240-frame fixture, about 2.986 GB crosses each
explicit software-input/staging, Vulkan → CPU NV12, row-copy and CPU → VA-API upload
boundary. The [first baseline](Research/evidence/2026-10-15-export-transfer-baseline.md)
and [newer phase split](Research/evidence/2026-10-16-export-transfer-phases.md) measure
GPU conversion, fence wait, mapped host copy, row copy, upload and process CPU; the
newer run exported 240 frames in 8.85 s. Stages overlap, so their timings must not
be added as export wall time. Each is a single-run diagnostic, not an A/B speedup
estimate. The explicit avoidable movement establishes architectural headroom; driver
internal copies remain unknown. Preview's VA-API → Vulkan input import is an
implemented, validated Intel viewer boundary, not export validation.

The missing export boundary is **GPU-native compositor output → hardware-encoder input**:

```text
software decode → Vulkan compositor → GPU NV12 conversion
    → GPU-to-CPU readback → CPU row copy into AVFrame
    → CPU-to-VA-API surface upload → VA-API H.264 encode
```

This is distinct from decoder → compositor input, where the Intel viewer already
imports VA-API surfaces without mandatory CPU pixel readback.

`Session` owns export jobs/progress and other project, edit, playback, viewer, media and
recovery state (`session.hpp`); `TimelineView.qml` and `Main.qml` still use ancestor context
such as `session`, `root` and `actions`. Existing `ClipDrag` and incremental/compact
storyline paths are useful boundaries and performance constraints, not reasons to build a
new UI framework. [M11 inventory](analysis/m11-inventory-2026-10-14.md) found that a
transport owner would need too many shared inputs, so it is not an automatic extraction.

#### Sequence: one vertical change at a time

1. **Complete and repeat the transfer baseline, first task.** The [2026-10-16 phase
   split](Research/evidence/2026-10-16-export-transfer-phases.md) already records software
   decode output, staging row copies, GPU NV12 timestamps, fence wait, mapped host copy,
   writer row copies, VA-API upload, process CPU, path and downgrade reason on one 1080p60
   and one 4K23.976 run. Keep counts/bytes for each explicit boundary and independent
   output checks. Pin fixtures, build, driver, codec/profile, resolution/rate, effects,
   hardware/software choice, load and repeat count; add process CPU/frame, peak RAM/VRAM
   where available and GPU activity. Repeat under comparable conditions before any A/B.
   GPU dispatch and fence wait overlap queued work, and source-plane bytes are payload
   presented to staging, not measured bus traffic. Do not add phase totals or infer
   absence of driver-internal copies.
2. Define a GPU-native encoder input contract at the media/encoder boundary: image or
   surface handle, format (NV12 now; P010-capable design), color metadata, rational PTS,
   ready/reuse synchronization and explicit lifetime. Keep the CPU-frame contract for
   fallback. Choose the concrete API only after tracing current `VideoFrame`, compositor
   output and `VideoWriter` ownership; do not add a universal backend interface.
3. Compare the smallest Intel Vulkan output → VA-API input pilot using two concrete routes:
   FFmpeg 9's existing [Vulkan → DRM PRIME → VA-API frame mapping](https://ffmpeg.org/doxygen/9.0/hwcontext__vulkan_8c_source.html)
   and direct exportable memory/DMA-BUF surface import. FFmpeg's mapping operates on its
   `AVVkFrame`; the current compositor owns its own Vulkan resources, so adopting that
   route may cost more than a direct import. Neither route has been integrated or measured
   here. Check format and DRM modifiers, device identity, plane layout, ownership transfer,
   ready/reuse synchronization, pool capacity, cancellation and device loss on the same
   fixture. Use [Vulkan's modifier requirements](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_image_drm_format_modifier.html)
   and the [FFmpeg 9 VA-API DRM mapping](https://ffmpeg.org/doxygen/9.0/hwcontext__vaapi_8c_source.html)
   to define the pilot's compatibility checks, not to assume it will work on this driver.
   Record actual driver/API constraints and the simpler working route in a new ADR before
   replacing the writer path. Do not infer AMD/NVIDIA support. *Route check (2026-10-21,
   [evidence](Research/evidence/2026-10-21-m12-encoder-input-routes.md)):* on the Intel host
   FFmpeg 9's mapping fails three ways (iHD refuses its exported DMA-BUF; VA-API cannot be
   derived from Vulkan; reverse mapping crashes FFmpeg), while a VA-API encode surface exported
   as DMA-BUF imports into OmaMovie's device as writable R8/RG8 planes and GPU writes read back
   exactly through VA-API (`tools/spikes/s7_va_encode_surface.cpp`); `s8_va_encode_pool.cpp`
   writes surfaces of `h264_vaapi`'s own pool on the GPU and encodes them: 120/120 frames match an
   independent decode within one level. *Compositor side (2026-10-21):*
   `VulkanCompositor::write_nv12` writes the last render's NV12 into two caller-owned storage
   images (R8 luma, RG8 CbCr; foreign-queue ownership transfer when another driver owns them),
   byte-identical to `read_nv12` (`tests/compositor/test_nv12_planes.cpp`, 0 of 270 rows differ).
   `tools/spikes/s9_compositor_to_encoder.cpp` then writes the compositor's NV12 into
   `h264_vaapi`'s own surfaces and encodes it beside today's readback route: the movies are
   byte-identical at 320×180, 1080p and 4K, and the step to the encoder took 2.1-2.5 instead of
   9.2-10.5 ms per 4K frame. Route recorded in [ADR-0023](adr/0023-gpu-native-encoder-input.md).
   *Export path (2026-10-21, off by default):* `ExportRequest::gpu_input` makes the export write
   each frame into the encoder's surfaces (`media::EncoderSurfaces`, `VideoWriter::write_surface`);
   `ExportStats::encoder_input` names the route. `tests/app/test_export_gpu_input.cpp`: the movie
   is byte-identical to the readback route's, and a device lost at frame 10 finishes on the CPU
   with every frame right; a surface failure on a working device falls back to the readback with
   its reason. *Whole-export A/B* ([evidence](Research/evidence/2026-10-21-export-gpu-input-ab.md),
   pilot switch `OMA_EXPORT_GPU_INPUT=1`): the 4K23.976 240-frame export went from a median
   8.07 to 7.00 s wall and 12.4 to 9.9 s user CPU, and the 1080p23.976 479-frame one from 4.97
   to 4.40 s and 7.4 to 5.9 s, outputs byte-identical. Layered, effect, 4K and 60 fps fixtures
   followed ([evidence](Research/evidence/2026-10-21-gpu-input-layers-effects.md)). Left before it
   is the default (ADR-0023 accepted 2026-11-28): synchronisation without a CPU wait per frame and
   other vendors. The surface-failure fallback is tested with an injected failure (2026-11-28,
   Intel): the movie stays byte-identical to the readback route's.
4. Keep working-space → NV12 conversion on GPU for the first path. Specify P010 planes,
   color tags and synchronization in the contract, but do not make P010 or HDR a v0.1 gate
   or claim HDR without a separately validated color pipeline. Compare decoded output frames,
   color, audio and timing against the independent oracle before removing the mandatory
   compositor readback. Remeasure the *same* fixtures after that removal and record transfer
   counts, process CPU/frame, peak memory and GPU use; no speedup factor is assumed.
   *Decode ahead (2026-10-21, [evidence](Research/evidence/2026-10-21-export-decode-ahead.md)):*
   the export builds frame k+1 (evaluation, decode, import) on its own worker while frame k
   renders; on the headless bench (`tools/bench/export-headless`) the 4K 240-frame export went
   from about 6.6 to 4.6 s on the readback route and 5.2 to 4.4 s with GPU-native input.
   *Layer pass (2026-10-21, [evidence](Research/evidence/2026-10-21-composite-native-taps.md)):*
   that 4K export was GPU-bound (render engine busy ~86% of wall), not held by the per-frame
   fence wait, so the pass itself was cut first: one bilinear tap on the source grid and no
   target read for opaque pixels. Byte-identical movies; 4K GPU-native input 3.50 → 2.77 s,
   readback 3.72 → 3.37 s (medians, `export_bench`). Reading the engines afterwards: render-engine
   time includes encoder/driver work (FFmpeg's own VA-API transcode of the fixture keeps it busy
   1.3-2.7 s), the video engines have capacity 2 (`vcs0`, `vcs1`; about half busy), and the
   export's per-frame breakdown now puts the encode stage on the critical path (~13 ms a frame,
   with the renderer waiting ~2 ms for it). Low-power VDENC (`low_power=1`) moves the encoder off
   the render engine but kept the video engines busy 4.55 s in FFmpeg alone, more than the whole
   export, so it is not adopted. The per-frame fence wait stays open behind the encoder.
5. Hardware decode during export, moved ahead of steps 2–4 on evidence (2026-10-19,
   [ADR-0022](adr/0022-export-hardware-decode.md)): the existing
   `VideoDecoder`/`FrameSource` mechanism cut 4K process CPU per frame from 272 to 43 ms
   with pixel-identical output ([A/B](Research/evidence/2026-10-19-export-hardware-decode.md)).
   Still open: export beside live viewer decode, other vendors, multi-stream and long scenes.
6. Extract export ownership from `Session` only where its job lifecycle, pinned snapshot,
   progress, cancellation and publication/recovery state have a clear owner. Preserve
   `Session`'s QML properties/signals and the existing export/recovery tests. Do not make
   `ExportController` a wrapper around free functions or automatically absorb recovery.
7. Map and extract one QML subtree with explicit properties and intent signals, starting
   where `TimelineView`'s ancestor-ID coupling and repeated gestures actually change
   together. Keep engine edit state in `Session`/timeline. Preserve viewport filtering,
   compact storyline, incremental model notifications and delegate reuse. Measure the 5,000
   clip workload before and after each timeline extraction.
8. Reassess playback/viewer, project/recovery and media ownership separately. The current
   [transport note](analysis/m11-transport-owner-note.md) is a counterexample to extracting
   by class size. An `EditController` must own application behavior beyond `timeline::Editor`
   to justify existing.

#### Ownership map to confirm before extraction

Current observed owners: `Session` contains `editor_` (which owns the active timeline),
project path/state, media paths, `AudioPlayer`, `VideoScheduler`, software and hardware `FrameSource`s, thumbnail
and waveform caches, and worker/viewer/export job pools (`session.hpp`). An export request
copies/pins its timeline, paths and LUTs; export constructs its own Vulkan device and
compositor (`exporter.hpp`). Verify each lifetime and signal path in the implementation
inventory before moving it. The target is one owner per lifecycle with acyclic dependencies;
`Session` remains the QML facade. Controllers should consume explicit immutable state or
services, not call one another through an event bus or service locator.

```text
main: viewer GPU device → PreviewItem/Qt bridge (outlives Session)
Session: Editor → active Timeline; project path/media paths; AudioPlayer + VideoScheduler
         FrameSources; caches; worker/viewer/export JobPools; QML properties/signals
export job: pinned Timeline + paths + LUTs → export-owned GPU device/compositor
            → bounded EncodeStage → VideoWriter → staged movie/publication
```

Before an extraction, list each `Session` property/signal and its current producer,
thread and QML consumer. Keep the public facade initially and forward notifications
without cycles. Record lifetime order for jobs, FrameSources, pooled surfaces and devices.

#### Acceptance, evidence and fallback

- Report **zero-copy decode**, **zero-copy compositor input**, **zero-copy compositor output**,
  **zero-copy encoder input** and **end-to-end zero-copy video path** separately, with the
  hardware, codec, negotiated path and measured boundary named. End-to-end requires
  instrumentation showing no mandatory CPU pixel readback/upload from decode through encode
  on that path. CPU-side audio, timestamps, mux metadata and control logic do not by
  themselves negate a *video* claim. Treat unknown driver-internal copies as unknown.
- Validate decoded output frames and frame count, color/frame fidelity, audio samples and
  A/V sync, cancellation, device loss, export publication/recovery and software fallback.
  Run 1080p60 and at least one 4K workload on available Intel hardware. Record throughput,
  CPU time per frame, GPU use where measurable, stage latency, peak memory and transfer
  counts/bytes against the baseline on the same fixtures and machine.
- Select a path explicitly: Intel compositor-output → encoder-input path where negotiated and validated → current GPU
  staged path → CPU reference/software encoder. Log each downgrade with the failed boundary
  and reason. A device loss must preserve the current completed-output/recovery contract.
- For QML, rerun GUI smoke and manual keyboard/pointer/context-menu/source-viewer,
  roll/slip/slide, drag/trim, resize, text-scaling and accessibility checks. For Session,
  rerun affected app tests, GUI smoke, sanitizer subset and export/recovery tests. The
  5,000-clip latency and memory comparison must show no material regression or explain it.

**Risks:** DRM modifier incompatibility, VA surface import rejection, implicit driver
copies, synchronization deadlocks, extra pool memory, Qt/device contention, output color
drift, QML binding churn and signal/API regressions. Any failed pilot returns to the
validated staged path while evidence and design are revised.

**Out of scope:** AMD/NVIDIA support claims without hardware, universal GPU abstraction,
full HDR, complete QML or Session rewrites, React/Redux inside Qt, service locator, global
event bus, dependency framework, aesthetic file splitting and file-count/LOC gates.

**Done when:** the Intel decode → composite → encode video path passes the named correctness,
A/V, failure and 1080p60/4K checks without mandatory CPU pixel round-trip, with reproducible
before/after measurements and working fallback; at least the highest-coupled QML boundary
has explicit inputs/intents without long-timeline regression; independent lifecycle work
has left `Session` behind a stable QML facade with documented, acyclic ownership. An
unsuccessful interop pilot is recorded as a bounded finding, not marked done.

[← Implementation plan](implementation-plan.md)

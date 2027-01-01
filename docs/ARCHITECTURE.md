# Echo architecture

This document records the technical decisions behind Echo and explains how
the pieces fit together. It is written for developers extending Echo.

## 1. Decisions (ADR summary)

| Decision | Choice | Why | Rejected alternatives |
|---|---|---|---|
| Language | C++20 | Real-time audio needs predictable latency, no GC, direct OS APIs. | C# (GC pauses on the audio path), Rust (no toolchain on the target machine, smaller Windows audio ecosystem). |
| Audio API | WASAPI (shared, exclusive, IAudioClient3 low-latency shared, loopback, process loopback) | Native to Windows 10/11, no third-party SDK, supports every capture mode Echo needs. | ASIO (Steinberg's SDK license forbids redistributing the SDK and most consumer devices lack ASIO drivers; ASIO-only hardware can still be used through its WDM/WASAPI driver). PortAudio/RtAudio (an extra abstraction layer that hides the loopback/process-loopback features Echo depends on). |
| UI | Dear ImGui (docking) on Direct3D 11 | MIT licensed, a few files, renders at monitor rate on its own thread with zero coupling to audio, fully custom widgets (faders, meters, knobs, "Friendly Pop" cards, switches and tiles). | JUCE (AGPLv3 or commercial since v8; would force AGPL on the whole app), Qt (large LGPL deployment, plugin/DLL management), WebView2 UI (a second runtime and an IPC boundary). |
| Virtual endpoints | Integrate with any installed loopback-cable driver; no Echo kernel driver is shipped | A user-mode app cannot create audio endpoints. A new kernel driver must be EV-signed and attestation-signed by Microsoft to load on Secure Boot systems; shipping an unsigned driver would require users to disable signature enforcement, which Echo must never ask for. | Writing/bundling a SysVAD-derived driver (unsignable here), bundling VB-CABLE (license forbids redistribution). See `VIRTUAL_DEVICES.md`. |
| Per-app capture | WASAPI process loopback (`AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK`) | Official API (Windows 10 2004+), no driver, captures a process tree. Exclude-mode on Echo's own PID gives "all system audio except Echo", which cannot feed back. | Hooking/injection (fragile, anti-cheat hostile). |
| Per-app output selection | Undocumented `IAudioPolicyConfigFactory` (same as Windows Volume mixer), clearly marked experimental, user-initiated only | Lets users send an app to a virtual cable from inside Echo. | — (Windows offers no documented API; fallback opens Windows Settings). |
| DSP | Own implementations of published algorithms | Exact control over real-time safety (no allocation/locks), MIT-compatible, testable. | LGPL/GPL DSP libraries (license), Rubber Band (GPL/commercial). |
| AI inference | ONNX Runtime C API loaded dynamically (optional) | MIT, CPU everywhere, DirectML GPU builds available, stable C ABI usable from any compiler. Echo works fully without it. | Python runtimes (deployment), PyTorch/LibTorch (size, CUDA coupling). |
| Settings | JSON (nlohmann/json), atomic writes with backup | Human-readable, documented, diff-friendly, recoverable. | Registry (opaque, not portable). |
| Build | CMake + Ninja; LLVM-MinGW (clang, static libc++) or MSVC | Reproducible without Visual Studio (no admin install needed); MSVC also supported. | MSBuild-only projects. |

## 2. Module map

```
src/core      Real-time engine: ring buffers, resampler + drift control, sources,
              sinks, strips, buses, graph snapshots, engine thread, meters,
              recorder (WAV writer thread), logging.            [no UI, no WASAPI]
src/dsp       Effect base class, chain runner (bypass crossfades, fault isolation),
              FFT, biquads, STFT, pitch detector, pitch shifters, what a speaker's
              voice is like (VoiceTraits), all effects.
src/session   Session model, MixerController (turns the model into engine graphs),
              DeviceBackend interface, JSON serialisation, presets, paths.
src/audio     Windows platform layer: device enumeration + hot-plug, WASAPI streams,
              process loopback, app sessions, per-app routing, virtual cables,
              WasapiBackend (implements DeviceBackend).
src/ai        AI voices through ONNX Runtime (loaded only if installed): RVC voices,
              model packages, the realistic Girl Voice (Chatterbox*), and what they
              share: networks built from weight files (OnnxGraph), the stream of pieces
              between the audio thread and theirs (PieceStream).
src/ui        Dear ImGui application: header and screens (home, voices, mixer, apps,
              devices, recorder, settings with diagnostics), effects editor, setup
              guide; Pop.* holds the shared widgets, Theme.* the light/dark palettes.
src/app       Win32 window, Direct3D 11, main loop, crash handling, single instance.
tests         doctest unit/integration tests with generated signals and fake devices.
tools         echo_hwtest (real-hardware probe), icon and test-model generators,
              ONNX Runtime fetch script.
```

`echo_core` (core + dsp + session + ai) has no dependency on WASAPI, so all
mixing, routing, DSP and controller logic is tested with fake devices.

## 3. Signal path

```
capture device / app process / loopback / test tone
   -> device thread (WASAPI, MMCSS "Pro Audio") -> lock-free ring (device rate)
   -> engine thread: adaptive resampler (rate conversion + clock-drift control)
   -> SOURCE (shared: one stream per device, many strips may read it)
   -> STRIP: channel mapping -> trim/polarity -> effect chain -> fader/pan/mute/solo
              -> sends (per bus: on/off, gain, pre/post fader), feedback-blocked if looping
   -> BUS: sum of sends -> bus effect chain -> fader/mute/mono -> safety limiter
   -> SINK (one per output device, sums all buses assigned to it)
   -> adaptive resampler -> lock-free ring -> device thread -> WASAPI render
```

Buses are the outputs: "A" buses usually target physical devices, "B" buses
target virtual cables (virtual microphones). Several buses may target the
same device; one bus targets at most one device.

## 4. Real-time rules

The engine thread and the device threads never allocate, lock, log, or touch
files. Concretely:

* **Graph changes** are published as immutable `GraphSnapshot`s through one
  atomic pointer. The UI builds the snapshot (allocating freely), swaps it
  in, and frees the old one only after the engine has finished two further
  blocks (epoch counter). Every runtime object referenced by a snapshot is
  kept alive by the snapshot's `keepAlive` list, so deletion always happens
  on the UI thread.
* **Parameters** (faders, sends, effect parameters) are atomics written by the
  UI and read once per block; DSP smooths them (linear ramps, per-block
  coefficient glides) so changes never click.
* **Device I/O** goes through single-producer/single-consumer rings sized at
  stream creation.
* **Statistics** (meters, underruns, drift, CPU) flow back through atomics; the
  UI and the diagnostics view turn them into text.
* **Fault isolation**: every effect's output is checked per block; an effect
  that produces NaN/Inf or a blown-up level is reset, its block replaced by
  the dry signal, and after three faults it is auto-bypassed and flagged in
  the UI. Exceptions never cross the audio callback (`try/catch` around each
  effect and around the block).
* **Denormals** are flushed to zero on every real-time thread (SSE FTZ/DAZ).
* **Effect resets** may run on the audio thread (re-enable, fault recovery),
  so every `onReset()` is allocation-free (RNNoise is re-initialised in place
  with `rnnoise_init`; delay lines are sized for their maximum in `prepare`).
* **Switching effects on/off** never drops audio: a freshly enabled (or newly
  added) effect is reset, then the dry signal is passed through for the
  effect's latency before a 10 ms crossfade (otherwise a latent effect such as
  noise suppression, 20 ms, would output silence for that long). A whole
  chain's A/B bypass (strips and buses) is a 15 ms crossfade; while bypassed,
  the chain keeps running in the background for up to 10 s so a quick A/B
  switch back is seamless, then stops and restarts cleanly on return.

## 5. Clocking, buffers and drift

Every physical device has its own crystal; two devices nominally at 48 kHz
differ by tens to hundreds of ppm. Echo picks one output device as the
**engine clock** (the first online physical bus, or the one the user marks).

* **Even blocks** (`core/BlockClock.h`). A high-resolution timer starts the
  engine's blocks at even intervals. The intervals follow the clock device: a
  controller holds that device's buffer at its level by asking for slightly
  longer or shorter ones, so this output needs no resampling for drift.
  Without an output, or while it is stuck, the engine carries on at the last
  known pace. (Up to 0.1.5 the clock device woke the engine whenever its
  buffer ran low. The blocks then came in that device's bursts, and every
  other buffer had to be large enough for the bursts.) Blocks missed during a
  hold-up of up to 20 ms are made up for at once; after a longer one they are
  skipped and every buffer drops its backlog, so the delay never builds up.
  A device that is about to run dry also wakes the engine, in case the timer
  is late.
* **Resampling.** All other devices pass through a variable-ratio
  windowed-sinc resampler (Kaiser window, 16/32/64 taps selectable, 512-phase
  table with linear phase interpolation). A PI controller holds each device's
  buffer at its level by nudging the ratio (clamped to ±0.5 %). The same
  resampler performs fixed rate conversion (e.g. 44.1 kHz devices in a 48 kHz
  engine).
* **Levels are smooth lines.** A device fills (or empties) its ring in whole
  packets, so the ring's level at the moment of an engine block is a sawtooth
  whose phase slowly wanders with the clock difference; controlling on it
  turns that phase into false "drift" (corrections swinging by more than
  1000 ppm). Each device thread therefore publishes a `FlowStamp` (frames
  moved, when, and what the device still holds) through a lock-free sequence
  lock, and the engine controls on the continuous level: for an input the age
  of the oldest waiting sample, for an output how long the device can play
  before it needs a sample written now. Simulated (300 ppm, ±1.5 ms jitter,
  150 s): correction range 268–332 ppm vs −64…+1404 ppm without the stamps
  (`tests/test_clock.cpp`).
* **How much is buffered.** With even blocks and smooth levels, each buffer
  holds only what its device takes or brings at once, plus a little for
  threads that wake up late: an output one period + 5 ms (less in shared mode,
  where Windows keeps a second period queued itself), an input one packet +
  one block + 10 ms. Inputs need more, because Windows hands a microphone's
  packets over late whenever the PC suddenly gets busy: with 5 ms a real USB
  microphone ran dry when 24 threads of work started at once; with 10 ms the
  only gap in three such runs was one Windows reported itself, and it was
  covered (TESTING.md, section 6).
* **Gaps are covered** (`core/GapFiller.h`). When a buffer runs dry anyway,
  the sound that was just playing is continued: its waveform repeats at the
  best-matching period and fades out if nothing follows within 40 ms; what
  arrives next is blended in, in step with the waveform (packet-loss
  concealment as in ITU-T G.711 Appendix I). A hole of a few milliseconds is
  a loud click; a repeated pitch period is close to inaudible. Outputs do this
  in the device thread (`core/RenderFeed.h`), so it also works while the
  engine is held up. Packets that Windows lost from an input are noticed by
  the position every packet carries and made up where they were lost
  (`core/CaptureFeed.h`), so the buffer doesn't run dry a moment later either.
  Covered gaps still count as dropouts in Diagnostics.
* **Adaptive margin.** Every hand-over is watched for how much audio was left
  at its tightest. After a dropout, and already after a near miss, the buffer
  grows by what was lacking (up to two periods); after ten calm minutes it
  shrinks again in small steps. Stable systems keep the lowest delay; one with
  regular hiccups stops dropping out after the first of them.
* **Exclusive mode uses 5 ms periods.** The device thread has one period to
  answer each buffer event. Measured on the development machine with a game
  running, Windows woke such a thread more than 3 ms late 32 times an hour and
  never 5 ms late, so the 3 ms periods used up to 0.1.5 clicked now and then
  without anything counting it. Late answers are now counted
  (`EndpointStats::late`): in everyday use the virtual cable has about four an
  hour.

`tests/SimPath.h` runs the real sources, sinks, clock and device feeds in
simulated time against devices with measured wake-up times; TESTING.md has the
delays and dropouts before and after.

## 6. Device lifecycle

`DeviceManager` registers an `IMMNotificationClient`; notifications only set a
dirty flag. The UI thread's `MixerController::update()` rescans, and every
0.5 s checks stream health: streams that report `AUDCLNT_E_DEVICE_INVALIDATED`
(unplug, disable, format change, sleep) are dropped and reopened when the
device is back (matched by ID, then by friendly name). The engine keeps
running throughout; a missing input produces silence and a missing output is
skipped. After system resume the app restarts audio cleanly.

* **Asynchronous opening.** Streams are opened on their own device thread
  (`WasapiCapture/WasapiRender::openAsync`); the controller adopts a stream
  into the graph once it reports Running (checked every UI frame) and shows
  "Starting..." meanwhile. A slow driver (the Realtek output takes ~0.5 s
  here) never blocks the UI; failures report Windows' message, a device that
  does not respond within 10 s times out, and streams abandoned while still
  opening are parked until their thread finishes (destroying them never waits).
* **Windows default devices.** Inputs and outputs set to "Windows default"
  follow the user's default-device changes (they are reopened on the new
  default when Windows notifies a change).
* **Virtual cables** installed while Echo runs are picked up automatically by
  an unassigned virtual (B) bus; buses the user set are never changed.

## 7. Feedback protection

The controller builds a graph: strip → bus (enabled sends), bus → output
device, output device → strips that listen to it (loopback of that device, or
the recording side of the same virtual cable). Any send whose bus can reach
its own strip is a loop; with protection on (default) the send is muted by an
atomic flag and the UI shows a warning. The "all system audio except Echo"
source is loop-free by construction (Windows excludes Echo's process).

## 8. Latency

Echo reports *estimates* computed from real buffer states (device latency
reported by WASAPI, buffer levels, resampler group delay, block size, effect
latency). Microphone → a virtual cable's kind of output takes about 43 ms with
256-sample blocks on real devices with the PC busy (0.1.5: 55 ms), before
effects and whatever the receiving app adds; in simulated time it is 39, 41 and
46 ms with 128, 256 and 480 (0.1.5: 43, 49 and 55 ms). Smaller blocks,
low-latency shared mode and
exclusive mode reduce Echo's share. No end-to-end latency is promised without
measuring the user's hardware (Diagnostics view, `echo_hwtest playback`, cable
loopback test).

## 9. Effects

All effects derive from `Effect` (parameters with metadata, `prepare()` off
the audio thread, `process()` in place on 1 or 2 channels). The chain runner
keeps signals mono while possible (an effect flagged `widensStereo` switches
the chain to stereo) and crossfades bypass changes over 10 ms. Effects with
look-ahead/latency report it (verified against the measured delay by a test
for every such effect); the inspector shows per-effect latency and CPU (the
chain runner times each effect with QPC and keeps a smoothed share of real
time). See `FEATURES.md` for the full list and their test status.

Effects may take a **reference input** (`usesReference()`): a strip names a
reference source (`StripModel::reference`, e.g. the loopback of a playback
device); the graph opens it like any other shared source and the chain runner
hands the reference block to the effect before `process()`. The echo
canceller uses this.

Voice cleanup:

* **Noise Suppression (RNNoise)**: RNNoise 0.2 (Valin 2018: 22-band gains
  from a GRU network plus a pitch comb filter, 10 ms frames at 48 kHz). One
  network state per channel per strip. Frame adapter without extra buffering
  when the engine block is a multiple of 480 samples (fixed 20 ms latency =
  RNNoise's own delay); other rates are resampled to 48 kHz and back. The
  attenuation limit (strength) mixes back the time-aligned input; the VAD
  probability drives an optional gate. x86 builds select SSE4.1/AVX2 kernels
  at runtime; the transform is Echo's own (see section 12).
  Between words, typing & click removal and the gate keep the sound for a moment
  after the voice, and a jump of 10 dB or more ends that at once: a key. The "d" of
  "good" is such a jump, too, a burst after a short silence. It counts as the word's
  own when it comes within 160 ms of the voice and is no louder than the word (of
  people's, 95 of 100 come within 170 ms, half of them within 70).
* **Echo Cancellation (AEC)**: multidelay block frequency-domain adaptive
  filter (256-sample blocks, partitions up to the echo tail), per-bin
  normalised step, double-talk detection (adaptation slowed when the error
  exceeds the predicted echo), divergence reset, and a spectral residual-echo
  suppressor. 16 ms latency.
* **Defaults**: noise suppression is inserted first on microphone strips
  (`MixerController::addDefaultNoiseSuppression`; session option
  `autoNoiseSuppression`); `applyPresetChain` keeps an existing echo
  canceller/noise suppressor in front of a preset that has none; sessions
  older than config version 2 get it once on load (`migrateSession`).

Voice-specific processing:

* **Pitch & Formant Shifter**, two methods. *Voice* (`dsp/VoiceShifter`; the
  default) is made for one person speaking or singing. It follows the voice
  from one pulse of the vocal folds to the next and puts the new one together
  from pieces two periods long, set down at the new pitch's distance
  (TD-PSOLA); reading a piece faster or slower moves its formants. What
  repeats from period to period is told apart from what doesn't: the breath of
  a piece comes from a random one of the last few periods, so a raised pitch,
  which uses periods more than once, doesn't turn breath into a buzz. Sounds
  without a pitch stay where they are, to the sample. Their formants are moved
  by a filter made afresh from every 10 ms of them (the smoothed spectrum
  against the same one stretched, minimum phase, so nothing sounds early):
  played faster in overlapping pieces, the burst of a "p" or a "t" would come
  out two or three times and blur into another letter. Where a word begins or
  ends, a piece can be due too late to fade in whole, or need more of the sound
  than has come in: its side is then shorter, never cut. 21 ms late, half of the
  phase vocoder's 43, and without its smearing (TESTING.md, section 6).
  *Fastest / Balanced / Smoothest* suit any sound (music, several voices):
  a phase vocoder (75 % overlap) with peak-region shifting and identity phase
  locking, spectral envelope by liftered cepstrum for the formants, window
  512/1024/2048 at 48 kHz. Echo picks Voice on microphones and Balanced
  elsewhere when the effect is added.
* **Girl Voice**: the realistic one (`ai/GirlVoiceEffect`) is in section 13, the
  quick one (`dsp/effects/GirlVoice.cpp`) in section 14.
* **Low-latency shifter / harmonizer / doubler / octaver**: two-tap granular
  shifter with WSOLA-style correlation alignment at grain restarts.
* **Pitch correction**: YIN detection on a decimated signal with full-rate
  refinement, as a tracker: the last period is the detector's prior (the dip
  nearest it wins unless another is clearly deeper; a dip at two to four times
  a strong shorter one counts as that one's multiple, so a strong second
  harmonic can't drop the pitch an octave and a real leap is still followed),
  and up to two missed frames inside a note keep the last pitch. The sung
  pitch is split into its centre (two one-pole stages: quick at a note's
  start, then 90 ms each, below vibrato rates) and the movement around it.
  The note is the nearest of the key's scale to the centre, held unless the
  centre is 0.6 semitone from it (vibrato can't flip it); a move of more
  than 0.7 semitone for 16 ms makes the centre quick again (legato notes).
  Retune speed pulls the centre onto the note (humanize slows it on held
  notes); the movement around it passes as sung at a note's start and is
  scaled by Natural vibrato once held (retune under 12 ms flattens it).
  TD-PSOLA resynthesis: analysis marks one period apart, each where a period
  around it best matches the period around the last mark, to a fraction of a
  sample (parabolic peak of the correlation); grains of two periods read with
  cubic interpolation, re-spaced at period/ratio, normalised by the actual
  sum of their windows (formants preserved, or resampled grains when
  preservation is off).

## 10. AI voice pipeline

```
audio thread:  mono mix -> SPSC input ring ----------------------------+
               output <- crossfade(dry delayed by L, wet from output ring)
worker thread: input ring -> resample to model rate -> [context | chunk]
               -> ONNX Runtime -> crossfaded chunk -> resample -> output ring
```

The audio thread never waits: the wet signal is read at a delay `L`; if the
worker is late the effect plays the equally delayed dry signal and counts the
samples. Loading, inference errors and unloading are handled on the worker;
the audio thread only sees an atomic "active" flag and a lock-free reset
handshake.

* **The worker sleeps on an event** that the audio thread sets when a piece is
  complete, instead of looking for work every few milliseconds.
* **Nobody speaks, nothing runs.** Pieces without sound (after the last word
  has rung out) become silence without a run, so the graphics card is idle in
  pauses.
* **The delay adjusts itself.** `L` starts at piece + lookahead + a cautious
  allowance for a run. While someone speaks, the effect keeps track of the
  least audio that was still ready; in quiet moments it moves `L` to what was
  really needed plus a reserve, by leaving out or adding silence. When runs
  get slower (a game needs the card), it grows again. A second piece that comes
  too late within a second can't wait for a quiet moment: the voice stops once,
  until enough is ready for the new `L`, instead of having a hole in every
  piece.
* **Pieces adjust, too.** Most of a run is the same work for 40 ms of sound as
  for 240, so on a fast card the voice network is built for 240 ms whatever the
  Quality step (a run takes 3 to 10 % longer for it). When runs take more than 60 % of
  a piece on average, or two in a row longer than a piece, the pieces get longer
  while the voice runs (80, 120, 160, 240 ms), and shorter again once a run would
  fit into 45 % of the shorter one (`livePieceMs`); then `L` is found afresh.
* **Slow or only busy?** A slow card gets longer pieces and less context for as
  long as the voice is loaded, so Echo has to tell it from one that a game keeps
  busy: a slow card takes the same time for every run. The runs it times have
  pauses of different lengths between them. Back to back they fell into step with
  a game's pictures, all took equally long, and one load in six took a fast card
  for a slow one.
* **Networks in half precision.** On graphics cards with native 16-bit
  arithmetic, both networks run in FP16 (only the pitch's sine source stays in
  32 bits). They are built and loaded at the same time, with the weights
  copied once, straight from the file into the model.
* **Pieces that fit together.** RVC's vocoder makes a voice out of a sine wave at
  the speaker's pitch and some noise. Every run starts the sine where the last
  one had it at the same moment (its `phase` input) and gives every moment the
  noise it had before, so two pieces agree where they meet and 20 ms of blending
  are enough (`RvcVoice::setAdvance`). The time that saves goes into the
  look-ahead: how a sound goes on tells the networks what it is.

See `AI_VOICE.md` for sizes, times and sound quality.

## 11. Persistence and recovery

* `%APPDATA%\Echo\session.json` — the whole mixer (strips, buses, routing,
  effects with parameters, engine and UI settings). Autosaved every 3 s when
  changed; atomic replace with a `.bak` fallback used if the main file is
  corrupt.
* `%APPDATA%\Echo\presets\*.echopreset`, `%APPDATA%\Echo\models\*\`, `layout.ini`.
* `%LOCALAPPDATA%\Echo\logs\echo.log` (rotated), `crashes\*.dmp` (minidumps,
  never uploaded), and a `running.marker`; if Echo did not exit cleanly, the
  next start offers **safe mode** (effects bypassed, audio not auto-started).

## 12. CPU cost and start-up

* **Fast kernels.** The loops that run for every sample (mixing, meters,
  resampling, windows, FFT) use SSE through `core/Simd.h` and `dsp/VecMath.h`;
  the FFT, the resampler, the pitch code and the AI voice's index search also
  have AVX2 + FMA versions, chosen when Echo runs (`cpuHasAvx2()`), so one
  build suits every 64-bit PC. `pretendBasicCpu()` lets the tests check both
  against each other. Loops are written without a modulo in them, and effects
  that have nothing to do (constant gain, a limiter below its ceiling) take a
  short path. `dsp/Fft.h` is a Stockham FFT for sizes with the factors 2, 3, 4
  and 5; RNNoise uses it too (`rnnoise_set_transform`).
* **Compiler flags.** Echo and RNNoise are built with
  `-fassociative-math -fno-signed-zeros -fno-trapping-math`: sums may be
  reordered, so the compiler can vectorise them. NaN and infinity still behave
  (the chain runner's fault checks need them). Where the order of a sum
  matters, `__arithmetic_fence` keeps it.
* **Drawing.** The window is drawn at up to 60 frames a second in front, 30
  behind other windows, and 4 when other windows cover it completely
  (`app/WindowCover.h`), which is most of the time while playing.
* **Start-up.** The graphics device takes the longest (0.2–0.3 s), so it is
  made on a thread of its own while the window, the settings and the audio
  engine start: sound runs before the first picture is there.

## 13. The realistic Girl Voice

A neural network says what the microphone hears again, about 0.4 s later, in the
voice of a woman who doesn't exist. It is Chatterbox's voice converter (Resemble
AI, MIT license), which was made for finished recordings; here it runs live.

```
audio thread:  mono mix -> SPSC ring ---------------------------------------------+
               output <- finished pieces, or the quick voice (section 14) as late
voice thread:  ring -> is anybody speaking? -> 16 kHz -> pieces of 160 ms
               -> tokenizer: what is said and how, 25 tokens a second
               -> encoder: an outline of the sound
               -> flow: noise becomes the woman's mel spectrogram, in 3 steps
               -> vocoder: 24 kHz -> as loud as the speaker -> device's rate -> ring
```

`ai/ChatterboxModel` builds the networks as ONNX graphs from the published
weights, `ai/ChatterboxVoice` runs them on pieces of speech, and
`ai/GirlVoiceEffect` is the effect around them.

* **What the networks see.** The tokenizer hears the speaker's last 4 s. Encoder
  and flow see an example of the woman (4.6 s) and 0.68 s of what is said now: the
  end of what was made before, the piece, and the 200 ms after it. Without those
  200 ms the voice sounds clearly worse; what is made of them is thrown away and
  made again with the next piece.
* **The example is worked out only once.** Nearly nine tenths of what the flow sees is
  the example, the same for every piece. What later moments need to know of it (the
  keys and values of all 56 attention layers and what 31 convolutions look back on,
  for each of the three steps) is calculated when the voice is loaded and stays on
  the graphics card. A piece then works through its own 34 frames instead of 264.
  In the network as published the example also looks at what is said after it; here
  it can't. That costs next to nothing (TESTING.md, section 6).
* **Fewer, freer steps.** 3 steps of the flow instead of 10 (5 or 8 sound no better),
  and guidance of 0.4 instead of 0.7 (how strictly the flow keeps to what it is told;
  that needs every step twice, both at once).
* **One job for the card.** From the tokenizer to the vocoder a piece is one graph
  (`buildWhole`): one job instead of six, and nothing comes back in between. What of
  it is new and what was made before is said with ones and zeros beside the data, so
  the same graph serves pieces of any length. The networks are only built one by one
  to prepare a voice: what is worked out with them once goes into the big one and
  stays there.
* **Weights are stored once**, though the flow uses them at every step, and are read,
  turned and halved by several threads, straight into the model in memory
  (`OnnxGraph::constantLater`). No model file is written.
* **What DirectML refuses.** A graph fails to load with "The parameter is incorrect"
  when a `Slice` lies between two calculations and what it cuts out is one contiguous
  part that starts at a multiple of 16 bytes. `Gather` instead, or cutting last, is
  fine. Whether it happens depends on the lengths, so the tests also build unlucky ones.
* **Pieces that fit together.** The noise a piece is made from belongs to its moment:
  when that comes into view again, it gets the same noise. The frames before the
  piece are given as already known. The vocoder still starts anywhere in a period of
  the voice, so a piece is moved by up to 2 ms to line up with the end of the last
  one. 10 ms of blending are enough then.
* **Highs.** The mel ends at 8 kHz. What is above, up to 12 kHz, the vocoder adds by
  itself, and whether it does depends on the mel's last band (7.4 to 8 kHz): where that is
  as strong as in a recording that goes on above 8 kHz (1 to 3 dB softer than the band
  before it), it adds natural highs; where it dips by 12 dB, as in one that ends there, it
  adds next to nothing. The women's examples descend from recordings that end at 8 kHz, so
  five of the six have this one band lifted by 6 dB, and what the flow makes follows them:
  13 dB more above 8 kHz, and the same balance below (TESTING.md, section 6). Ella had her
  highs without. A test keeps watch over the file.
* **Silence where nobody speaks.** A recording is never quite silent, and the voice copies
  that from its example: a hiss between the words and for a moment after them. Behind noise
  removal, where all else is silent, that is heard. So the pauses of the six examples were
  made 25 dB quieter, whole moments at a time. (Taking the noise out of all of the example
  silenced the voice better, but it thinned out the soft sounds of speech, too, and the
  voice with them: a speech recogniser got 6 of 100 words more wrong. A judge of naturalness
  noticed nothing.) The rest is done live: where what was heard is hardly louder than the
  room at its quietest in the last 4 s, `LoudnessMatch` turns what the voice makes softly
  down, by up to 24 dB. It opens in time, as it knows what was heard 0.2 s ahead.
* **Everyone equally loud.** The networks know speech as it is in recordings, at about
  −26 dBFS, and a faint noise is put under all they hear, as they don't know total silence.
  A soft microphone is turned up for them (`LoudnessMatch::toKnown`); as it was, that noise
  wasn't faint beside it, and the voice hissed more and left out more.
* **Nobody speaks, nobody is heard.** The network makes a woman's breath of a fan and
  a word of a click. RNNoise's speech detector (`dsp/SpeechDetector`) decides:
  a short pause between words doesn't stop anything, but once nobody has spoken for
  half a second the voice is silent and the graphics card rests.
* **As loud as the speaker.** The network speaks at one loudness, whatever it hears.
  `LoudnessMatch` learns how loud both usually are and evens that out; what is much
  softer or louder than usual, a whisper or a shout, comes out that way. The very soft it
  makes softer still: the last syllable of a sentence, the burst of a "d". Where that is
  more than 6 dB, it is lifted, by up to 12 dB, hundredth of a second by hundredth. That is
  for quiet rooms, or behind noise removal; from 45 to 35 dB below the voice, the room's
  noise fades it out, as there the soft is noise, mostly, which the voice rightly leaves
  out. (A piece ends in the middle of things, so the network's preview of the next one is
  used to know what follows.)
* **The first word.** Loud is certain, soft isn't: a breath before the first word is easily
  taken for a very soft speaker, and then that word would be turned up as if it were as
  soft. So a soft speaker is believed little by little, within 0.3 s of speech; when
  somebody is suddenly 8 dB louder, what the voice made of the time before is forgotten;
  and whatever was learned, the voice is never more than 10 dB louder than what was heard.
* **Never the own voice.** Wherever the realistic voice isn't there (no download
  yet, still loading, a piece late) the quick one is heard, just as late as the
  other would be. (Where pieces keep coming late, it is a short silence, once;
  see section 10.)
* **A graphics chip that dozes off.** Those built into processors fall asleep half a
  second into a pause, and then the next piece waits, for up to half a second. A chip
  that is slow, or seen doing that, makes the last piece again, for nothing, during the
  first 10 s of a pause. One that is only slow because of a game doesn't, and one that
  was awake after a longer pause all the same needn't any more.
* **A busy graphics card.** Windows favours the program whose window is in front. While
  that is a game that would use all of the card, about a seventh of its time is left to
  all other programs together, so a piece that takes 19 ms alone needs 140; with a third
  program in front it needs 210 to 300, with Echo in front 48. How long pieces take is measured before the voice
  starts: a few of them if they all take about the same, otherwise the average of
  twelve (beside a game one can take four times as long as the next). When a piece takes
  most of its own length, pieces get longer (240, then 320 ms, for hardly more work),
  and the delay follows. If that isn't enough, the quick voice takes over and the
  realistic one is tried again after 5 s, then 10, 20, 40, 60 s. A second queue of work
  doesn't get more, it shares what there is. Windows can also give a program or a queue
  priority on the graphics card, but only the highest class helped, and that one is
  reported to freeze or crash NVIDIA's driver
  ([Sunshine](https://github.com/LizardByte/Sunshine/blob/master/src/platform/windows/display_base.cpp)
  avoids it for that reason), so Echo doesn't ask for it.
* **When the card stops answering** (a driver update, a hang, no memory left) the voice
  starts anew, while it loads as well as while it runs: three tries, 1 and 2 s apart,
  with everything on the card let go in between, because Windows gives a program no new
  access to a card while it holds on to the lost one. Then it says what is wrong and
  waits for Try again.
* **Coming and going.** Loading takes about 5 s, another woman 2 s. A voice that is
  taken out stays loaded for a minute, and its thread is never waited for. Only when
  Echo closes: then it waits for such threads before `main` returns
  (`GirlVoiceThreads`). Later would be too late: while the C runtime runs the exit
  handlers it holds a lock that ONNX Runtime needs to start, and each would wait for
  the other.
* **Nothing broken stays.** Every piece builds on the last, so a number that isn't one
  (from the input or the card) is replaced before it goes on.
* **The women** (`voices/girl-voices.safetensors`) are blends of three to five
  people each; AI_VOICE.md says how they were made.

The tests build the same graphs from a tiny model (`tools/make_chatterbox_test_data.py`)
whose results come from the published program.

## 14. The quick Girl Voice

`dsp/effects/GirlVoice.cpp` turns whoever speaks into one and the same young
woman, on the processor, 21 ms late, with no trained model. It is what Girl Voice
sounds like with the style Quick, and wherever the realistic one can't be heard. A pitch shifter
moves every voice by the same step, so a deep voice stays deep and a high one
goes too high. This effect first learns the speaker, then moves each of the
things that tell women's voices from men's to where a young woman has them.

```
voice -> VoiceColour: what the microphone adds or lacks, evened out
      -> VoiceTraits: middle and spread of the pitch, vocal tract length
      -> VoiceShifter: pitch along a map, formants, evenness, the breathy top
      -> first harmonic -> high-pass -> as loud as the speaker
```

| What | From the speaker's | To | Why |
|---|---|---|---|
| Middle of the pitch | learned | 212 Hz | Women speak at 199 Hz on average (SD 28), girls of 15 to 18 at 219-235 Hz, men at 115 Hz (SD 21) [1]; women of 20 to 30 at 225 Hz in another study [2]. The pitch is what listeners go by most [3, 4]. |
| How far it goes up and down | learned | 3 semitones either side for two thirds of the speech | Men and women hardly differ [3]. The far ends are drawn in softly. |
| Vocal tract | learned, 13-20 cm | 14.4 cm | Women have 14-14.5 cm, men 17-18 cm [3]. Pitch and formants together convince about as much as changing everything [4]. |
| First harmonic over the second | measured | aims at 3.5 dB, 2-3 dB come out | Women's is about 6 dB stronger than men's [5]; over a whole sentence 36 women had 2.7 dB (SD 3.9) [6]. Aiming at 5.6 dB cost women 1 % more of the words. |
| Roughness below 2 kHz | - | evened out | Every period turns into the next gradually, so what is uneven about a deep or creaky voice doesn't come out an octave higher as a rasp. |
| The top, from 2 kHz up | - | left uneven, with the breath in it | Breath noise in place of the upper harmonics is the most important cue for a breathy, female voice; a strong first harmonic without it sounds nasal [5]. Where harmonics give way to breath: 4.0 kHz in one woman's normal voice, 2.5 kHz when she speaks softly, 4.6 kHz when loudly [7]; here about 4 kHz. |
| Level of the top, from 5 kHz up | measured | up to 6 dB softer in sounds with a pitch | Moving a man's formants up also moves how slowly his voice falls off. Women's voices are softer still up there, but then a "d" after a vowel is taken for a "t". |
| From one period to the next | - | 0.3 % longer or shorter, 1.8 % louder or softer, at random | Women of 20 to 30 have 0.26-0.31 % and 2.0-2.7 % [2]. Without it the pitch map gives half of that, and an even voice sounds like a machine. |

The words, their timing and their melody stay the speaker's. Sounds without a
pitch ("s", "sh", "t") move up with the formants: women's lie 19 % higher than
men's in the test recordings (TESTING.md, section 6), and moving them less or
further than the vowels both cost words.

* **The microphone.** A headset that rings at 3 to 4 kHz passes for a small,
  sharp voice, a dull or boomy microphone for a big one. Averaged over some
  seconds of sounds with a pitch, voices have much the same balance between 220 Hz
  and 7 kHz, women's and men's. `VoiceColour` measures eight bands against that
  average and takes out what differs by more than 3 dB (people differ by about
  that much, and it is theirs), with gentle filters at the input: at most 15 dB
  down, 6 dB up, 10 dB at the bottom. Bands that hold nothing are left alone.
  The average comes from 40 people reading (LibriSpeech), 200 trained voices and
  Windows' own; those eight numbers are all that is taken from them.
* **Finding the pitch.** The pitch detector listens to a duller copy (6 dB per
  octave from 800 Hz), so it hears a voice under the hiss of a "z" and from thin
  microphones. It knows the middle of the speaker's pitch: what is more than half
  an octave away has to fit better to be chosen, which keeps the start of a word
  from being taken an octave too high, and an "s" with a whistle in it isn't
  taken for a voice.
* **Learning.** `VoiceTraits` keeps histograms of the pitch and of three
  formants (F2-F4: linear prediction on 50 ms frames, one every 10.5 ms, the
  roots of the predictor by Durand-Kerner) with half-lives of 45 and 90 s of
  speech. The first values are used after about 2 s of speech; what was learned
  is saved with the settings (the effect's `state`), so the next start begins
  with it. "Learn my voice again" forgets it.
* **Breath.** The top of each new period comes whole from one of the last four,
  picked at random, so a raised pitch repeats no breath (repeated, it buzzes).
  Breath itself is what is left of a period when the one before it, scaled and
  moved to fit best (least squares), is taken away; that way a change from one
  sound to the next isn't mistaken for breath. The slider brings more of it or
  less, and the top stays as loud.
* **The first harmonic** is raised by a wide filter that follows the new pitch;
  how much is worked out from the first two harmonics as they come out.
* **Values and sliders.** Pitch, Expression, Tone and Breath move the middle of
  the pitch, how far it goes, the vocal tract and the breath in the top.
* **Checked with** 40 people reading aloud, also through odd microphones, in noise
  and in echoing rooms, and with Windows' own voices (TESTING.md, section 6).

[1] Leung et al. 2022 and Maturo et al. 2012, both as listed in the University of
Sydney voice lab's [reference sheet](https://www.sydney.edu.au/content/dam/corporate/documents/faculty-of-medicine-and-health/research/research-centres/sydney-voice-lab/acoustic-analysis-normative-data-reference-sheet-20250416_v4.0-sydney-voice-lab.pdf.coredownload.pdf).
[2] Bonzi et al. 2014, [Papers in Physics 6](https://arxiv.org/abs/1508.06226): held vowels of 72 students.
[3] Groll et al. 2022, [Journal of Speech, Language, and Hearing Research 65](https://sites.bu.edu/stepplab/files/2022/09/2022_JSLHR-21-00482.pdf),
with the studies it goes through.
[4] Skuk & Schweinberger 2014, [the same journal, 57](https://pubs.asha.org/doi/10.1044/1092-4388(2013/12-0314)) (abstract).
[5] Klatt & Klatt 1990, [Journal of the Acoustical Society of America 87](https://www.fon.hum.uva.nl/david/ma_ssp/doc/Klatt-1990-JAS000820.pdf): ten women, six men.
[6] Toles & Murton 2025, as given in [Acoustic Measures of Voice Quality](https://voicemeasures.org/spectral-tilt.html), chapter 14.
[7] Drugman, Dutoit & Bozkurt, [Excitation-based Voice Quality Analysis and Modification](https://arxiv.org/abs/2001.00582): one woman, 50 minutes in each manner.

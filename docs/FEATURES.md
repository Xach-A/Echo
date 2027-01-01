# Feature status

Legend

* **Tested** — implemented and covered by automated tests (`echo_tests`).
* **HW-verified** — exercised on real hardware on the development machine
  (Windows 11 build 26200, Realtek HD audio, Blue Snowball USB mic) with
  `echo_hwtest` or by running the app.
* **Implemented** — implemented and running in the app, not covered by an
  automated or hardware check.
* **Partial** — works with the stated limitation.
* **Blocked** — needs an external component that was not available for testing.
* **Planned** — not implemented.

## Audio engine

| Feature | Status | Notes |
|---|---|---|
| Real-time graph: sources → strips → buses → outputs | Tested, HW-verified | Lock-free snapshots; changes apply without restarting. |
| Physical microphone capture (WASAPI shared) | HW-verified | Blue Snowball: 0 dropouts in a 60 s soak. |
| Physical playback | HW-verified | Realtek headphones; confirmed via loopback. |
| Exclusive mode, IAudioClient3 low-latency shared mode | Implemented | Falls back to shared mode automatically (the Mixer says so). Virtual mics use exclusive mode by default so that apps recording other apps' sound (Discord's screen share, OBS) can't pick up the voice from Echo: process loopback captured a shared-mode tone from Echo's test tool, and nothing of the same tone in exclusive mode (measured on a monitor's audio output). On VB-CABLE: exclusive mode hides the voice from process loopback and plays without dropouts (measured). Low-latency shared mode: not hardware-tested. |
| Sample rates 44.1/48/88.2/96 kHz, any device rate | Tested | Windowed-sinc SRC; 44.1↔48 kHz verified within 2 cents, 6-channel output. |
| Block sizes 64–2048 | Tested | Output identical across block sizes (37 vs 480 samples). |
| Mono/stereo strips, channel selection, multi-channel devices, downmix | Tested | 4-channel input pair selection; 6-channel output mapping. |
| Clock-drift compensation | Tested, HW-verified | 200 ppm simulated for 60 s with no underruns; real devices track within ±400 ppm. |
| Even blocks that follow the master output device's clock; the last known pace without one | Tested (simulated time), HW-verified | Every buffer holds only what its device takes or brings at once and a small reserve: microphone → exclusive-mode output 43 ms instead of 0.1.5's 55 ms (measured on real devices with 256-sample blocks while the PC was kept busy). |
| Short gaps covered: the sound is continued until audio is back (inputs and outputs, also packets Windows lost) | Tested, HW-verified | Two recordings of computer voices with holes of 3–20 ms: the spectrum around a hole is 5–10 dB closer to the original than with silence, without the click. |
| Hot-plug, device loss, reconnection, rename/ID changes | Tested | With fake devices; real unplug not physically tested. |
| Sleep/resume | Implemented | Audio restarted 2 s after resume; not tested. |
| Shared input streams (one stream feeds many strips) | Tested | |
| Mute, solo, fader, trim, polarity, pan (constant power) / balance | Tested | Smoothed, click-free. |
| Pre/post-fader sends with per-send gain | Tested | |
| Bus effects, bus fader/mute/mono, safety limiter per bus | Tested | Limiter verified never to exceed its ceiling. |
| Feedback-loop detection and blocking | Tested | Loopback and cable loops; warnings in UI. |
| NaN/instability guard, auto-bypass of faulty effects | Tested | |
| Meters (peak, RMS, hold, clip latch) | HW-verified | Real signal metering seen in the UI. |
| CPU load, underrun/overrun/drift statistics, latency estimates | HW-verified | Diagnostics view. |
| Measured round-trip latency | HW-verified | Output→Windows loopback 150 ms (Echo's share ≈ 63 ms); output→process loopback 118 ms. |
| ASIO | Planned | ASIO SDK license prevents redistribution; use the device's WASAPI driver. |

## Routing

| Feature | Status |
|---|---|
| Routing matrix (any input → any bus, per-send gain, pre/post) | Tested |
| Mixer-strip bus buttons + signal-flow diagram with live levels | Implemented |
| Mic → virtual mic; mic → headphones; both at once | Tested (fake devices), HW-verified: with VB-CABLE a program that listens to the cable gets the microphone 81–90 ms after it was recorded (0.1.5: 95–104 ms), without a hole in three minutes |
| App audio → headphones only / → virtual output; several apps → one bus | Tested |
| Voice + music → virtual mic; independent mixes per endpoint | Tested |
| Routing scene presets (4) | Tested |

## Virtual devices

| Feature | Status | Notes |
|---|---|---|
| Detection of loopback-cable drivers and pairing of their two sides | HW-verified | VB-CABLE: `CABLE Input` paired with `CABLE Output`, the extra `CABLE In 16ch` endpoint kept as a secondary route; app-bound devices (Voicemeeter, Voicemod, NVIDIA Broadcast) correctly not treated as cables. |
| Cable installed separately is picked up automatically | Tested + HW-verified | An unassigned virtual bus gets the cable on startup, device change or Rescan, with a notification; buses the user set are never changed. |
| Install VB-CABLE on click: VB-Audio's official pack downloaded (1.3 MB, size and SHA-256 pinned), unpacked with Windows' tar, VB-Audio's own installer opened as administrator (Windows asks; the user clicks Install Driver) | Download, checksum and unpack HW-verified (`echo_hwtest vbcable-download`: 1.4 s; a second click reuses the checked pack); unpacking tested; the installer itself was not run here (VB-CABLE was already installed) | Never silent; the pack isn't bundled; the vb-audio.com link and VB-Audio's donationware note are shown next to the button. |
| Loopback test (tone into playback side, detect on recording side) | HW-verified | Both VB-CABLE playback endpoints: −20.0 dBFS received. |
| Virtual microphone usable by Discord/OBS/games | HW-verified up to the app | Echo's engine → `CABLE Input` → `CABLE Output` recorded by a separate stream: exact level, 0 Echo underruns, ~150 ms. Selecting it inside Discord/OBS was not automated. Rare ~10 ms gaps come from the cable driver (also without Echo). |
| Virtual speaker (cable recording side as an input) | HW-verified | In the `virtualmic` test the recording side is an Echo input strip reading `CABLE Output` (0 underruns after start-up). Playing a third-party app into the cable was not separately tested. |
| Multiple named virtual endpoints | Implemented | One per installed cable; Echo allows 16 buses. |
| Echo's own signed driver | Planned | Requires WDK + EV certificate + Microsoft attestation; see `VIRTUAL_DEVICES.md`. |

## Per-application audio

| Feature | Status | Notes |
|---|---|---|
| App session browser (name, icon, device, level, volume, mute) | HW-verified | Chrome, NVIDIA Broadcast, Realtek console shown with icons. |
| Per-app capture (process loopback) | HW-verified | Own-process tone captured at -39 dBFS. |
| "All system audio except Echo" (feedback-safe) | HW-verified | Echo's own tone absent (-120 dBFS) while other audio is captured. |
| Re-attach to an app by name after restart | Tested | |
| Per-app output device selection | HW-verified (API round trip) | Experimental, undocumented Windows interface; set/read-back/reset verified. Effect on a third-party app's playback not automatically verified. |
| Capture is post app-volume/mute | HW-verified | Documented limitation. |

## Effects (all process audio; all fuzz-tested for NaN/Inf/instability)

| Effect | Status |
|---|---|
| Gain/trim, stereo width/balance/mono/swap | Tested |
| 6-band parametric EQ, HP/LP filters 12–48 dB/oct | Tested (measured responses) |
| Compressor (soft knee, peak/RMS, sidechain HPF, parallel mix), limiter (look-ahead), gate, expander, de-esser (LR4 split band), AGC | Tested |
| Noise suppression (RNNoise neural network) with strength, wet/dry mix, typing & click removal and a voice gate | Tested + HW-verified (see "Noise suppression and echo cancellation" below) |
| Echo cancellation (adaptive filter, reference = any playback device) | Tested (simulated room echo); not yet verified with real speakers |
| Spectral noise reduction (classic Wiener filter) | Tested (≥12 dB stationary-noise reduction, tone preserved) |
| Reverb (FDN), delay (ping-pong, filtered repeats) | Tested |
| Chorus, flanger, phaser, ring modulator | Fuzz-tested; ring mod sidebands measured |
| Distortion (4× oversampled, 5 curves), bit-crusher/downsampler | Tested |
| Telephone / AM radio / walkie-talkie / megaphone / PA / gramophone | Tested (band-limiting measured) |
| Robot (spectral, adjustable pitch) / whisper | Tested |
| "Pain" voice: blown-out microphone modelled on reference recordings, clipping at full scale (gate, fast compressor, pre-emphasis, tube + two hard-clipping stages, de-emphasis, optional bit-crush; no low-pass, peaks just under 0 dBFS), with Intensity (loudness-compensated) and Bit-crush on the Voices screen | Tested (about −5 LUFS from a −20 dBFS voice, crest 2–3 dB vs 8–11 dB for the radio-style voices, half-octave balance within ~3 dB per band of the reference, words kept, room noise kept down at any intensity, click-free switching) + HW-verified (real time through VB-CABLE) |
| Effect chains: add/remove/reorder (drag & drop)/bypass with crossfade, per-chain A/B | Tested (engine) / Implemented (UI) |

## Noise suppression and echo cancellation

| Feature | Status |
|---|---|
| Neural background-noise removal (RNNoise 0.2, runs locally on the CPU, no network/GPU) | Tested: hiss −75 dB, computer fan −80 dB, air conditioning −80 dB, room tone −75 dB; speech + fan + typing: noise between words −32 dB, speech level −0.5 dB, +8.3 dB spectral SNR |
| Typing & click removal (on by default): RNNoise takes some keystrokes for the start of a word; Echo only counts voice that lasts 50 ms or more and doesn't die away like a keystroke, holding the sound back 20 ms to know before a word comes out. The last sound of a word stays: the burst of a "d" or "t" comes as suddenly as a key, but right behind the word and no louder than it | Tested on real keyboard and mouse recordings (BigSoundBank, CC0) at −12 dBFS peaks: quick typing −76 dB, slow heavy typing −56 dB, mouse clicks −72 dB (RNNoise alone: −56 / −16 / −33 dB); typing under speech: 36–43 dB less between words, 64–74 dB below the voice, words within 0.1 dB; 27 word starts after a pause all come through (first 80 ms within 1 dB), one quiet "t" burst 50 ms before its vowel is turned down; of the last consonants of phrases (40 people reading aloud) 7 % are lost, 15 % in 0.1.5. Noise removal's delay went from 20 to 40 ms |
| Voice gate: near silence (−60 dB) while you're not talking, opened by the same voice check (keystrokes no longer open it) | Tested: typing −76…−104 dB, mouse −85 dB; 27 word starts, first 80 ms within 0.7 dB (two quiet starts softened by up to 5 dB in their first 30 ms); gates saved at the old −30 dB default move to −60 dB once |
| Natural speech kept, no clipping | Tested: clean speech correlation 0.97, level −0.1 dB; −0.4 dBFS speech peaks stay below full scale |
| Strength (attenuation limit), wet/dry mix, on/off, hold-to-compare | Tested (strength 0 / mix 0 are bit-transparent apart from the fixed delay) / Implemented (UI) |
| Voice activity detection + configurable gate (threshold, hold, depth) | Tested: noise-only passages gated a further 30 dB, speech untouched |
| Latency and CPU | Measured: 40 ms at 48 kHz with 10 ms blocks (20 ms of it is the look-ahead of typing & click removal; reported latency matches the measured delay exactly, also at 44.1 kHz with resampling, 54 ms); 0.55 % of one core offline, 1.0–1.4 % live |
| On by default for microphones | Tested: default session, new microphone inputs and the setup wizard add it (not to virtual-cable outputs, apps or test tones); older saved sessions get it once; removing it is remembered; "Turn on for new microphones" option |
| Combines with voice effects | Tested: applying a voice-changer preset keeps the input's noise suppressor (and echo canceller) at the front with its settings; voice-processing presets carry their own (never duplicated) |
| Independent per microphone | Tested (each input/channel has its own network state) |
| Real microphone | HW-verified (Blue Snowball, quiet room with background voices): room noise −56 → −68 dBFS, 1–1.4 % CPU |
| Echo cancellation (speakers instead of headphones) | Tested with simulated room echo (35 ms delay + 120 ms tail): −42 dB after convergence standalone, −45 dB through the whole engine with the playback loopback as reference; double talk keeps the near-end voice (correlation 0.92, level −0.8 dB); transparent without a reference. Not yet verified with real speakers and room acoustics. |
| Reference device selection, status (reference connected, echo reduction, double talk) | Implemented (Voices > Noise & echo, effects editor) |

Default chain order on a microphone: echo cancellation → noise suppression →
gate/EQ/compression → voice transformation. Effects can be reordered freely.

## Voice changing

| Feature | Status |
|---|---|
| **Girl Voice, realistic**: whoever speaks is heard as a young woman, live, by a neural network on the graphics card (Chatterbox's voice converter, Resemble AI, MIT; 1 GB, downloaded on a click, size and SHA-256 checked, a download that broke off goes on). Six voices to pick from: Mia, Chloe, Ella, Ruby, Nora and Lena, none of whom exist. As loud as the speaker, silent when nobody speaks. The quick voice is heard until it is ready and while the card is busy with something else, never the speaker's own | Tested: Echo's networks give what the published program gives (docs/TESTING.md section 1). Measured with 40 people reading aloud (section 6): judged as natural as their recordings by a network trained on people's ratings (4.34 of 5, recordings 4.12, quick 3.32, 0.1.5's Feminine-style 1.46); the 20 men come out at 192 Hz with a vocal tract of 15.5 cm (real women: 193 Hz, 15.2 cm) and all pass for women; its highs up to 12 kHz are as strong as in full-range recordings; a speech recogniser gets 28.2 % of the words wrong (as recorded 31.0 %, 0.1.5 37.1 %). One listener so far, blind: 7 of 10 clips of men, changed live, passed for real recordings of women, and 6 of 10 real ones. HW-verified on an RTX 5070 Ti Laptop GPU: heard after 0.42–0.46 s, 0 pieces of 23,913 missed, card busy 10–12 % while speaking and 0 % in pauses, 1 GB of its memory; and on the graphics built into an Intel Core Ultra 9 275HX: heard after 0.77 s, 0 pieces of 171 late. Starts anew by itself when the card stops answering. Talked through live by one person, for 24 minutes. Doesn't stay on a sung tune (Echo says so beside Studio Singer and pitch correction). Not tried: AMD's cards, laughing, shouting |
| **Girl Voice, quick**: the same by signal processing on the processor, heard at once. Learns the speaker (pitch, liveliness, vocal tract) and the microphone's colour in about 2 s of speech, remembers them, and moves pitch, formants, first harmonic, roughness and breath to where women have them; Pitch, Expression, Tone, Breath and Learn my voice again on the Voices screen; no trained model, no graphics card | Tested: made-up speakers of 91-228 Hz and 13.9-17.9 cm come out within 4 Hz and 0.2 cm of each other. Measured with 40 people reading aloud (docs/TESTING.md section 6): the 20 men come out at 207 Hz with a vocal tract of 14.7 cm (the 20 women as recorded: 193 Hz, 15.2 cm); a network trained on other readers takes all 20 for women (0.1.5's Feminine-style: 9 of 20), in noise and echoing rooms 17 to 20; a speech recogniser gets 34.8 % of the words wrong (as recorded 31.0 %, 0.1.5 37.1 %). 21 ms, 0.5 % of one core. One listener so far, blind: none of 14 clips passed for a real recording, most because they sounded robotic |
| Pitch shifting ±24 st: *Voice*, period by period, for one person speaking or singing (the default on microphones); *Fastest / Balanced / Smoothest*, a phase vocoder, for any sound | Tested (within 8 cents); Voice is 21 ms late instead of 43 and keeps a voice as clear as it was (harmonics-to-noise 10.6-11.8 dB after moves of 4 to 9 semitones, 11.7 before; through the vocoder 5.2-7.3) |
| Independent formant shift, formant preservation | Tested (spectral peak stays/moves as expected; with Voice the formants move as asked within 0.2 semitones, with the vocoder within 0.7) |
| Low-latency granular shifter, harmonizer, doubler, octaver | Tested |
| Harmonizer "in key": each harmony voice a number of notes of the key's scale away from the sung note (so a third is major or minor as the key wants) | Tested (C major: A4 → C5, G4 → B4, within 15 cents) |
| Studio Singer (Voices > Pitch correction): polished pop/R&B singing. Chain: high-pass → mud/box EQ → autotune (key and scale, quick retune, Humanize) → compression → presence/air EQ → parallel tube saturation (4x oversampled) → de-esser → doubling → harmony (off; in key) → echo (free or in time with a tempo) → plate-style reverb → output gain → limiter. Panel: key, scale, Autotune (Natural … Robotic), Vibrato, reverb, echo, doubling; More settings: strength, Humanize, voice range, tone, compression, saturation, reverb length, echo timing/tempo/repeats, doubling level/width, harmony, output | Tested on synthetic singing (tests/test_singer.cpp): a note sung 30 cents sharp lands within 1 cent; melody notes within 1 cent, 30–50 ms after each change; vibrato kept on held notes (94 %), flattened on Robotic (29 %); consonants and breaths untuned (level ±0.05 dB, 0 note frames); 24 dB quiet-to-loud comes out 11.7 dB apart; noise at −40 dBFS never turned into notes; silence stays digital silence; peaks under −1 dBFS; delay 47 ms. Not yet tried by a person singing into a microphone. `echo_hwtest preset-render "Studio Singer" in.wav out.wav` runs any factory preset on a recording |
| Character presets (deep, chipmunk, robot, monster, alien, radio, telephone, megaphone, echo/cave, cathedral, whisper, girl voice, feminine/masculine/child-style, giant, doubled, harmony, underwater, lo-fi) | Tested (all parameters valid; Deep Voice measured −5 st end to end) |
| Real-time bypass / hold-to-compare | Implemented |
| Mixing voices: pick several voices at once ("Mix voices" on the Voices screen, e.g. Deep Voice + Cave Echo); each can be taken out again without touching the others or their settings; pitch first, echo/reverb last whatever the order of picking; never more than one chain's 24 effects | Tested (order, adding/removing, settings kept, picking vs mixing, no doubled noise suppression, size limit, click-free switching with audio running, saved with the session, old sessions upgraded) |
| Voice hotkeys: any key, mouse button or controller button turns on one voice or several; Toggle (press on / press off), Hold (on while held, like push to talk) or Switch (only these voices / back to your own); none set by default; act on the main microphone | Tested (modes, saving) + the key input is HW-verified (see Application) |

## Pitch correction

| Feature | Status |
|---|---|
| YIN pitch detection (55–1100 Hz), tracked: no octave jumps on a strong second harmonic, real leaps followed, short gaps bridged | Tested (within 5 cents; a 100 Hz voice with its 2nd harmonic 3x its 1st stays at 100 Hz; leaps up and down an octave followed) |
| Key/scale (10 scales), chromatic, strength, retune speed, transition smoothing, humanize, Natural vibrato (0–150 %), added vibrato, A4 reference, voice range | Tested (hard and chromatic correction to within 12 cents; strength 0 leaves pitch; a low note sung 30 cents sharp with vibrato never flips to the next note; retune 0 / 60 / 200 ms reaches the note in 15 / 80 / 275 ms; Natural vibrato 0 / 100 / 150 % leaves 22 % / 99 % / 151 % of a sung vibrato) |
| Quality on synthetic singing (5 voices, measured by tools in the test notes): clean voices 32–36 dB harmonics-to-noise after correction (input 35–36 dB; before 30–34); a low male voice with vibrato on Robotic: 0 % wrong-note frames (before 3.7 %), 2.4 cents residual wobble (before 19.7); speech tracking glitches 0.3 % of frames (before 0.5–0.7 %); about 1.4 % of one CPU core | Measured (no listening test with people yet). `echo_hwtest fx-render autotune in.wav out.wav speed=18 vibrato=100 ...` runs one effect with any settings on a recording |
| Natural / Hard / Custom styles | Tested |
| Formant preservation (PSOLA) or formant-following mode | Implemented |
| Live pitch graph (input vs corrected, scale notes) | Implemented |

## AI voice

| Feature | Status |
|---|---|
| RVC voices: drop a voice's .pth (and .index) into a folder, Use on mic; Pitch, Voice match (index strength), Mix, Quality (Fastest / Fast / Balanced / Smooth / Smoothest) | Tested: Echo's ONNX graphs of the RVC voice network and of ContentVec match the official implementations (tiny test models in the suite; a real RVC v2 voice: 106 dB signal-to-error); making only the newest frames gives the same audio there as the whole block; real-time conversion of 10–20 s of speech with two real voices, 0 fallbacks to the plain voice: delay 0.15–0.40 s on the GPU, 0.37–0.64 s on the CPU (docs/AI_VOICE.md); the voice lands within 1 ms of the reported delay |
| .pth reading without running the file's code; .index (FAISS IVF-Flat / flat) retrieval as RVC does it | Tested |
| Voices found in downloaded folder layouts (subfolders, packs, loose files; training checkpoints and `trained_` indexes skipped; each voice's own index) | Tested (RVC's weights/logs layout, a two-voice pack, loose files, a folder with only a training file) + a real 40 kHz voice from Hugging Face in RVC's layout: found with its index and converted on the GPU (0.29 s, 0 fallbacks) |
| ContentVec download on click (361 MB, size and SHA-256 checked, kept in `%APPDATA%\Echo\ai`) | Tested (downloaded and verified in 6 s) |
| Async inference pipeline, dry fallback; pieces lined up (SOLA) and crossfaded; 2 s of context; less context and longer pieces on a PC that can't keep up; the delay set from the voice's measured speed, then adjusted in pauses to what converting really takes | Tested with real ONNX Runtime 1.30.0 (the converted voice lands exactly at the reported delay; the delay settles 50 ms lower and grows again when runs get slower) |
| Nothing is converted while nobody speaks (the graphics card is idle in pauses) | Tested (words around a pause stay whole) + measured with Windows' GPU counter: 0 % in pauses, 0.1.5 7–14 % all the time |
| Consonants and breaths are pulled less towards the voice's index (RVC's "protect") | Tested |
| Echo model packages (model.json + ONNX) with license/consent metadata, validation | Tested |
| RVC v1 voices | Implemented as the original RVC does it, not tried on a real v1 voice |
| AI engine installed on click (ONNX Runtime 1.24.4 DirectML build, 12 MB from nuget.org, size and SHA-256 pinned) | HW-verified (`echo_hwtest ort-install`: downloaded, checked and unpacked in 0.9 s; loaded from its folder and ran on the graphics card) |
| GPU (DirectML); the fastest card is picked; on by default when that card has its own memory | Tested + HW-verified on an RTX 5070 Ti Laptop GPU: same output as the CPU in full precision (graphs within 4e-7), half precision where the card has it (about twice as fast, the difference is below that of the random noise in every conversion); delay 0.15 / 0.17 / 0.21 / 0.26 / 0.40 s (Fastest … Smoothest), 7–9 ms per run, 0 fallbacks |
| Pitch for RVC | Echo's YIN tracker (RVC's neural pitch models are not included) |

## Recording and monitoring

| Feature | Status |
|---|---|
| Record any strips (pre/post fader) and buses to WAV, 16/24-bit PCM or 32-bit float, resampled rates | Tested (files read back: format, rate, level and pitch verified for 16/24/32-bit and 48→44.1 kHz; UI flow not automated) |
| Background writer thread, crash-safe headers, duration/size/dropped indicators | Implemented |
| Record an input without its effects (e.g. your natural voice next to the changed one) | Tested (tap level measured before a +6 dB effect) |
| Recent recordings list (length from the WAV header, open in the default player, show in folder) | Tested (listing, order, header lengths) / Implemented (UI) |
| Test tone generator (sine, square, noise, pink, sweep, impulses, chirps) | Tested / HW-verified |
| Pre/post-fader monitoring via sends | Tested |

## Application

| Feature | Status |
|---|---|
| "Friendly Pop" interface: Home, Voices, Soundboard, Mixer, Apps, Devices, Recorder and Settings screens, floating effects editor; per-monitor DPI, interface size; voice descriptions always shown in full (tiles grow to fit) | Implemented (snapshots of every screen and setup step reviewed) |
| First-run setup wizard (7 steps): microphone, headphones, audio settings, virtual mic (with Install VB-CABLE), test (with hearing yourself), and what to set in apps (Discord and Roblox examples; Windows settings stay as they are) | Implemented (snapshots reviewed, also without a cable) |
| Persistence (autosave, atomic writes, backup recovery), import/export | Tested |
| Reset to defaults (Settings > Startup & data): choose any of inputs/outputs/routing, hotkeys, soundboard, audio quality and recording, look and behaviour; presets, recordings, AI models and sound files are always kept; the window keeps its place | Tested (everything back to a fresh installation; only the chosen parts change; nothing chosen = no change) |
| Presets: 35 factory + user save/rename/duplicate/delete/import/export; on the Voices screen: Save as a new preset, Save changes, Reset to default, right-click your presets to rename/duplicate/delete | Tested (user presets can't take a built-in voice's or another preset's name; they load again after a restart) |
| Each voice keeps your changes: switching to another voice and back brings them back, also after Echo restarts (saved in the session); Reset to default sets the voice's own settings back in place (no gap) | Tested (Studio Singer → Pain → Studio Singer keeps retune speed and key; the session round trip keeps them; reset puts the preset values back on the same effects; settings that no longer fit an updated preset are not used) |
| Safe mode after crash, crash dumps, logs, diagnostic report; no safe-mode offer after Windows shut down, restarted or signed out (Echo saves its settings then), or when the last run belonged to an earlier Windows sign-in (power loss) | Implemented; shutdown handling tested (simulated shutdown messages + forced end: settings saved, no leftover marker) |
| Start with Windows (per user), single instance | Implemented |
| Check for updates (Settings > About, only on click): GitHub's release list, newest non-draft release including pre-releases; Download and install: the installer from the release, checked against its SHA256SUMS.txt and size, run quietly for the same kind of install (this user / all users); it closes Echo, updates it and starts it again; portable and self-built copies open the release page | Tested (versions, release list, checksums) + checked against the real GitHub repo (`echo_hwtest update-check`: up to date as 0.1.0; as 0.0.9 found v0.1.0, downloaded and verified its installer in 0.5 s) |
| Push to talk / push to mute (hold a key or mouse button; release delay) and a mute key, working while other apps are in front | Tested (key logic, capture of a new key, engine gate silences microphones only) + HW-verified with synthetic key presses (`echo_hwtest hotkeys`: gate opens ≤ 5 ms after the key goes down). Not yet tried with a physical key inside a game, or with apps running as administrator. |
| Every kind of key input for hotkeys: keyboard keys (also media/browser keys, F13–F24 and keys Windows has no key code for), mouse buttons 3–5 and wheel tilt, and Xbox-style game controller buttons (XInput); presses shorter than one poll (instant taps, as some mice and mouse software send) are never missed | Tested (taps, capture, names, saving) + HW-verified: 20 of 20 instant taps caught (key-state polling alone, the old method, caught 1 of 20). Keys are read with key-state polling plus Windows raw input (no keyboard hook: they still reach the app in front). Not tried with a physical mouse whose button failed before, or with a controller. |
| Soundboard: 16 built-in sounds, real recordings and game sounds, none AI-generated (15 CC0 from BigSoundBank, OpenGameArt and Kenney, one CC BY 4.0 from Wikimedia Commons; shipped in `sounds\` next to Echo.exe, credited in `sounds\CREDITS.txt`; sounds added in later versions reach existing boards once), the user's own sounds (WAV, MP3, M4A/AAC, WMA, FLAC; up to 64 pads, 60 s each, copied into Echo's sounds folder), an optional hotkey per pad (Play, Play/stop or Hold to play) and a stop-all key; plays through its own mixer input into the virtual mic and the headphones, also while push to talk keeps the microphone closed | Tested (every built-in sound shipped, credited, under −1 dBFS also when resampled to 44.1 kHz, and click-free; player modes, bank swaps, resampling, decoding incl. AAC through Windows, routing, saving) + HW-verified through VB-CABLE (`echo_hwtest soundboard`: level ±0.01 dB, octave bands within 0.03 dB, 2–9 ms from play to Echo's output) |
| Keep running in the notification area when the window is closed (Open / Mute microphone / Quit menu) | Implemented |
| Themes: Light, Dark, Match Windows, Midnight, Ocean, Forest, Sunset, Slate, OLED black, Rose, Sand, Mint, High contrast, and a custom theme from three colours (background, cards, text; everything else is worked out from them, with a warning when text would be hard to read); 9 accent colours plus any colour | Implemented (snapshots reviewed: Midnight, Rose, High contrast, custom; settings saved and loaded) |
| Keyboard shortcuts (Ctrl+S, Ctrl+R, Ctrl+B, F1), tooltips | Implemented |
| Screen-reader accessibility | Partial — Dear ImGui has no UI Automation support; keyboard navigation works. |
| Installer (per user, no admin) + portable ZIP | See `TESTING.md` |

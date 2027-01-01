# Testing

Echo has three layers of testing. This page also records the results of the
last full run on the development machine (hardware checks 2026-10-09,
performance 2026-12-30 and 31; Windows 11 Home, Intel Core Ultra 9 275HX, Realtek HD audio, Blue Snowball USB mic,
LLVM-MinGW clang 23.1.1, Release build).

## 1. Automated tests (`echo_tests.exe`)

293 test cases, **131,191 assertions, all passing** (2026-12-31; also under
AddressSanitizer + UndefinedBehaviorSanitizer with zero reports, see section 5).
They use generated signals, the real engine and controller code, and in-memory
fake devices (no audio hardware needed). The AI cases additionally load a real
ONNX Runtime.

Speech material for the noise-suppression tests is generated locally with the
Windows text-to-speech voices (`tools/make_speech_samples.ps1`, two voices,
48 kHz; not committed). Without it, the speech cases report SKIPPED and the
synthetic noise/click/silence/echo cases still run; the loud-voice and double-talk
checks then use a synthetic voice (voiced syllables on a gliding pitch). GitHub Actions
generates the samples the same way before testing.

Versions of Windows round the last digit of `pow`, `sin`, `exp` and the like
differently. That must not decide whether a test passes, so all of them also ran with
every such function off by one last digit at random, in five ways (2027-01-01): all pass.

| Area | Test cases |
|---|---|
| DSP correctness | FFT; gain/polarity; EQ bell response (and UI curve agreement); 24 dB/oct HP; compressor steady state and attack; limiter ceiling on noise; gate open/close; expander; de-esser band selectivity; noise suppression (≥12 dB, tone kept); AGC; delay timing; reverb RT60 range; ring mod sidebands; bit-crusher quantisation; telephone band-limit; robot pitch |
| Voice | YIN accuracy 82–880 Hz (< 5 cents) and unvoiced noise; knowing whose voice it is settles between 110 and 220 Hz, and a whistling "s" is taken for a voice 17 % of the time instead of 62 %; phase-vocoder shifts −12…+12 st (< 8 cents, level kept); formant preservation (spectral peak stays vs moves); granular octave; autotune hard snap to scale (< 12 cents) and chromatic correction; strength 0 leaves pitch |
| Voice shifter (a voice period by period) | a voice nobody shifts comes out as it went in (difference −146 dB), 21 ms later; the new pitch within 0.2 cents for voices of 75–330 Hz moved by −7…+12 st; formants where a throat of the new size has them, whatever the pitch does; an "s" from a microphone that ends at 8 kHz gets no spikes above (−59 dB; −46 without the limit on what is raised); harmonics-to-noise of a moved voice 12.1 / 12.6 dB (as spoken 10.4 / 14.5, through the phase vocoder 5.8 / 6.9); breath stays breath an octave up (one period like the next: 0.15; each breath used twice: 0.5); the burst of a "p" or "t" stays one burst (−39 dB after 3 ms) and an "s" keeps its level; the same sound at every block size, sample rate and in both ears; no clicks while the pitch turns or where a word begins (40 words at all sorts of moments, seven settings: nothing louder than −52 dB above what is in them), no grit above the voice; the pitch effect uses it by default on microphones, half as late as Balanced |
| Quick Girl Voice | made-up speakers of 91–228 Hz with vocal tracts of 13.9–17.9 cm come out at 208–212 Hz and 14.3–14.4 cm, as loud as they spoke (within 0.9 dB); a speaker is learned within seconds, remembered across a restart and forgotten on request; silence, noise and a few words from someone else teach nothing; a ringing, dull, thin or boomy microphone brings out nearly the same voice; the deep voice under the hiss of a "z" is raised too (its old pitch at least 25 dB below the new); the sliders do what they say; periods differ by 0.22 % even from a perfectly even voice; a loud top gets at most 6 dB softer; the same sound at every block size and sample rate and in both ears; silence stays silent; in the factory set, first in the chain when mixed with other voices |
| What a microphone adds or lacks | odd microphones are evened out at 44.1, 48 and 96 kHz (furthest off 12.3 → 5.1, 10.4 → 4.5, 8.2 → 4.2 and 6.2 → 4.3 dB); a person's own colour is left alone; no noise is raised where a microphone hears nothing; what was learned is there from the first word on; nonsense teaches nothing |
| Realistic Girl Voice: the networks | a tiny model with made-up weights: tokenizer, encoder, flow and vocoder as Echo builds them give what the published program gives, on the processor and on the graphics card (relative difference 1e-5 or less, in half precision below 3 %, the sound's below 20 %); the example's share worked out once and held on the card changes nothing; a piece made by one network is what the single ones make of it in turn; other files, damaged files and files without a whole voice are refused with a reason; it speaks live in pieces of 40 to 320 ms in any order, says the same again after a reset, and rests in pauses; numbers that aren't any are heard as nothing and gone with their piece |
| Realistic Girl Voice: the effect | every word 0.461 s late at 44.1, 48 and 96 kHz, exactly as reported, with −120 dBFS before, between and after the words; noise stays silent and the network rests; another woman, the quick voice and back while somebody speaks; the quick voice, never the speaker's own, while it loads, is missing or can't run; a graphics card that fails while the voice loads or while somebody speaks is tried again by itself, and one that fails for good is named in plain words; a graphics card that is too busy hands over to the quick voice and the realistic one comes back by itself; beside a game, where one piece takes several times as long as another, it starts with pieces as long as they need on average; a chip that falls asleep in pauses makes one word late, not every first one; taking it out never waits; closing Echo while the AI engine starts ends it (the test program closed 84 times, 0 to 400 ms after the start; before, it hung for ever 10 and 30 ms after); what is wrong is told, and trying again helps |
| Realistic Girl Voice: its six women | the file that comes with Echo holds six whole voices with names; in hissing sounds the last band of every example (7.4 to 8 kHz) is 1.0 to 7.8 dB softer than the one before it, which gives the voice its highs (before 2026-12-31 7.0 to 10.6 dB: four of the six fail the test); the pauses in every example are 65 to 72 dB softer than its speech, so that no noise is copied from them (before 41 to 53 dB) |
| Realistic Girl Voice: its parts | the stream of pieces is exact to the sample, also when pieces get shorter or longer, and rendering to a file never waits for ever; where pieces keep coming late, the first is bridged and at the second the voice waits once (one silence, no clicks with blocks of 64, 160 and 480 samples), and the delay comes down again when pieces get shorter; the speech detector takes speech for speech however soft it is, and fans, breathing, typing and silence not; the voice is as loud as the speaker within 1 dB, softer where they are soft and louder where they shout, and noise doesn't change what it takes for their usual loudness; what it says much too softly is lifted (14 dB too soft: by 6 to 13 dB) and what is beside that is left alone within 1 dB, without steps where pieces meet; the networks hear every speaker at −26 dBFS; where nobody speaks the voice's own hiss is turned down (by 24 dB) and a soft sound said there stays as it is (within 0.2 dB); in a noisy room neither the hiss is turned down nor what the voice left out of the noise lifted (within 0.2 dB); a breath before the first word doesn't make that word a burst (it was 29 dB too loud); a soft speaker's voice falls silent without a crackle; a download that broke off goes on where it stopped, and only the right file stays |
| Robustness | every effect under random parameters, 4 trials each (no NaN/Inf, bounded); defaults never silent; reproducible output; NaN-producing effect isolated; bypass crossfade has no discontinuity |
| Engine & routing | unity path; multiple destinations; isolated bus mixes; live routing changes without clicks; mute/solo; dB composition of trim/fader/send/bus; pre-fader sends; pan law/balance; bus limiter; repeated snapshot swaps; identical output for 37- vs 480-sample blocks |
| Controller & devices | virtual-cable pairing with VB-CABLE's real endpoint names (standard endpoint preferred, 16-channel endpoint secondary, different drivers never paired); a cable installed while Echo runs is assigned to the unassigned virtual-mic bus (and never to a bus the user set) and feedback protection covers the secondary endpoint; the virtual mic plays into its cable in exclusive mode (default session, cable assignment, a new bus, a one-time upgrade of older sessions; turned off by the user stays off); default session; shared capture streams; mic → headphones + virtual mic with independent gains; feedback blocking (cable loop and loopback loop); device loss and reconnection; reconnect by name; missing devices at startup; app capture by process name; 44.1↔48 kHz with 6-channel output; 200 ppm drift for 60 s with zero under/overruns; 4-channel input channel selection |
| Persistence & presets | session round trip; tolerant parsing of unknown/future fields; atomic save and recovery from a corrupt file; all 35 factory presets valid; applying "Deep Voice" measured at −5 st through the whole controller path; user preset save/rename/duplicate/delete; older sessions upgraded once (voice gate depth, AI voice Buffer 400 → 100, Quality defaulting to Balanced, Response's Quicker/Balanced/Smoother moved to Fast/Balanced/Smooth, pitch effects on microphones from Balanced to Voice); the Girl Voice is back on, in its place and with its last known settings, after 0.1.5 opened the settings, which leaves its effect out and keeps its name; the run marker tells a crash from a run that ended with Windows (an earlier sign-in) |
| Recording | bus (post-fader) and strip (pre-fader) recordings in 16/24/32-bit, with 48→44.1 kHz conversion, read back and checked for rate, level and pitch |
| Stress | 300 rapid add/remove/route operations; 40 start/stop cycles of the real engine thread; 120 graph edits while the engine thread runs |
| Noise suppression | hiss, computer fan (hum + broadband), air conditioning, pink room tone (−75…−80 dB); synthetic keyboard clicks (−65 dB energy, peaks −6 → −71 dBFS); digital silence stays silent; clean speech (correlation 0.97, level −0.1 dB, latency 40 ms as reported); speech + fan + typing (noise between words −32 dB, speech −0.5 dB, +8.3 dB spectral SNR); loud speech does not clip; strength 0 / mix 0 transparency; two inputs independent; voice gate (−30 dB extra on noise, speech untouched); 44.1 kHz with resampling (reported latency now within 1 sample of the measured one; it was 61 samples too long before); CPU 0.55 % of one core; default-on rules (new microphones, cables excluded, preset combination, removal remembered, one-time upgrade of old sessions); in the engine: the default microphone strip cleans the virtual mic |
| "Pain" voice | in the factory set with the expected chain and Voices-screen markers, no low-pass anywhere, bit-crusher off by default; squared off: crest 2.7 dB and kurtosis 1.33 on a voiced test sound (dry 5.6 dB / 1.97; Megaphone 10.6 dB, Radio Voice 8.4, Telephone 8.8, Walkie-Talkie 11.4); full-band: 6 kHz and 12 kHz tones come out within 0.6 dB of 1 kHz; 50 Hz hum as strong as the voice comes out 44 dB below it; a quiet voice (about −32 dBFS) comes out at −5.7 dBFS RMS, +20 dB input → +0.5 dB output, peak −0.1 dBFS with +17 dBFS input peaks; −65 dBFS room noise → −95.5 dBFS (−67.5 at full Intensity); Intensity 0–48 dB: level −4.2…+0.7 dB around the default while the crest goes 5.8 → 2.0 dB, never above full scale; speech: band-envelope correlation 0.96, octave-band intelligibility proxy 0.64 (Intensity 0: 0.72, 48: 0.54), −6.5 dBFS RMS out from −20; switching on/off/on again: largest sample step 0.159 vs 0.157 steady (an instant switch: 0.95); session round trip with changed Intensity and Bit-crush |
| Studio Singer | the preset builds its whole chain (13 effects, all values in range, harmony off, doubling on), delay 47 ms; on synthetic singing (harmonic tones with a pitch contour, measured with Echo's YIN): a sustained note sung +30 cents lands within 1 cent; a C-major melody sung 15–30 cents off lands within 1 cent, on the note 30–50 ms after each change; a ±50-cent vibrato keeps all of its spread (Natural vibrato 100 %), Robotic flattens it to 26 %; consonant and breath noise is not retuned (0 note frames, level ±0.05 dB, brightness ±1 %); quiet → loud (24 dB) comes out 11.7 dB apart with peaks under −1 dBFS; on a −40 dBFS noisy microphone no noise frame is taken for a note and the voice is tuned within 1 cent; silence stays digital silence and the first note lands on pitch; D major keeps F#4, D minor moves it to G4; the panel's controls set and read back their effects, saturation 0–100 % keeps the level within 1.1 dB; a loud take with noise bursts stays finite, under −1 dBFS, and its tail is −167 dBFS 3 s later. Also: harmonizer in key (C major: A4 → C5, G4 → B4; fixed +4 still C#5) and tempo-synced echo (1/4 at 120 BPM = 500 ms, dotted 1/8 at 100 BPM = 450 ms) |
| Autotune quality | a low note (B2) sung 30 cents sharp with a ±40-cent vibrato, whose peaks come within 30 cents of C3: 0 of 411 frames leave B2 (before the reworked tracking, 18 % of such a note jumped); Natural vibrato 0 / 100 / 150 % leaves 22 / 99 / 151 % of a sung vibrato; retune 0 / 60 / 200 ms reaches the note in 15 / 80 / 275 ms; the pitch detector, tracking, keeps a 100 Hz voice whose second harmonic is 3x its first at 100 Hz and follows a leap an octave up and an octave down. Measured outside the suite (scripts in the session notes, synthetic singers with jitter, shimmer, breath and vibrato, plus two text-to-speech voices): clean voices 32–36 dB harmonics-to-noise after correction (input 35–36, before 30–34), a low male voice on Robotic 0 % wrong-note frames (before 3.7 %) and 2.4 cents residual wobble (before 19.7), speech tracking glitches 0.3 % (before 0.5–0.7 %), 1.4 % of one CPU core |
| Voice settings & your presets | each voice keeps its settings: Studio Singer changed, Pain picked, Studio Singer picked again: its retune speed and key as left, its panel role kept; the memory survives a session round trip (a restart); reset puts the preset values back on the same effects; remembered settings that no longer fit the preset are not used; user presets refuse a built-in voice's or another preset's name, rename/duplicate/delete, load again after a restart; a renamed voice follows on inputs, effects, memory and hotkeys |
| Mixed voices | a voice's effects carry its name and the noise cleanup stays in front; mixed voices are ordered pitch → character → echo/reverb whatever the order of picking; taking one out fades only its effects and leaves the others' effects and settings untouched; picking replaces effects added by hand, mixing keeps them; a voice put back while fading out is revived (no new effects); a mix never exceeds 24 effects (refused with a message; a long pick is done in two steps); a voice with its own noise suppression never doubles it; adding a voice and switching voices with audio running: largest sample step 0.023 / 0.042 vs 0.043 steady; saved with the session, and one-voice sessions from before are upgraded |
| Typing & click removal (real recordings) | real keyboard and mouse recordings (BigSoundBank, CC0) at −12 dBFS peaks over a −60 dB room: quick typing −76 dB (peaks −84 dBFS), slow heavy typing −56 dB (−62 dBFS), mouse clicks −72 dB (−90 dBFS), with the voice gate −76…−104 dB; under speech at −18 dBFS peaks: typing in pauses −36 / −43 dB, 64 / 74 dB below the voice, words within 0.06 dB of the same speech without typing; 27 word starts after 300 ms pauses: the first 80 ms within 1 dB for all, the first 30 ms softened for 1 (a quiet "t" burst 50 ms before its vowel; gate: 2, by up to 5 dB); a burst like the "d" of "good", 60 or 100 ms after the last word before 26 pauses, stays for 25 of them (none in 0.1.5), one after 250 ms for none and one louder than the word for 1 |
| Reset to defaults | every part back to a fresh installation's settings (inputs, outputs, routing and voices; hotkeys; soundboard built-ins without keys; theme, colour, size, tooltips; audio format and recording) while the window keeps its place and the result saves and loads; with only some parts chosen (hotkeys; inputs and outputs; soundboard) everything else stays as it was; nothing chosen changes nothing |
| Hotkey input | a press and release between two polls (instant tap) is seen exactly once; a press whose release is lost times out; controller buttons, wheel tilt, keys without a key code and browser keys can be captured (also with a modifier); names ("Mouse 5", "Controller A", "Shift+Controller 2 LB", "Wheel tilt right"...); voice hotkeys saved, unknown key codes and modes dropped; voice hotkey modes: toggle adds/removes, hold adds and its release removes only what it added, switch replaces / returns to your own voice |
| Soundboard | all 16 built-in sounds (the shipped WAV files, each 48 kHz and listed in `sounds\CREDITS.txt`) at 48 and 44.1 kHz: 0.27–6.2 s, loudest 100 ms at −15.5…−18.6 dBFS RMS (crickets −24), peaks −2.5…−15.4 dBFS at 48 kHz and under −0.95 dBFS after resampling, no DC, silent first and last sample; an unknown sound is refused with a message; built-in pads added once and restorable; sounds added to Echo later (Clown horn, Gunshot) reach older boards once and removed ones stay removed; player: play, start over, toggle, hold (from another thread), stop all, sounds end by themselves, two at once mixed, stopping fades with no click (largest step < 0.05 for a 0.5 sine); a pad removed from the board fades out within the block while others keep playing; resampling 44.1 → 48 kHz keeps pitch and length (mono sounds go to both sides); plays into the virtual mic and the headphones at 0 dB even with push to talk closed; settings saved; WAV read (and cut at the limit), AAC/M4A written with Windows' encoder and decoded back (48 kHz stereo, 1 kHz at 0.5 ± 8 %), a non-audio file refused with a message |
| Echo cancellation | single talk −42 dB after convergence; double talk keeps the near-end voice (correlation 0.92); transparent without reference; end to end through the engine with the playback loopback as reference (−45 dB) |
| Transitions | switching on a latent effect never drops the audio (noise suppression, pitch shifter, echo canceller, limiter: at most 4–5 ms partially dipped while crossfading, vs 11–38 ms of silence before); whole-chain A/B bypass returns seamlessly after 1 s and after 12 s; bus effect bypass is crossfaded (no click) |
| Buffer boundaries & rates | every effect gives the same output (difference < −80 dB after latency alignment) at 480-, 128- and 37-frame blocks; every effect stays finite, bounded and audible at 44.1/48/96 kHz with 64…960-frame blocks |
| Clock drift (simulated time) | 300 ppm device drift with ±1.5 ms packet jitter for 150 s: capture correction 268…332 ppm (−64…+1404 ppm without packet timestamps), render −328…−264 ppm (−1390…+81); a microphone that loses two packets twice drops out once, then the adaptive margin absorbs the repeat |
| Pacing, buffers and gaps (simulated time) | blocks start evenly, a hold-up under 20 ms is made up for, a longer one is skipped without leaving extra delay; the real sources, sinks and device feeds against simulated devices whose threads wake up as late as measured with a game running (2 minutes for each block size): nothing drops out and microphone → virtual cable stays under its limit; hiccups up to the cushion pass unnoticed, longer ones are covered; after a long stall the delay returns to normal; the headphones getting stuck doesn't stop the virtual mic; a hole in a voice is continued by its own waveform (no click, the level kept), later audio joins in step, a long gap fades to silence; packets Windows loses from a microphone are made up for where they were lost and cost no delay; the extra margin follows what was lacking and goes away again; late answers to buffer events are recognised |
| Fast kernels | every SSE and AVX2 path against plain code: levels, limits, interleaving and delay lines at every length and alignment; logarithm, exponential, sine and angle to the last bits of a float; the FFT against the plain Fourier sum at every size used (−137 dB or better); the resampler with every channel count, with and without AVX2; noise suppression with Echo's FFT against RNNoise's own (−69 dB); the limiter only delays what is under its ceiling and catches the first loud sample |
| Window | hidden only when nothing of it can be seen (Echo then draws 4 times a second instead of 30) |
| Memory | all 35 voices picked one after another, eight times round, with sound going through: nothing more in use (0 KB); the realistic Girl Voice's tiny model loaded, changed and let go five times: nothing left (0.01 KB). With a leak built in on purpose both fail; 250 bytes left behind at every change of voice would be enough |
| Device opening | asynchronous opening: ready, failed (Windows' reason shown, retried) and hung (timed out) devices, the engine keeps running meanwhile; inputs/outputs set to the Windows default follow a default-device change |
| Latency reporting | every latency-reporting effect's reported delay equals its measured delay (noise suppressor 960, echo canceller 768, spectral NR 1024, limiter 96, robot 512, autotune 2180, pitch shifter 1024/2048/4096 samples, its Voice and Girl Voice 1008) |
| RVC voices | a .pth read without running it (settings, 457 tensors of a real voice identical to PyTorch's); the voice network as an ONNX graph vs the official Applio code on a tiny random voice (max difference 2.4e-7) and a real v2 voice (5.3e-6, 106 dB); ContentVec vs Hugging Face's HuBERT on a tiny model (2.9e-6) and the real one (2.6e-5); FAISS IVF-Flat retrieval vs the RVC formula (one query at a time and all at once); making only the newest frames equals the whole block there from its 4th frame on (Echo makes 6 more than it plays); blocks that move on fit together however far each one moves: the pitch, its phase and the noise belong to their moment (same audio within 1e-4), and the pitch carries on where the last block left it; tracking the pitch of only the end equals tracking it all; half precision and both ways of writing the model give the same voice; the index pulls less on sounds without a pitch ("protect"); coarse pitch; voice folders (found, or a message saying what to put there); downloaded layouts (RVC's weights/logs layout with G_/D_ training files and a `trained_` index, a two-voice pack where one voice has no index, loose files, a folder with only a training file); the real-time pipeline on blocks (also one sample short); odd upsampling rates in 2-D equal the 1-D form; on the graphics card (DirectML build, RTX 5070 Ti Laptop GPU) the voice network and ContentVec match the CPU (3.6e-7, 2.7e-6; skipped with the CPU build); SHA-256 |
| Updates | versions read and compared; the newest published release (drafts skipped, pre-releases counted) and its installer and checksum file picked from a GitHub-style list; up to date, empty list and GitHub errors told apart; checksums read from SHA256SUMS.txt (both line styles) |
| VB-CABLE install | the pinned official download (address, size, SHA-256); unpacking a zip with Windows' tar, and refusing a broken one |
| AI pipeline | manifest validation (licence required); transparent without a model; **real ONNX Runtime** (1.30.0 CPU build and 1.24.4 DirectML build) inference: max audio-thread call 0.15 ms, 0 dry fallbacks after warm-up, 400 ms fixed latency, output level 0.150 (expected 0.15) and stop-band removed; graceful failure on a mismatched model; model selection persisted; pieces lined up by SOLA (noise shifted by 0–400 samples found exactly; a steady tone and silence keep the planned timing); each Quality step waits longer than the one before; the converted voice lands exactly at the reported latency (irregular 440 Hz bursts through the test model: 0 ms off); **overload** (inference ~2.6x slower than real time, test-only delay): audio thread max 0.24 ms, explicit dry fallback (counted, shown in the UI), stale input skipped instead of queued, full AI output back within 1 s after the load drops; nothing is converted while nobody speaks, and the words around the pause stay whole; another rate of the engine leaves a loaded voice as it was; the delay settles in pauses at what converting really takes (275 → 225 ms in the test) and grows when runs get slower; pieces of 80 ms get 120 ms long while runs take 54 ms, as beside a game, and are 80 ms again after it, with 87 ms too late in all, at the start of it, and every word whole and in its place; for every Quality step and run time the length comes to rest; simulated PCs of four speeds get less context, then longer pieces, until they keep up |

Run: `build/release/bin/echo_tests.exe` (see `BUILDING.md`).

## 2. Hardware probe (`echo_hwtest.exe`)

Real devices, real WASAPI streams, real engine. Results on the development
machine:

| Check | Result |
|---|---|
| `list` — enumerate endpoints | PASS: 27 endpoints; Voicemeeter/Voicemod/NVIDIA devices classified as app-bound; **no loopback cable installed** |
| `mic` — capture default microphone 2 s | PASS: 99 840 frames, 0 underruns/overruns, levels −47…−88 dBFS (room) |
| `playback` — engine → headphones, verified via loopback | PASS: tone received at −34…−39 dBFS (sent at −40; Realtek APOs change level), 0 render underruns, device-paced clock |
| `playback` — latency (chirp cross-correlation, 5 bursts) | 149.8 ms output→Windows-loopback round trip (stable ±0.1 ms); Echo's own estimate for its buffers: 31 ms output + 32 ms loopback input |
| `procloop` — per-process capture of own audio | PASS: −39 dBFS; muting the app's session also mutes the capture (post-mute); round trip 118 ms |
| `sysaudio` — "all apps except Echo" | PASS: Echo's own tone −120 dBFS in that capture (excluded) vs −38.5 dBFS in own-process capture |
| `approute` — per-app output device (experimental API) | PASS: set → read back → reset to default |
| `soak 180` — mic + system capture + output + VB-CABLE (silence), drift percentiles | 2 final runs: PASS, 0 dropouts each; mic buffer median 25–26 ms, cable output 25–27 ms (see section 6 for before/after) |
| `cables` — virtual cable loopback | PASS (VB-CABLE installed 2026-10-09): `CABLE Input` → `CABLE Output` and `CABLE In 16ch` → `CABLE Output`, −20.0 dBFS received, ~106–126 ms |
| `virtualmic` — Echo's engine (headphones as clock) → `CABLE Input` → `CABLE Output` recorded by a separate stream | PASS: −20.0 dBFS (sent −20), 0 Echo render underruns, 0 recording discontinuities, ~150 ms; over 78 s after start-up 1 gap of ~10 ms. `cableraw` (no Echo engine) showed the same kind of gaps at a similar rate, so they come from the cable driver/Windows |
| `denoise 12` — default mic through the engine with and without noise suppression (in memory only) | PASS: room noise −56.1 → −68.0 dBFS (−11.9 dB), CPU 1.0–1.4 % of one core, 20 ms latency. The room had background voices (voice probability up to 100 %), so speech preservation was judged by the automated speech tests, not here. |
| `voice Pain` — a −18 dBFS 300 Hz tone through Pain in the real engine → `CABLE Input` → `CABLE Output`, voice switched off and on again | PASS (2026-10-11, 2 runs of the current, full-scale Pain): −1.8 dBFS RMS received (offline −1.8), distortion 32–33 % (offline 29 %; on again 29–30 %), peak −0.6 dBFS, largest sample step 0.123 around the switches vs 0.122 steady, CPU 0.7–0.8 % of one core, 0 render underruns, 0 recording discontinuities. Earlier versions: 9 runs, one failure of the plain-tone sanity check (voice off), which measures 1–9 % through the cable path depending on the run and allows up to 10 % |
| `soundboard` — Echo's "Ding" and "Air horn" (the shipped recordings) through the soundboard input in the real engine → `CABLE Input` → `CABLE Output` | PASS (2026-10-11, with the real stadium air horn: 2 of 2 runs; with the earlier clown horn: 3 of 3 runs; nothing else playing into the cable): level within 0.01 dB of what Echo played, envelope correlation 0.998–1.000, octave bands within 0.03 dB, 152–189 ms through the cable, 1.4–9.8 ms from play() to Echo's output, 0 render underruns and 0 recording discontinuities during the sounds. Two runs just before FAILED (envelope correlation 0.52 and 0.86, bands within 4.2 and 1.9 dB) while the Echo app was running and sending the microphone into the same cable; the test needs the cable to itself. (With the earlier synthesized sounds: PASS on the last 3 of 5 runs, one early run with 5 render underruns.) |
| `girlvoice <recording> 60` — the realistic Girl Voice in the whole engine, headphones as the clock (nothing is played) | PASS (2026-12-31, 2 of 2 runs): heard 0.43 s after it was said (at most 0.46 s), −0.2 dB against the recording, no word missing, the quick voice never needed; the graphics card takes 13 % of a piece's length to make it (at most 22 %); the engine's longest block took 9 % of its time, none late, no gap at the output |
| `hotkeys` — instant taps: F22 pressed and released in the same `SendInput` call, 20 times | PASS (2026-10-11): 20 of 20 taps reported (press and release each) with raw input; GetAsyncKeyState polling every 5 ms (the method before) saw 1 of 20 |
| `hotkeys` — push to talk and mute key through Windows' real key state (F24/F23 pressed with `SendInput`) | PASS (2 runs): gate opened 4.9–5.3 ms after the key went down (10 presses), closed 156–157 ms after release with a 150 ms release delay, 2 of 2 mute-key presses counted. Synthetic key presses, not a physical keyboard or mouse; not tried inside a running game or with an app running as administrator. |

## 3. Application UI

`Echo.exe --ui-snapshots=<dir>` renders all pages and every setup-wizard step
into PNG files using a throwaway profile, with real devices running. All 17
snapshots (42 now: every screen incl. the Soundboard, the Girl Voice running, before its download, as the quick one and together with Studio Singer, mixed voices and Studio Singer with its More settings open and its Your settings saving a preset, the effects editor, Settings sections, all 7 setup
steps, the virtual-mic step and the Devices page as without a cable (Install VB-CABLE), Home in the dark theme, the AI voice setup with and without the AI engine, and the Midnight, Rose, High contrast and custom themes) (including the Voices screen's noise & echo controls with live noise suppression and
echo cancellation on the real microphone) were reviewed; the app ran with live metering from the real
microphone, 0 dropouts, ~1 % DSP load, and exited cleanly. Normal launch,
first-run wizard, autosave, and clean shutdown were also checked by hand.

## 4. Benchmark (`echo_bench.exe`)

Synthetic CPU measurement of `Engine::processBlock()` with in-memory devices
(48 kHz, 480-frame blocks unless noted, MMCSS thread). 0.1.5 and the current
version were built with the same benchmark and run in turns on the same PC,
two to five times each (2026-12-30; typical = the median block):

| Scenario | 0.1.5, typical block | Now | Share of real time now |
|---|---|---|---|
| 16 inputs × 8 buses, all sends on, no effects | 192–199 µs | 72–73 µs | 0.8 % |
| one microphone: noise suppression + Streaming Voice + Deep Voice (11 effects), 2 outputs (one resampled) | 191–202 µs | 94–97 µs | 1.0 % |
| same at 256-frame blocks | 103–106 µs | 62–64 µs | 1.0 % |
| heavy: 8 microphones with voice chains, 4 apps + 4 buses with music chains | 1000–1015 µs | 626–644 µs | 6.6–7.9 % |
| same at 128-frame blocks | 150–153 µs (max 2.5–3.5 ms) | 96–99 µs (max 2.2–2.8 ms) | 6.6–7.0 % |
| a strip, a bus and device I/O without effects | 24 µs | 7 µs | 0.1 % |
| single effects, each with that strip | 24–134 µs | 7–38 µs | ≤ 0.4 % |
| Girl Voice, with that strip | – | 51–53 µs | 0.5 % |

Worst blocks at small block sizes come from frame-based effects (10 ms RNNoise
frames, FFT windows) that happen to complete in the same block. With 128-frame
blocks and eight noise-suppressed microphones such a block took up to 2.8 ms,
as long as it lasts itself (0.1.5: 3.5 ms), so this setup needs larger blocks.

A processor that mostly sleeps runs slower per block than in a benchmark that
never stops, so `echo_bench live` measures at the pace of real audio (averages,
three runs each):

| One microphone, 256-frame blocks | 0.1.5 | Now |
|---|---|---|
| no voice effect | 62–65 µs, 36 MHz of one core | 27–28 µs, 18 MHz |
| Gaming Voice (noise suppression, EQ, compressor...) | 191–199 µs, 88 MHz | 125–136 µs, 59 MHz |
| Streaming Voice + Deep Voice | 253–272 µs, 132 MHz | 157–165 µs, 84 MHz |
| Feminine-style Voice | 139–141 µs, 74 MHz | 64 µs, 36 MHz |
| Girl Voice (a game was running) | – | 82–97 µs, 47–57 MHz |

## 5. Sanitizers

The whole test suite (293 cases on 2026-12-31, including the real ONNX Runtime
and speech tests) was built with `-DECHO_SANITIZE=ON` (clang AddressSanitizer +
UndefinedBehaviorSanitizer) and passed with **zero sanitizer reports**.
LeakSanitizer and ThreadSanitizer are not available on Windows. Leaks are looked
for by two tests and by measuring (section 6, *Memory over time*); concurrency is
covered by the stress tests with the real engine thread and by review.

## 6. Optimization pass (2026-10-09): before / after

"Before" = commit 4b3243d built in a separate worktree and run with the same
tools on the same machine; "after" = this version.

| Measurement | Before | After |
|---|---|---|
| Start-up: process start → first frame (3 runs, snapshot mode) | 826–1089 ms | 230–255 ms (devices open in the background; the slow Realtek output still takes ~0.5 s to start) |
| UI CPU, window visible and idle (15 s) | 39.7 % of one core (drawing at the monitor's refresh rate) | 9.8 % in front (60 fps), 5.9 % average over 3 min (30 fps behind other windows) |
| Memory, 3 min idle | — | 69.3 → 69.4 MB private (no growth) |
| Silence when switching on noise suppression / pitch / echo cancellation | 15 / 38 / 11 ms | 4 / 4 / 5 ms partial dip (crossfade), no silence |
| A/B "bypass all effects" switching back | 9–11 ms dip | 0–1 ms |
| Bus effect bypass: largest sample step (143 Hz test tone) | 0.47 (click) | 0.015 (the tone's own slope) |
| Real-device soaks, dropouts (mic + system + output + cable) | 6 in 600 s (runs of 120/120/180/180 s: 3, 1, 0, 2) | 1 in 1080 s (six 180 s runs: 0, 0, 1, 0, 0, 0) |
| Buffer level medians in those soaks | mic 23 ms, cable output 21–22 ms | mic 25–26 ms, cable output 25–27 ms (the cost of the larger worst-case margin) |
| DSP CPU (`echo_bench`, all scenarios) | see section 4 | unchanged within ±3 % (no DSP algorithm was changed for speed) |
| `-O2` vs `-O3` release build | — | no measurable difference; `-O2` kept |

Real devices also produce occasional 10 ms steps on their own (Realtek output,
USB microphone, VB-CABLE); the drift controller then corrects for several
seconds (correction excursions up to ~2000 ppm ≈ 3.5 cents, inaudible). These
steps occur in both versions; the larger worst-case margin and the adaptive
margin keep them from becoming dropouts.

### Performance pass (2026-12-30): 0.1.5 / 0.1.6

Same PC, same tools, both versions in turns. "Simulated" means the real engine
code in simulated time against devices whose threads wake up as late as was
measured on this PC with a game running (15 minutes, 300,000 wake-ups).

| Measurement | 0.1.5 | 0.1.6 |
|---|---|---|
| Microphone → virtual cable, 256-frame blocks, game running (simulated) | 48.7 ms | 41.4 ms |
| the same with 128 / 480 frames | 43.4 / 55.1 ms | 38.7 / 46.0 ms |
| Microphone → headphones, 256 frames (simulated) | 54.5 ms | 47.8 ms |
| Virtual-cable dropouts per hour, game running (simulated, 30 min) | 38 | 0 |
| the same on a very busy PC (made-up wake-up times, much worse) | 1398 (4.5 s of sound) | 98 (0.5 s) |
| Exclusive-mode buffer events answered too late, per hour (wake-ups measured) | 32 (3 ms periods, nothing counted them) | 0 (5 ms periods) |
| A 5 ms hole in speech: difference to the original around it, two computer voices (log-mel) | 10.6 / 12.3 dB (silence, click) | 3.8 / 3.2 dB (continued) |
| Start-up: launch → audio engine runs / first picture (median of 12) | 315 / 377 ms | 70 / 330 ms |
| Memory after start-up, private (median of 12) | 94.2 MB | 95.0 MB |
| Loading an RVC voice (graphics card) | 4.5–5.8 s, peak 1.5 GB | 1.7–2.6 s, peak 0.84 GB |
| RVC voice, one run | 16–20 ms | 7–9 ms |
| RVC voice, Balanced: delay / graphics card busy while speaking / in pauses | 0.28 s / 10 % / 10 % | 0.21 s / 8 % / 0 % |
| RVC voice, Balanced, loaded beside a game limited to 60 pictures a second / one that takes all the card has (three runs of 25 s each): delay | 0.30 / 0.37 s | 0.23 / 0.31 s |
| the same: one run | 33 / 86 ms | 16 / 59 ms |
| the same: the game's pictures a second | 60 / 58 | 60 / 59 |
| RVC voice loaded before the game that takes all the card has: missing of 25 s of speech (the plain voice came through), Balanced, three turns | 4.9, 5.1, 19.1 s | 0.04, 0.08, 0.08 s |
| the same, Fastest, two turns | all of it, twice | 0.10, 0.12 s |
| the same with a third window in front, the game behind it, Balanced / Fastest | all of it, both | 0.07 / 0.17 s |
| the same: delay, Balanced, the game / a third window in front | 0.28 s (and too late) | 0.31 / 0.38 s |
| RVC voice, how natural (UTMOS22, 1 to 5, forty sentences), Fastest / Balanced / Smoothest | 3.24 / 3.69 / 3.74 | 3.78 / 3.84 / 3.90 |
| Drawing while other windows cover Echo completely | 30 times a second | 4 times a second |

How the other effects sound did not change: the output of every effect and of
every preset with the same recording was compared between the versions. Most
differ by −80 dB or less, noise suppression by −48 to −52 dB (at most 0.2 dB in
any band), as it reacts to the smallest rounding: 0.1.5 against itself with
inaudible noise (−120 dB) added to the input differs as much. The third and
fifth of Harmony Choir now and then come out in another phase (−22 dB), at the
same level (0.0 dB apart as a rule, in third octaves; 99 % within 1.2 dB). The
exceptions are the voices that change the pitch, which use a new method (next
section).

**With real devices** and the PC kept busy: a Blue Snowball microphone,
headphones, and a monitor's audio output in exclusive mode in the place of the
virtual cable, 256-frame blocks, 24 threads of work for two seconds in every
four. Three turns of two minutes for each version, one after the other:

| Measurement | 0.1.5 | Now |
|---|---|---|
| Microphone → exclusive output, average of each turn | 55.3 / 53.5 / 56.7 ms | 43.4 / 43.4 / 43.3 ms |
| the longest in each turn | 63.8 / 54.4 / 70.2 ms | 46.3 / 44.3 / 43.8 ms |
| Microphone → headphones, average of each turn | 82.1 / 76.1 / 94.1 ms | 68.7 / 68.8 / 68.6 ms |
| Holes in the sound | 3, of 7, 14 and 21 ms | none (one packet lost by Windows, made up for) |
| Processor, share of one core | 4.2–5.0 % | 3.5–3.7 % |

An earlier state of the new timing kept only 5 ms of microphone audio in hand.
In three calm turns of five minutes the microphone then ran dry twice (0.1.5:
never), so it is 10 ms now. In two of those turns the monitor's output asked for
no sound for a moment; Echo then drops what piled up meanwhile (25 ms), where
0.1.5 played it and stayed behind by that much for a while.

The same path with noise suppression and a voice (0.1.5: Feminine-style, 0.1.6:
Girl Voice), the microphone's sound replaced by a computer voice speaking:

| Measurement | 0.1.5 | 0.1.6 |
|---|---|---|
| Processor, calm PC, share of one core | 4.9 % | 2.9–3.4 % |
| Processor, all 24 threads busy half of the time (5 turns each) | 9.6–10.2 % | 7.6–12.2 % |
| Gaps, calm PC | none in 2 minutes | one in 14 minutes (a packet lost by Windows, made up for) |
| Old sound repeated by the exclusive output, in 4.5 minutes of that load | 4 times, 15 ms in all | never |

Under such a load the exclusive device's own signal that a buffer is free
sometimes comes late (three threads waiting for it wake up together, so it is
not the threads). If it is later than one buffer lasts, the device repeats old
sound. In an earlier set of turns, 4 minutes each, that happened more often: at
least 4 times (30 ms) with 0.1.5's 3 ms buffers and 6 times (95 ms) with the
5 ms used now; with 10 ms buffers never in 4.5 minutes. Echo counts it ("device
answered too late" in its log). The virtual cable does it too: in 74 minutes of
the developer's everyday use 5 times, once while these tests loaded the PC and
never while the Girl Voice was on (nothing counted it in 0.1.5, so there is no
number to compare with).

The same log says how often Windows reported a break in the microphone's sound.
With 0.1.5 that was 0.24 times an hour in everyday use (556 hours), and 3.3 times
an hour while the builds and tests for this version kept the same PC busy (24
hours). The new version had none in its first 0.6 calm hours and 7 in 1.1 busy
ones, too few to tell the two apart. It bridges such breaks; 0.1.5 left holes.

What the exclusive output got in these turns was recorded and searched for
clicks (1 ms, above 6 kHz, 15 dB louder than what is around it). The Girl Voice
had about one a minute, quiet ones: where a word began, a piece of the new voices
could start or end at once instead of fading. That is mended: none in 7 minutes
with real devices. Three speakers through all nine voices that change the pitch,
from four starting points each (168 minutes in all), leave eight such places, each
a pulse that is as sharp in the recording itself.

**Through the real virtual cable** (2026-12-31; VB-CABLE in exclusive mode, as Echo opens
it, with the PC in normal use). A separate recorder listened to CABLE Output the way call
programs do. The microphone's sound was replaced by a code that says when each sample was
recorded, so that every piece lost or repeated shows. Three turns of a minute for each
version, one after the other:

| Measurement | 0.1.5 | Now |
|---|---|---|
| Microphone → cable, average of each turn | 49.1 / 51.4 / 48.9 ms | 41.5 / 41.4 / 41.5 ms |
| Microphone → in the hands of the program that listens | 104.0 / 98.9 / 94.6 ms | 89.8 / 81.2 / 84.7 ms |
| Holes in what that program got | one, 12 ms | none |

The cable itself keeps the sound for 24 to 43 ms, another time at every start, with either
version. The one hole came about inside it; one in three minutes is too few to say that the
versions differ in this. Two men reading for a minute each, live through the realistic Girl
Voice and the cable: what came out was what Echo had put in (the difference at least 64 dB
softer than the voice), no word was missing, no piece came late, and the program got them
0.48 and 0.50 s after they had been said, with the microphone, the cable and all else in it.

### Voices (2026-12-30): 0.1.5 / 0.1.6

The speakers are six of Windows' own computer voices: David (a deep man), Mark
and Guy (men), Zira, Aria and Jenny (women); David, Mark and Zira read for
about 95 s, the other three for 13–15 s. Both versions got the same recordings
(`echo_hwtest preset-render`). Real people come after them.

**Voices that change the pitch** (average of the six speakers). Clear means
harmonics-to-noise; the recordings themselves have 11.7 dB. How far the
formants moved is what stretches the original's spectrum best onto the result's:

| Voice | Clear: 0.1.5 | Now | Formants: asked for | 0.1.5 | Now |
|---|---|---|---|---|---|
| Feminine-style, at 0.1.5's setting | 7.2 dB | 11.8 dB | +2.5 st | +2.3…+3.2 | +2.5 |
| Child-like, at 0.1.5's setting | 7.1 dB | 11.7 dB | +4.5 st | +4.6…+5.2 | +4.4…+4.5 |
| Masculine-style | 5.6 dB | 11.0 dB | −2.5 st | −2.5…−2.6 | −2.4…−2.5 |
| Deep Voice | 5.2 dB | 10.6 dB | −2.5 st | −2.4…−2.5 | −2.3…−2.5 |
| Chipmunk | 7.3 dB | 11.5 dB | +9 st | +8.7…+8.9 | +8.7…+8.8 |
| Alien, Monster, Giant: the pitch effect alone | 7.1 / 3.3 / 2.9 dB | 11.3 / 9.5 / 9.2 dB | | | |

They are 23 ms late instead of 45, and as loud as the speaker to about 1 dB,
where 0.1.5 lost 2 dB and with Giant 4. As 0.1.5 moved the formants of the first two
further than their sliders said, their presets now ask for +3 and +5, so they
sound about as before.

**The quick Girl Voice** (called Girl Voice up to the end of the next part) next to the two voices 0.1.5 has for it. Under each: the middle of
the pitch, and the length of the vocal tract the voice sounds like. Women speak
at 199 Hz on average (SD 28) and have 14–14.5 cm, men at 115 Hz (SD 21) and have
17–18 cm (sources: ARCHITECTURE.md, section 14):

| Speaker | As recorded | 0.1.5: Feminine-style | 0.1.5: Child-like | Girl Voice |
|---|---|---|---|---|
| David, a deep man | 92 Hz, 18.3 cm | 117 Hz, 15.4 cm | 132 Hz, 13.9 cm | 213 Hz, 14.5 cm |
| Mark, a man | 143 Hz, 16.8 cm | 184 Hz, 14.6 cm | 206 Hz, 13.0 cm | 212 Hz, 14.6 cm |
| Guy, a man | 147 Hz, 17.0 cm | 188 Hz, 14.6 cm | 211 Hz, 13.1 cm | 209 Hz, 14.7 cm |
| Zira, a woman | 183 Hz, 14.7 cm | 232 Hz, 12.5 cm | 260 Hz, 12.3 cm | 216 Hz, 14.3 cm |
| Aria, a woman | 194 Hz, 14.0 cm | 246 Hz, 12.5 cm | 277 Hz, 12.4 cm | 211 Hz, 14.0 cm |
| Jenny, a woman | 183 Hz, 14.8 cm | 232 Hz, 13.1 cm | 260 Hz, 12.3 cm | 214 Hz, 14.1 cm |

| Range over the speakers | The three women as recorded | 0.1.5: Feminine-style | Girl Voice |
|---|---|---|---|
| Harmonics-to-noise, the whole voice | 13.2–14.5 dB | 3.5–10.1 dB | 13.6–15.5 dB |
| the same at 0.3–1.5 kHz | 21.5–23.3 dB | 11.2–19.3 dB | 23.7–26.0 dB |
| the same at 3.5–5 kHz, where breath takes over | −0.4…+6.9 dB | −4.2…+4.2 dB | −0.4…+4.8 dB |
| First harmonic over the second | 2.5–5.7 dB | −2.4…+6.7 dB | 1.2–3.3 dB |
| How far the pitch goes up and down (two thirds of the speech) | ±2.6–3.6 st | ±2.6–4.3 st | ±2.9–3.4 st |
| One period to the next: length / level | 0.2–0.4 % / 1.6–2.9 % | 0.3–0.6 % / 2.8–5.0 % | 0.3 % / 1.8–2.8 % |
| Level of voiced sounds at 5–7.5 kHz, against 0.3–1.5 kHz | −40…−44 dB | −33…−42 dB | −35…−45 dB |

Two things remain off. From men, voiced sounds are still up to 5 dB brighter above
5 kHz than the brightest woman's; softer ones cost words (a "d" after a vowel
became a "t"). And up to 1.5 kHz the voice is 1–3 dB cleaner than the women's.

**Words**, by Windows' speech recogniser: 300 words of a rhyme test (six choices
for each) and 240 dictated words. It knows adults of average size best and fails
on smaller ones, whether they are real or not, so every recording was also
played slower, by the steps that give its vocal tract 17 to 20 cm, and the best
score counts, for the originals too:

| Right in the rhyme test / wrong when dictated | David | Mark | Zira |
|---|---|---|---|
| As recorded | 95.0 % / 19.2 % | 97.3 % / 18.8 % | 97.0 % / 21.3 % |
| 0.1.5: Feminine-style | 96.7 % / 17.5 % | 97.7 % / 26.3 % | 95.0 % / 23.8 % |
| 0.1.5: Child-like | 94.7 % / 20.4 % | 96.0 % / 27.5 % | 88.0 % / 34.2 % |
| Girl Voice | 93.7 % / 20.0 % | 94.7 % / 24.6 % | 96.0 % / 23.3 % |
| Feminine-style now | 96.7 % / 20.0 % | 97.7 % / 22.9 % | 95.7 % / 22.1 % |
| Child-like now | 96.0 % / 21.3 % | 96.3 % / 30.4 % | 87.0 % / 34.6 % |

One rhyme word is 0.3 %, and chance alone moves such a score by about 1 %.

The same rhyme words where the sound isn't clean (each at the best of three
speeds; the fan goes through Echo's noise removal first, as from a microphone):

| Right in the rhyme test: David / Mark / Zira | As recorded | 0.1.5: Feminine-style | Girl Voice |
|---|---|---|---|
| A fan, 20 dB softer than the voice | 87.7 / 88.3 / 91.3 % | 90.0 / 84.7 / 87.7 % | 87.7 / 89.3 / 88.7 % |
| A fan, 10 dB softer | 71.3 / 70.7 / 82.7 % | not measured | 70.3 / 70.7 / 79.7 % |
| A speaker 26 dB quieter | 95.0 / 97.0 / 96.7 % | not measured | 92.7 / 94.3 / 96.0 % |
| A room with half a second of echo | 57.7 / 52.7 / 59.3 % | 49.3 / 49.3 / 55.0 % | 46.7 / 48.3 / 60.3 % |

The Girl Voice stays the same voice in all of them (204–212 Hz, 13.9–15.1 cm). A
room that echoes costs more words than any voice changer, and with one the two
deeper voices lose 4 to 11 % more (chance alone moves scores this low by about
3 %): speaking close to the microphone helps.

Girl Voice is 23 ms late with its limiter (0.1.5's two voices: 45 ms), needs
about 2 s of speech to know a new speaker, and comes out within 0.5 LU as loud
as the speaker.

### The quick Girl Voice with real people (2026-12-30)

40 people reading aloud, 20 women and 20 men, 49 minutes in all: LibriSpeech
test-clean (V. Panayotov, G. Chen, D. Povey, S. Khudanpur; readers of LibriVox;
CC BY 4.0, [openslr.org/12](https://www.openslr.org/12)). They are used for
testing and are not part of Echo. Each person was heard for 20 s before the part
that counts. Medians over the readers; "typical" is where 90 % of the 20 women
are:

| | Women as recorded | typical | Men as recorded | Men, 0.1.5: Feminine-style | Men, Girl Voice | Women, Girl Voice |
|---|---|---|---|---|---|---|
| Middle of the pitch | 193 Hz | 165–212 Hz | 116 Hz | 150 Hz | 207 Hz | 210 Hz |
| Vocal tract | 15.2 cm | 14.2–15.7 cm | 16.8 cm | 14.4 cm | 14.7 cm | 14.3 cm |
| Share with a typical woman's vocal tract | 90 % | | 5 % | 60 % | 95 % | 65 % |
| Harmonics-to-noise | 11.4 dB | 8.3–16.2 dB | 9.0 dB | 5.5 dB | 13.0 dB | 13.6 dB |
| First harmonic over the second | 0.6 dB | −4.2…+8.0 dB | 0.0 dB | 0.8 dB | 2.8 dB | 1.6 dB |
| Middle of an "s" or "sh" | 4930 Hz | | 4140 Hz | | 4780 Hz | 4990 Hz |
| Words wrong when dictated | 32.9 % | | 29.1 % | 30.6 % | 32.9 % | 36.7 % |
| Taken for a woman, share of the readers | 100 % | | 0 % | 45 % | 100 % | 100 % |

*Taken for a woman*: by a small neural network that learned women's and men's
voices from 32 of the 40 readers and judged the other 8, in turn.
*Words*: Windows' recogniser, as above. For all 40 readers it gets 31.0 % wrong
as recorded, 37.1 % with 0.1.5's voice and 34.8 % with the Girl Voice (2.3 fewer
of 100 than 0.1.5; 95 % range 0.2 to 4.4). Women are much clearer than with
0.1.5 (6.7 fewer), men a little less clear (2.3 more, within chance): 0.1.5 leaves
them at a man's pitch. None of five parts of the Girl Voice, switched off one at a
time, was to blame for the words that are lost.

**What real people showed, and what was changed for it** ("before" is the Girl
Voice as it was until then):

* One man's microphone rings around 4 kHz (23 dB more than the other men have
  there), which passed for a tiny vocal tract; 96 % of his words are wrong as
  recorded. Echo now evens out what a microphone adds or lacks, and 29 % are left.
  Five odd microphones, simulated, two sentences from each reader:

  | Microphone | How far its colour still changes the voice: before | Now | Words wrong: before | Now | Men taken for women now |
  |---|---|---|---|---|---|
  | rings at 3.3 kHz (+16 dB) | 6.8 dB | 3.5 dB | 45.9 % | 37.6 % | 95 % |
  | dull (−14 dB at 4 kHz) | 8.4 dB | 5.5 dB | 36.5 % | 37.6 % | 100 % |
  | thin (−18 dB at 200 Hz) | 5.2 dB | 3.3 dB | 37.5 % | 37.7 % | 100 % |
  | telephone (350–3200 Hz) | 5.6 dB | 2.4 dB | 75.0 % | 72.6 % | 90 % |
  | boomy (+12 dB below 150 Hz) | 2.7 dB | 2.3 dB | 38.7 % | 38.5 % | 100 % |

  (Only the ringing one's words differ by more than chance. As recorded, 59.6 % of
  them are wrong.)
* In a "z" or "v" the hiss hid the voice, so a man's own deep pitch was left in
  45 % of such moments; now it is heard under the hiss, and 32 % are left. Jumps
  to another octave: 0.30 a second before, 0.19 now.
* An "s" with a whistle in it was taken for a very high voice and clicked. Clicks
  louder than −40 dB of the speech, the recordings' own (0.9 a minute) included:
  87 a minute in 0.1.5, 7.8 before, 1.1 now.
* The first harmonic was stronger than most women's. Weaker, it leaves one more
  of 100 of the women's words clear.

**Noise and rooms**, two sentences from each reader, with recorded noises and
rooms:

| | Men taken for women: 0.1.5 | Now | Words wrong as recorded | 0.1.5 | Now |
|---|---|---|---|---|---|
| Noise 15 dB softer than the voice | 60 % | 100 % | 67.6 % | 68.1 % | 64.8 % |
| Noise 5 dB softer | 45 % | 85 % | 83.8 % | 85.1 % | 85.6 % |
| A room that echoes | 65 % | 100 % | 61.4 % | 67.6 % | 66.7 % |

Noise and echo cost far more words than the voice does (without them 33.8 % are
wrong as recorded).

**Real or processed?** A second small network learned to tell real recordings of
women from processed ones and, again, judged only readers it had never heard.
Every processed voice had the pitch and size of a real woman, and noise was added
to all, so that neither gives anything away. How often it took 1.2 s of sound for a
real recording of a woman (average of three runs, which differ by up to 6; 50 % if
there is nothing to tell them by):

| | From women | From men |
|---|---|---|
| 0.1.5: Feminine-style | 32 % | 8 % |
| Feminine-style now | 54 % | 9 % |
| Girl Voice | 39 % | 34 % |
| The trained voice below | 9 % | 2 % |
| The mix below | 10 % | 9 % |

So the Girl Voice made of a man is taken for a real woman four times as often as
0.1.5's, but the network still notices something in most of it.

**A trained voice** was tried as well: Beatrice 2 (2.0.0-rc.0, MIT licence), a
network trained on Japanese speech and 200 English voices, with an engine written
for it (not part of Echo). It is 40 ms late, needs 5–10 % of one core, gets
45.9 % of the 40 readers' words wrong (Girl Voice 34.8 %) and is taken for
processed far more often, so it is not part of Echo (a listener hears it
differently, see below). A mix of the two (the trained voice's sound, moved by the
Girl Voice's articulation) gets only 30.0 % wrong of two sentences from each reader
(Girl Voice 35.5 %, as recorded 33.8 %; 95 % range of the gain over the Girl Voice
2.1 to 8.9), but sounds processed to the network, too.

**One listener, blind.** The developer took two tests with headphones. First single
clips of about 5 s in random order: a real recording of a woman, or made by Echo?
Taken for real:

| | First test | Second test |
|---|---|---|
| Real women | 8 of 8 | 4 of 6 |
| Girl Voice, from men | 0 of 8 | 0 of 3 |
| Girl Voice, from women | | 0 of 3 |
| The trained voice, from men | | 1 of 4 |
| The mix, from men | | 0 of 4 |

Then the same sentence in two versions: which one sounds more like a real woman?

| | First test | Second test |
|---|---|---|
| The trained voice, the Girl Voice, no difference | 4, 1, 1 | 4, 0, 0 |
| The mix, the Girl Voice, no difference | 3, 1, 2 | 3, 1, 0 |

So none of these passes for a real recording; the shares in the table of the network
only say which version of the Girl Voice is closer. The versions with the trained
voice in them sound more real than the Girl Voice, 14 to 3 in both tests (chance
alone does that once in 80 times), the opposite of what the network says. The words
the listener chose for the Girl Voice were "robotic" in 5 of 6 clips, also when it
was made of women: the processing gives it away, not the way men speak. In the
first test the clips made by Echo had a little sound above 8 kHz, where the
recordings have none, which may have helped; in the second one all clips had the same
range, loudness and room noise.

That is why Echo got a second Girl Voice, the realistic one.

### The realistic Girl Voice (2026-12-31)

A neural network on the graphics card (ARCHITECTURE.md, section 13), here with all six
women in turn, in pieces of 160 ms as in the app, on an NVIDIA RTX 5070 Ti Laptop GPU.

**The same 40 people reading aloud**, next to 0.1.5 and the quick voice (medians over
the readers; 0.1.5 is its Feminine-style):

| | Women as recorded | Men as recorded | Men: 0.1.5 | quick | **realistic** | Women: 0.1.5 | quick | **realistic** |
|---|---|---|---|---|---|---|---|---|
| How natural, 1 to 5 | 4.08 | 4.15 | 1.50 | 3.05 | **4.33** | 1.41 | 3.60 | **4.36** |
| Taken for a woman, share of all 1.2 s pieces | 92 % | 5 % | 48 % | 97 % | **100 %** | 95 % | 99 % | **100 %** |
| Words wrong when dictated | 32.9 % | 29.1 % | 30.6 % | 32.9 % | **27.8 %** | 43.4 % | 36.7 % | **28.5 %** |
| Middle of the pitch | 193 Hz | 116 Hz | 150 Hz | 207 Hz | **192 Hz** | 245 Hz | 210 Hz | **198 Hz** |
| the same, share of the readers with a typical woman's | 90 % | 0 % | 15 % | 80 % | **90 %** | 5 % | 50 % | **80 %** |
| Vocal tract | 15.2 cm | 16.8 cm | 14.4 cm | 14.7 cm | **15.5 cm** | 13.0 cm | 14.3 cm | **15.2 cm** |
| the same, share with a typical woman's | 90 % | 5 % | 60 % | 95 % | **80 %** | 0 % | 65 % | **95 %** |
| Harmonics-to-noise | 11.4 dB | 9.0 dB | 5.5 dB | 13.0 dB | **12.6 dB** | 8.1 dB | 13.6 dB | **13.1 dB** |
| First harmonic over the second | 0.6 dB | 0.0 dB | 0.8 dB | 2.8 dB | **−1.9 dB** | 1.7 dB | 1.6 dB | **−1.4 dB** |

*How natural*: UTMOS22, a network trained on people's ratings of synthetic and converted
speech, over three sentences from each reader. It chose as the listener above did in 14 of
those 17 pairs. The realistic voice even gets a little more than the recordings (+0.17 ± 0.04
for the men, +0.27 ± 0.04 for the women, one standard error). That doesn't make it more real
than a person: the recordings come with their rooms and microphones, and it doesn't. *Words*:
for all 40 readers 28.2 % are wrong; that is 9.0 of 100 fewer than with 0.1.5's voice (95 %
range 6.2 to 11.9), 6.7 fewer than with the quick one (4.7 to 8.7) and 2.9 fewer than as
recorded (7.0 fewer to 0.1 more). Its words come out in time with the recording (within 5 ms once the
delay is taken off) and as loud (+0.1 dB, −1.6 to +1.6). The melody is mostly the speaker's:
compared every 10 ms it goes along with theirs at 0.87 (1 = exactly; the quick voice 0.96),
from men 0.8 times as far up and down.

**One listener, blind.** The developer took two more tests, single clips again; the made
ones all came from men. In the third test the live clips came from the lab's version of the
day before, each in another voice. The fourth is about the finished voice, made by Echo's own
effect: ten men, all six women in turn, next to ten real women. Taken for a real recording of
a woman:

| | Third test | Fourth test |
|---|---|---|
| Real women | 7 of 8 | 6 of 10 |
| **The realistic Girl Voice, live** | 4 of 6 | **7 of 10** |
| The same network on a whole recording, as published | 6 of 6 | |
| RVC's own base voices, blended to new women, live | 0 of 6 | |

So the listener could not tell the finished voice from real women: 9 of the 20 answers were
right, and guessing gets 10. The quick voice passed in none of 14 clips (chance: 3 in 10,000).
The three that did not pass, in three different voices, were called "unclear words" twice and
"robotic" once; the four real women, "robotic" three times and "just a feeling" once. Real
women had passed in 19 of 22 clips of the tests before. That they did less often this time
may be because nothing stood out as made any more, or chance (17 in 100).

What this doesn't show: it is one listener and 20 clips, and somebody who is right about
two clips of three would do that badly once in 27 tests. They were people reading aloud, 4 to
8 s each. All clips had the same loudness, the same faint room noise and nothing above 8 kHz,
where the recordings end and the Girl Voice doesn't; recordings of women with more noise than
that were left out.

**Above 8 kHz**, where that test had nothing to hear, five of the six women turned out to have
next to nothing. That matters: how natural listeners found speech, on a scale from 1 to 10,
fell from nearly 8 to about 5.5 when it ended at 7 instead of 10.9 kHz, while what is above
10.9 kHz did little (Moore and Tan 2003, as reported by [Monson and others
2014](https://www.frontiersin.org/articles/10.3389/fpsyg.2014.00587/full)). The cause was one
band of their examples, now put right (ARCHITECTURE.md, section 13). How strong 8 to 11.5 kHz
is against 4 to 8 kHz, medians over the same 40 readers:

| | Hissing sounds: before | **now** | All other sounds: before | **now** |
|---|---|---|---|---|
| Mia | −27 dB | **−10 dB** | −23 dB | **−16 dB** |
| Chloe | −31 dB | **−12 dB** | −31 dB | **−16 dB** |
| Ella (not changed) | −14 dB | **−14 dB** | −15 dB | **−15 dB** |
| Ruby | −23 dB | **−11 dB** | −23 dB | **−17 dB** |
| Nora | −30 dB | **−12 dB** | −31 dB | **−16 dB** |
| Lena | −32 dB | **−15 dB** | −31 dB | **−17 dB** |

Windows' natural computer voices Jenny, Guy and Aria, which go on above 8 kHz, have −10 and
−17 dB in hissing sounds and −14 to −18 dB in all others. The highs go along with the sound of
4 to 8 kHz at 0.90 (1 = exactly; theirs at 0.74 to 0.81), no single tone sticks out, pauses
stay silent, and they are as strong at the end of a reading as at its start (−0.2 ± 0.3 dB).
Up to 6.4 kHz the voice's balance is the same as before to 0.2 dB, and it is judged as natural
as before (4.37 and 4.35). Of 100 words 0.6 more are wrong (95 % range 0.0 to 1.1; 0.3 when
both are compared without what is above 7 kHz, which is within chance). Whether the voice
sounds more real with its highs is for ears to say: the judge hears only up to 8 kHz.

**The first live try: static, and words without their ends.** The developer talked through the
voice for some minutes, with a soft microphone and Echo's noise removal in front, and heard
static in the background and words that weren't said to their end, mostly at the end of a
sentence: "good" sounded like "goo". The tests above hadn't shown either. Their recordings are
louder and have a room's noise in their own pauses, and the judge of naturalness hardly minds.
So the ends of 182 phrases of the same readers were made 25 dB softer and sent through the
developer's own noise removal settings and the voice:

| | As recorded | As first tried | **Now** |
|---|---|---|---|
| The burst that ends a phrase is missing (of a "t", "d" or "k", mostly) | 2.2 % | 26.9 % | **11.0 %** |
| The last syllable is missing | | 9.9 % | **3.3 %** |
| Any syllable is missing | | 3.1 % | **1.4 %** |
| Hiss in the gaps between words, against the voice | | −47 dB | **−65 dB** |
| Hiss right after the last sound | | −45 dB | **−81 dB** |
| A crackle where the voice falls silent | | after 93 % of the phrases, at −27 dB | **after 1 %, at −83 dB** |

(A burst is missing when it is 15 dB weaker than recorded or doesn't stand out any more, a
syllable when it is 12 dB weaker. Hiss as loud as it is to the ear.)

And 150 words that differ only in their last sound ("The word is pat, pad, pan, path, pack,
pass"), said by three computer voices, just as soft and through the same settings. Windows'
recogniser picks one of the six; guessing would get 17 %:

| Right | David | Mark | Zira | All | "d" wrong |
|---|---|---|---|---|---|
| The speaker behind noise removal | 91.3 % | 95.3 % | 93.3 % | 93.3 % | 4 of 33 |
| The voice, as first tried | 76.7 % | 80.0 % | 82.7 % | 79.8 % | 11 of 33 |
| **The voice now** | 88.7 % | 93.3 % | 93.3 % | **91.8 %** | 5 of 33 |

What it was:

* *A key that was a "d".* Typing & click removal ends a word's hold at any sudden jump, and the
  burst of a "d", "t" or "k" after its short silence is one. Of 479 such bursts at the ends of
  phrases 15.0 % were missing behind noise removal, now 6.9 % (2.1 % as recorded; where the word
  is known, 9 and 2 of 29 "t", 4 and 0 of 7 "k", 2 and 0 of 17 "d"). Keys go as before.
* *The very soft, said softer still.* The network does that by itself: 6.9 % of last syllables
  were 12 dB or more too soft. They are lifted now.
* *A mistake.* The last hundredth of a second before the voice fell silent didn't get the
  speaker's loudness, so it came as loud as the network speaks: 25 dB too loud for somebody
  that soft.
* *A hiss of its own*, copied from the examples. It is turned down where nobody speaks.
* *A soft microphone.* The faint noise under all the networks hear wasn't faint beside it.

One more came up on the way: after a breath, the first word could be a burst. In the first 3 s
of 7 of the 40 readings the voice was 6 dB or more louder than the reader, 17 at worst; now in
2 of them, by 7 at most.

The 40 readings themselves, louder than that and with no noise removal in front: 0.7 instead
of 1.2 % of all syllables are missing, 5.3 instead of 6.9 % of the last ones of a phrase, 14.0
instead of 18.0 % of the bursts that end one; the hiss in pauses of 0.1 s or more is at −58
instead of −50 dB. The words are as clear as before (28.2 and 28.0 % wrong), and it is judged
as natural (4.34 and 4.37 over three sentences from each reader, 4.34 and 4.32 over the first
two of each, made with less speech before them).

What is soft is lifted in quiet only. The first version did it everywhere, and in noise 15 dB
softer than the voice, without noise removal, that made the voice's gaps 3 dB louder and the
judge gave it 3.97 instead of 4.04. Now it gets 4.05.

A microphone that hisses by itself, 22 dB below the voice, sets a limit: 37 % of those bursts
don't stand out from its hiss to begin with. Noise removal brings some back (24 % are missing
behind it, 28 % before), and the voice misses 29 % (30 before). The rest is mended there, too:
6.0 instead of 11.0 % of last syllables are missing, and the hiss between words is at −77
instead of −47 dB. So the closer the microphone, the clearer the ends of words.

What didn't help, or cost too much: taking the noise out of the whole example and not only its
pauses (11 dB less hiss, but 32 instead of 26 % of the words wrong; the judge of naturalness
gave 4.32 to both, so words have to be counted, too), a longer look-ahead, eight steps instead
of three (1 point more bursts for half as much work again), and the speaker's own consonants
put in where the voice left one out (1 to 2 points).

**The next live try.** With all of that mended the developer talked through the voice for 24
minutes and tried all six women, and it sounded good to them. By Echo's log a piece took the
card 19 to 22 ms all along and the voice never had to give way to the quick one. Once Windows
reported a break in the microphone's and the headphones' sound at the same moment, and Echo
covered the gaps.

**Singing** isn't for the Girl Voice. Six readings (three men, three women, 77 s) were made into
songs of 100 notes over an octave and sent through the voices. How far the notes came out from
where they belong, with the voice's own constant distance to the singer taken off:

| | Half of the notes are off by more than | Within a quarter tone | A semitone or more off |
|---|---|---|---|
| The songs themselves | 1 cent | 100 % | 0 % |
| Girl Voice, realistic: men / women | 123 / 107 cents | 23 / 15 % | 58 / 59 % |
| Girl Voice, quick: men / women | 35 / 102 cents | 57 / 30 % | 24 / 50 % |
| **Feminine-style Voice** | **1 cent** | **100 %** | **0 %** |

The network makes a melody of its own: it goes up and down with the singer's (correlation 0.70
and 0.79), but single notes are up to an octave away. The quick voice goes by the middle of the
speaker's pitch, and a song moves that. So Echo says to take Feminine-style Voice, which is
always the same four semitones higher, when a Girl Voice is on together with Studio Singer or
pitch correction.

**Live, and beside a game.** A recording in real time instead of a microphone. The game is a
stand-in: a program with its window in front, as a game has, whose pictures cost the graphics
card a fixed time: 10 ms, limited to 60 pictures a second; 15 ms without a limit, so that it
takes all the card has; or 34 ms, far too much for the card (two to four runs of 20 s of
speech each):

| | Nothing else | Game limited to 60 | Game that takes all | Game far too heavy |
|---|---|---|---|---|
| Heard after | 0.42–0.46 s | 0.45–0.47 s | 0.64–0.66 s | 0.67–0.71 s |
| A piece takes, of the time it has | 13 % | 23 % | 54 % | 63 % |
| Speech that came too late (the quick voice stands in) | none | none | none | 0.01 s in 80 s |
| The game's pictures a second | | 60 of 60 | 59, 64 without the voice | 27, 29 without |

Windows gives most of the card to the program whose window is in front. When that is a third
one and the game goes on at full speed behind it, the voice gets less: beside the game that
takes all it was heard after 0.79–0.84 s, still without a gap (one of three starts needed a
second try, 9 s later); beside the one far too heavy it couldn't keep up, and the quick voice
stood in for as long as that lasted (two runs of two). The game limited to 60 made no
difference. With the voice's own window in front a piece took 48 ms instead of 134. Going from
one window to the next four times in a minute cost 0.13 s, filled by the quick voice.

| | |
|---|---|
| Graphics card busy | 10–12 % while somebody speaks, 0 in pauses |
| Its memory | 1.04 GB |
| The PC's memory | 0.95 GB, 2.0 GB for a moment while it loads; 1.0 to 1.5 GB once the voice has been changed a few times, and no more after 90 changes (see *Memory over time*) |
| Processor | 4 % of one core |
| From picking the voice to hearing it | 5 s, another woman 1.6 s (the quick voice meanwhile) |
| The audio thread, of a 10 ms block | 0.10–0.12 ms as a rule, 0.6 ms at most |

In Echo's whole engine, with the headphones as the clock (`echo_hwtest girlvoice`, three runs of
a minute, the last with all that is said above mended), every word was heard 0.41 to 0.43 s
after it was said, none was missing, no block came late and nothing dropped out.

**A weak card.** The same PC has a second one, the graphics built into its processor (Intel).
A piece takes it 0.2 s, ten times as long, so pieces are 320 ms there. A minute of a man
reading, live, was heard after 0.77 s, none of its 171 pieces too late, for 62 % of the chip's
time (with five steps of the flow it couldn't keep up); getting ready takes 14 to 19 s. This
chip falls asleep half a second into a pause and lets new work wait for up to half a second
then: before Echo kept it awake in short pauses, the quick voice stood in after three or four
of them a minute. The other card takes 19 ms for a piece however long the pause was.

**A card that stops answering.** In two of about twenty starts this weak chip hung while the
voice was loading, and Windows restarted it (the picture may flicker then). The other card never
did in hundreds. The voice used to give up at the first error while it loaded; now it tries three
times, like it did before when it was already running, and if that doesn't help it says so in
plain words. Tried by taking the NVIDIA card away from the program on purpose
(`ID3D12Device5::RemoveDevice`), once while the voice loaded and once in mid-speech: both times
it was back by itself within 7 s, with the quick voice meanwhile. Not tried again on the Intel
chip.

**The same network?** Echo builds it itself from the published weights. Fed with the same
input, every part agrees with the published program to 1 part in 100,000. On the card it runs
in half precision: the sound is then 5.5 % off and the other parts 0.3 % at most, and 285 of
300 sound units are the same.

**Noise and rooms**, two sentences from each of the 40 readers, with the same recorded noises
and rooms as for the quick voice:

| | How natural: as recorded | **realistic** | Words wrong: as recorded | 0.1.5 | quick | **realistic** | Men taken for women: 0.1.5 | quick | **realistic** |
|---|---|---|---|---|---|---|---|---|---|
| Clean | 4.11 | **4.34** | 33.8 % | 41.5 % | 35.5 % | **26.9 %** | 45 % | 100 % | **100 %** |
| Noise 15 dB softer than the voice | 2.68 | **4.05** | 67.6 % | 68.1 % | 64.8 % | **36.0 %** | 60 % | 100 % | **100 %** |
| Noise 5 dB softer | 1.64 | **3.39** | 83.8 % | 85.1 % | 85.6 % | **53.2 %** | 45 % | 85 % | **100 %** |
| A room that echoes | 2.63 | **4.28** | 61.4 % | 67.6 % | 66.7 % | **31.9 %** | 65 % | 100 % | **100 %** |

It says everything anew, without the noise and the room, so it is far clearer than the
microphone (32, 31 and 30 of 100 words fewer are wrong; 95 % ranges 26 to 38, 25 to 37 and 23
to 36).

Echo's own noise removal, on by default for microphones, sits in front of this voice. Through
it the voice sounds cleaner in noise (4.20 instead of 4.05, and 3.71 instead of 3.39; clean
speech the same), but more words are wrong: 40.4 instead of 36.0 % (95 % range of the
difference 1.4 to 7.6) and 62.4 instead of 53.2 % (4.9 to 14.0; clean 27.4 and 26.9 %, within
chance). It stays on, because it also keeps noise out of the pauses; in a noisy place the words
are clearer without it.

**Pauses and other people.** A fan at −50 to −32 dBFS, typing, breathing and silence come out as
silence (−120 dBFS). The speech detector takes constant noise for speech in 0 % of the time
up to −45 dBFS, 0.3 % at −38, 3 % at −26 and 12 % at −20 dBFS, and lets 99 to 96 % of speech
through up to −32 dBFS of noise (93 and 86 % at −26 and −20). People talking in the
background, 15, 25 and 35 dB softer than the speaker, are heard at −30, −40 and −49 dBFS in
their loudest second: they become the same woman, so a headset or a close microphone helps.

**What was chosen by measuring**, on sentences of twelve men with speech before them (how
natural, ± one standard error of the difference):

| | |
|---|---|
| Pieces of 80, 120, 160, 240, 320 ms | 4.11, 4.11, 4.17, 4.23, 4.23: 160 ms, longer ones where the card is busy |
| 200 ms of what follows, or 120 to 160 ms | 0.07 to 0.09 less with less |
| A piece lined up with the end of the last one, by up to 2 ms | 0.09 ± 0.02 more (forty sentences), and the voice no longer dips by 0.7 dB where pieces meet |
| The example worked out once and kept on the card | −0.07 ± 0.05, for less than half of the card's work |
| 2, 3, 5 or 8 steps of the flow (forty sentences) | 4.20, 4.28, 4.24, 4.26, each ± 0.02 against five steps |
| A piece as one job for the card instead of six | 19 to 20 ms instead of 20 to 23; beside the game that takes all, with another window in front, it needs 66 instead of 72 % of its time (three runs each, in turn), and never gave up where six did in two of three. Loading takes 1 s longer |
| 3 steps or 5, all 40 readers | the same (4.35 and 4.35; words wrong 27.4 and 27.9 %, within chance) and as lively: 3 steps, for two thirds of the work |
| Guidance of 0.25, 0.4, 0.55, 0.7 (forty sentences) | 4.28, 4.28, 4.27, 4.08. Without any, which would halve the work of the flow, 0.05 ± 0.02 less |
| Loudness that follows the speaker all the time, or only where they are much softer or shout | −0.15 ± 0.04 all the time, −0.01 ± 0.01 as it is now |

One piece took 105 ms of the card's time in the first version that ran, 19 ms now.

**Not known yet:**

* How natural it sounds to more than one person.
* How it does with laughing and shouting. Talking freely into a microphone was tried by one
  person, singing with the songs above.
* How it runs on other graphics cards than these two, AMD's most of all, and beside real
  games: the one here is a stand-in.

### Memory over time (2026-12-31)

Is anything left behind? The same thing was done again and again, and what was in use (asked
for and not given back, `HeapSummary`) compared to the kilobyte. What Windows shows for a
program can't tell: it keeps returned memory at hand, up to 0.7 GB after a voice was loaded.

| Done again and again | How often | What stays |
|---|---|---|
| One of the 35 ready-made voices after another, with sound going through | 4,200 changes | nothing: 11.47 MB in use after the 75th time round and after the 120th, to the kilobyte (before that the log fills up to its 2000 lines, 0.2 MB) |
| The realistic Girl Voice speaks | 22 minutes of speech in one go | nothing: 241,305 KB in use at the start, 241,293 KB at the end, never more than 43 KB above the start; the card's memory the same throughout (1029 MB) |
| Another woman | 90 times | 60 KB on the card each time, until the voice is let go, and 7 KB of the PC's memory |
| The voice loaded and let go | 31 times | 5 KB each time, and 8 handles (Windows allows 16 million) |
| The card taken away from it, and back by itself | 7 times | the card's memory the same each time; 8 handles |
| The installed Echo with no voice on, noise removal running | 34 minutes | 86.7 MB at first, 87.3 MB at the end (all that Windows shows) |

The small rests in the middle aren't Echo's: loading and changing the voice on the processor
leaves nothing (0.01 KB). A plain Direct3D 12 program that makes and lets go a command queue,
while its device stays, loses the same 20 KB of the card's memory every time, and a change of
voice needs three; the card gets them back with the device, a minute after the voice was
switched off. The handles, a timer and a semaphore for every thread that built a network, come
with ONNX Runtime on DirectML; plain Direct3D 12 leaves none.

**Left out:** asking Windows to take back what it keeps at hand (`HeapOptimizeResources`).
It gives back up to 0.5 GB at once, but other threads then wait for memory for up to 11 ms
(small blocks) or 31 ms (large ones), which could be heard. Windows takes much of it back by
itself within seconds, and can move the rest out of the PC's memory when something else needs
the room.

## 7. Installer

2026-10-12: `Echo-0.1.0-setup-win64.exe` (8.6 MB) was run
silently as a normal user (`/VERYSILENT /SUPPRESSMSGBOXES /CURRENTUSER
/DIR=<scratch folder>`): exit code 0 after 2.9 s, no elevation prompt; Echo.exe,
the 16 built-in sounds with their credits, 33 presets, the documentation and the
ONNX Runtime script were installed, and no ONNX Runtime or drivers. The installed
`Echo.exe` started and rendered all 33 snapshot pages (the AI voice panel offering
Install the AI engine, as nothing AI is bundled), then exited cleanly. The silent
uninstall (exit code 0) removed the program folder entirely. This run happened
inside the Claude app, whose app isolation keeps Start-menu shortcuts and the
uninstall entry out of the real user profile, so those two were checked only in
the earlier run (2026-10-09: created on install, removed on uninstall, and the
user's settings kept; the "also delete settings?" question defaults to No).

2026-12-31, over the version before it: an installer with the Girl Voice (9.4 MB)
was run silently on top of an installed 0.1.5, which had been closed first. Exit
code 0 after about 1 s, nothing wrong in its log; all 72 files were the same as in
the build, the settings were kept, the Start-menu and desktop icons were renewed,
and Echo started from the desktop icon.

2027-01-01, 0.1.6 (9.4 MB): installed silently into an empty folder in 2.4 s, all 72 files
as in the build; Echo started from there and from the unpacked portable zip with a new
profile, the Girl Voice offering its download; the uninstaller left nothing behind.

## Not tested (and why)

* **Other PCs** — everything above ran on one laptop (Windows 11, Realtek
  audio, a Blue Snowball USB microphone, an NVIDIA RTX 5070 Ti Laptop GPU with
  Intel graphics). Not yet tried: Windows 10, USB and Bluetooth headsets,
  other sound cards, AMD graphics for AI voices (Intel's only with the realistic
  Girl Voice, section 6).
* **Selecting the virtual microphone inside Discord/OBS** — not automated;
  the cable's recording side that those apps read was verified directly
  (`echo_hwtest virtualmic`). In real use (Roblox voice chat) other players
  heard the voice effects, and Chrome routed into the mic arrived unchanged
  (measured against Chrome's own audio: within 0.00 dB in every band).
* **VB-CABLE's installer through Echo's Install VB-CABLE button** — the
  download, checksum and unpacking were run; VB-Audio's installer itself was
  not, because VB-CABLE was already installed on the test PC.
* **Exclusive mode, low-latency shared mode** — implemented with automatic
  fallback. Measured (`echo_hwtest loopback-probe`): a tone played in shared
  mode reached process loopback (what Discord's screen share uses), the same
  tone in exclusive mode did not (on a monitor's audio output, and again on
  VB-CABLE's CABLE Input: −70.0 dBFS shared, nothing exclusive). Exclusive
  mode into CABLE Input: 0 of 1993 10-ms frames lost in 20 s, twice (shared:
  0 and 1). Switching the cable between the modes while the old stream is
  still closing (`echo_hwtest exclusive-handover`, 3 rounds each way):
  exclusive → shared failed every time before (device in use), now opens
  within 0.1 s; shared → exclusive works either way. Low-latency shared mode
  was not exercised.
* **Physical unplug/replug, sleep/resume, changing the Windows default device
  by hand** — logic tested with fake devices only. (Windows shutting down
  while Echo runs was checked for real: no "did not close normally" message
  afterwards.)
* **Thread sanitizer** — not available on Windows.
* **Echo cancellation with real speakers** — verified with simulated room echo
  and through the engine with fake devices; not yet with a physical speaker/
  microphone pair (needs someone speaking while audio plays aloud).
* **How RVC voices sound, formally** — the numbers above are measured, and the
  developer used a real RVC voice in voice chat; there was no listening test
  with several people. A network trained on people's ratings of synthetic speech
  (UTMOS22) says 3.8 to 3.9 of 5 for one voice, and 4.1 for the recordings that
  went in (0.1.5: 3.2 to 3.7; AI_VOICE.md has every Quality step).
* **How natural the Girl Voices sound to more than one person**: see the end of
  section 6.
* **Interactive UI flows** (clicking every control) — no UI automation
  framework; covered by reviewing snapshots and manual runs.
* **Installing for all users (administrator mode)** — only the per-user installs
  above were run.

# AI voices

Echo has two kinds of AI voice. Both are made on this PC, in real time, and both
are optional: the regular voice changer never needs them.

* **The realistic Girl Voice**, Echo's own: whoever speaks is heard as a young woman.
* **RVC voices**: voice models made with the RVC WebUI or Applio that you add yourself.

## The realistic Girl Voice

1. In Echo: **Voices > Girl Voice**, style **Realistic**, **Download** (1 GB, once; with
   the AI engine, ONNX Runtime, if that isn't there yet).
2. Pick a **Voice**: Mia, Chloe, Ella, Ruby, Nora or Lena.
3. Talk normally. Your words, your timing and most of your melody stay; there is no
   need to raise your voice. It doesn't have to learn yours first, and keeps nothing of it.

* **It needs** a graphics card with DirectX 12 and about 1 GB of its memory free, and
  1 to 1.5 GB of the PC's memory. On the PC it was made on (NVIDIA RTX 5070 Ti Laptop
  GPU) you are heard 0.42–0.46 s after you speak; the card is busy for a tenth of the
  time while you speak and rests while nobody does; the processor has 4 % of one core
  to do. The weak graphics built into the same PC's processor (Intel) take ten times
  as long and still keep up: you are heard after 0.77 s. Where a card can't, Echo
  notices that and stays with the quick voice. AMD's cards were not tried.
* **Beside a game** both share the card. When the game leaves the card some time (a
  limit of 60 pictures a second, 10 ms of work each), the voice was heard after
  0.45 s and the game kept its 60. When it takes all it can get, the voice was heard
  after 0.65 s, and the game made 59 pictures a second instead of 64. So for a short
  delay limit the game's frame rate a little below what the PC can do. With another
  window in front, while such a game goes on behind it, the voice gets less of the
  card and comes after 0.8 s, or the quick one stands in.
* While it loads, or if the graphics card is busy, you have the **quick** Girl Voice
  (style **Quick** gives you that one all the time): made by signal processing,
  heard almost at once, but less like a real woman. Your own voice is never heard.

**What it is.** Chatterbox's voice converter by Resemble AI (MIT license), a neural
network that says what it hears again in another voice. It was made for finished
recordings. Echo builds it from the published weights and runs it on short pieces
of live speech; how is in ARCHITECTURE.md, section 13. The file comes from Hugging
Face, pinned to one version, and is kept only if its size and SHA-256
(`2b78103c…61d4e`) match. It is kept as `%APPDATA%\Echo\ai\chatterbox-s3gen.safetensors`.

**The women don't exist.** The converter knows a voice by 192 numbers (its voice
print) and some seconds of example. 48 prints were mixed at random, each from three to five
women who read aloud for LibriSpeech (CC BY 4.0), no one with more than half; for the
example the converter said a sentence with the mixed print. The six in Echo were picked
to differ from each other, from those that passed for real when the network was first tried
out blind (two of them live, four from a finished recording). None is meant to sound like
anyone; `voices\CREDITS.txt` next to Echo.exe names the source.

**No watermark.** Resemble AI's own program marks everything it makes with an
inaudible watermark. That is a separate network, and Echo doesn't have it. If it matters that people
know the voice is made by a computer, tell them. Never use a voice to deceive or harm someone.

**How real it sounds.** The developer judged single clips of a few seconds, blind and in
random order: a real recording of a woman, or made? The made ones were men, changed live.
**The finished voice passed for real in 7 of 10 clips, real women in 6 of 10**: they couldn't
tell the two apart. What gave the other three away was words that weren't clear (twice) and a
robotic sound (once). In the tests before, the quick Girl Voice passed in none of 14 clips and
women's voices of the RVC kind in none of 6. That is one listener, few clips, and people
reading aloud. In a first live try with a soft microphone they heard static, and words
without their last sound. Both were mended, and when they talked through it again, for 24
minutes, it sounded good to them.

40 people reading aloud (20 men, 20 women, 72 minutes) through what Echo offers:

| | How natural (1 to 5) | Taken for a woman, the men | Pitch and vocal tract, the men | Words wrong |
|---|---|---|---|---|
| As recorded | 4.12 | 0 % | 116 Hz, 16.8 cm | 31.0 % |
| Echo 0.1.5, Feminine-style | 1.46 | 45 % | 150 Hz, 14.4 cm | 37.1 % |
| Girl Voice, quick | 3.32 | 100 % | 207 Hz, 14.7 cm | 34.8 % |
| **Girl Voice, realistic** | **4.34** | **100 %** | 192 Hz, 15.5 cm | **28.2 %** |
| The 20 women, as recorded | 4.08 | (100 %) | 193 Hz, 15.2 cm | 32.9 % |

*Natural*: by a network trained on people's ratings of synthetic speech (UTMOS22); it
can't tell whether something would pass for real. *Words*: by Windows' speech recogniser,
which has trouble with these recordings as they are. How all of this was measured, and
more of it, is in TESTING.md, section 6.

**Noise and rooms** don't come through: it says everything anew, without them, so it is
clearer than the microphone. With noise 15 dB softer than the voice the recogniser gets
36 % of the words wrong, as recorded 68 %; in a room that echoes 32 %, as recorded 61 %.

What it can't do:

* It is always heard later than you speak, because it needs to hear how a sound goes on.
* It gets some words wrong that a listener would have understood from you.
* It can't tell you from other people. If they are loud enough, they are heard as the same
  woman.
* It can't sing: it makes a melody of its own, and most notes come out a semitone or more
  off. The quick style doesn't stay on a tune either. For singing take **Feminine-style
  Voice**, on its own or together with Studio Singer.
* Laughing and shouting were not tested.

## RVC voices: add one

1. In Echo: **Voices > AI voice > Set up AI voice > Open the voices folder**.
2. Put the voice in it: the folder you downloaded, as it is, or just the
   voice's **.pth** file (and its **.index** file, if it has one).
3. Click **Rescan**, then **Use on mic**.

Echo looks through each folder and its subfolders (four levels), so the usual
download layouts work, e.g. RVC's own `weights\<name>.pth` with
`logs\<name>\added_….index`:

* Every .pth that is a voice model becomes a voice; training checkpoints
  (`G_…` and `D_…` files) and other .pth files are skipped.
* Each voice gets the .index that fits it best: one in its own folder, then one
  named after it, then RVC's `added_…` index. `trained_…` indexes hold no voice
  features and are never used, and an index that belongs to another voice in
  the same folder is never borrowed.
* A folder with several voices (a pack, or one voice saved at several training
  steps) shows each of them, named apart by their file names.
* `echo_hwtest voices` lists what Echo finds and which files it picked.

The first time, Echo also needs two things (the panel shows what's missing):

* **The AI engine**, ONNX Runtime (Microsoft's, free, MIT): click **Install
  the AI engine**. Echo downloads ONNX Runtime 1.24.4 with DirectML (12 MB
  from nuget.org) only then, keeps it only if its size and SHA-256 match, and
  puts its DLLs and license files in `%APPDATA%\Echo\ai`. It converts on the
  graphics card when it can (with the DirectML that comes with Windows) and on
  the CPU otherwise. Alternatives: `tools\fetch_onnxruntime.ps1` (the CPU
  build 1.30 from GitHub, or `-Gpu` for the same DirectML build), or copy
  `onnxruntime.dll` and `onnxruntime_providers_shared.dll` into the `ai`
  folder next to Echo.exe (that one is used first).
* **ContentVec**, the speech model every RVC voice uses (361 MB, MIT): click
  **Download ContentVec**. Echo downloads it only then, from the Applio
  project's copy on Hugging Face, checks its size and SHA-256
  (`d8dd400e…854e`), and keeps it as `%APPDATA%\Echo\ai\contentvec.bin`.

Use only voices you have the right to use, and never to pretend to be
someone. RVC files carry no license information; Echo shows that.

### Controls

| Control | What it does |
|---|---|
| Pitch | Moves your voice up or down (semitones) before the AI voice takes over. +12 suits a deep voice using a high voice's model. |
| Voice match | Voices with an .index: how strongly the index pulls your speech towards the voice's own sound (0–100 %, default 50 %). |
| Mix | Your plain voice vs the AI voice. |
| Quality | RVC voices: five steps from Fastest to Smoothest (default Balanced); the panel shows the delay of each. Smoother steps convert longer pieces and look a little further ahead, so they sound cleaner but reach the listener later. A new step reloads the voice once you let go of the slider (a second or two of your plain voice). |
| Use the graphics card | Shown with the DirectML build of ONNX Runtime; on by default when the fastest card has its own memory (1 GB or more), since built-in graphics can be slower than the CPU. Echo picks the card Windows ranks fastest (on a laptop, the NVIDIA/AMD card rather than the built-in Intel one) and shows its name. Switching reloads the voice. |

### What works

| | Status |
|---|---|
| RVC v2 voices with pitch guidance and the HiFi-GAN vocoder (the usual kind) | Works. Verified on a real 32 kHz v2 voice made with Applio: Echo's voice network matches the official code to within 5e-6 (106 dB signal-to-error); ContentVec matches Hugging Face's implementation to within 3e-5 |
| .index files (FAISS IVF-Flat or flat) | Works: RVC's retrieval (nearest cluster, 8 nearest features, weights 1/distance²), 0.6 ms per frame for a 71,000-vector index |
| RVC v1 voices | Implemented the way the original RVC does it (ContentVec layer 9, projected to 256 values); not tried on a real v1 voice |
| Voices without pitch guidance, the RefineGAN or MRF vocoders, other speech encoders | Not supported; Echo says so when you add one |
| Graphics card (DirectML) | Works with the DirectML build (`fetch_onnxruntime.ps1 -Gpu`, ONNX Runtime 1.24.4). Verified on an NVIDIA GeForce RTX 5070 Ti Laptop GPU with Windows' own DirectML 1.15.5: in full precision the voice network and ContentVec match the CPU to within 4e-7 and 3e-6; in half precision (used where the card supports it) a real voice differs from full precision less than two conversions with different random noise do (1.7 and 1.1 dB against 2.4 and 3.2 dB log-mel). DirectML doesn't accept 1-D transposed convolutions with output padding, so voices with odd upsampling rates use the equivalent 2-D form (tested equal on the CPU) |

### Speed and delay

An RVC voice is always heard a little after you speak: Echo converts your
voice in pieces as you talk. Each run gives the voice up to 2 seconds of what
you said before (the context), so it knows how the sentence goes, and leaves
the newest bit (the lookahead) for the next run, so the part you hear isn't
made at the very edge. While you don't speak, nothing is converted and the
graphics card rests.

Only the newest part of each run goes through the voice's vocoder (the costly
part), which makes the long context cheap on a graphics card. How long the
pieces are depends on the Quality step and on the PC:

| Quality | Piece, blend, lookahead on a fast card | Delay, RTX 5070 Ti Laptop GPU (0.1.5) | Card busy while speaking (0.1.5: always) | How natural, 1 to 5 (0.1.5) |
|---|---|---|---|---|
| Fastest | 40, 20, 40 ms | 0.15 s (0.19) | 16 % (14) | 3.78 (3.24) |
| Fast | 60, 20, 40 ms | 0.17 s (0.22) | 10 % (12) | 3.79 (3.49) |
| Balanced (default) | 80, 20, 60 ms | 0.21 s (0.28) | 8 % (10) | 3.84 (3.69) |
| Smooth | 80, 20, 110 ms | 0.26 s (0.35) | 8 % (8) | 3.88 (3.74) |
| Smoothest | 200, 20, 130 ms | 0.40 s (0.47) | 3 % (7) | 3.90 (3.74) |

Measured with one RVC v2 voice, a woman's, spoken to by twenty men (forty sentences
read aloud, their pitch raised to hers) in real time, without falling back to the
plain voice; delay and load on 13 s with a pause. *How natural* is what UTMOS22 says,
a network trained on people's ratings of synthetic speech; it gives the men's
recordings 4.13. Delays are the ones it settles at (see below); they start 0.02–0.06 s
higher.

* **The delay follows what converting really takes.** Echo times the voice
  when it loads and starts with a cautious delay. Then it watches how much
  converted audio is still waiting whenever a new piece arrives, and in short
  pauses moves the delay to what was needed plus a reserve. If a game keeps
  the card busy, the delay grows again. Where pieces keep coming too late it
  doesn't wait for a pause: the voice stops once, for about a tenth of a
  second, and goes on without holes. It never has to be set by hand.
* **So do the pieces, beside a game.** On a fast card they get longer while the
  voice runs if a game leaves too little of the card, up to 240 ms, and shorter
  again after it. Most of the time a voice is loaded before the game: when one
  that takes all of the card started then, Balanced missed less than 0.1 s of
  25 s of speech and was heard after 0.31 s, Fastest 0.1 s, heard after 0.29 s.
  With 0.1.5's fixed pieces the plain voice came through for 5 to 19 of the 25 s
  with Balanced, and all of the time with Fastest. Longer pieces sound no worse:
  3.86 with 120 and with 240 ms.
* **The pieces fit together.** Each new one is lined up with the end of the last
  before they are blended (SOLA, as RVC's own real-time mode does). The pitch goes on
  from where the last piece left it in its period, and the noise a voice is made
  from stays with its moment, so what two pieces both make comes out nearly the
  same. The noise RVC adds to what the voice network makes of the words is left out:
  live, it only roughens the voice. At the same delay that brought Balanced from 3.65
  to 3.85 (one standard error: 0.02), and a second voice from 3.14 to 3.26 (0.03).
* **A run takes 7–9 ms** on this card (0.1.5: 16–20 ms): the networks run in
  half precision where the card supports it. Beside a game that takes all of the
  card it takes about 60 ms (85 to 115). Loading a voice takes about 2 s
  (4.5–6 s) and 0.84 GB of memory at its peak (1.5 GB).
* **Without a fast card** the pieces are 80, 100, 120, 150 or 200 ms with
  blends of 20 ms. On a PC that can't convert 2 s of context in
  time the context gets shorter (down to 0.4 s), and where that isn't enough
  the pieces get longer until it keeps up. On the test PC's processor (a Core
  Ultra 9 275HX with other programs running) that gives 0.37 s for Fastest,
  0.46 s for Balanced and 0.64 s for Smoothest without a fallback, using three
  to four processor cores while you speak; with 0.1.5's fixed pieces most of
  the speech fell back to the plain voice there with Fastest and Balanced.

How the 2 s were chosen (Goku, 150 ms pieces, by how far the result is from
converting the whole file, in log-mel spectra): on continuous speech, longer
context kept helping (0.3 s of context 6.0 dB, 0.6 s 5.5, 1 s 5.2, 2 s 4.7;
on the second half of a 22 s recording 2 s 4.7, 4 s 4.5, 6 s 4.4), but not
right after a pause: after 6 s of quiet, 0.5 s of context measured 5.8 dB,
1 s 5.5, 2 s 5.2 and 3 s 5.2, and a context that was mostly silence (4–6 s
long) measured far worse (6–9 dB). Digital silence and a quiet microphone
before speaking measured the same with 2 s.

The Buffer setting (effects editor) only adds delay on top (default 100 ms,
which is below what any voice needs, so it adds none); sessions saved with the
old default of 400 are moved to 100. Sessions saved with Response (Echo 0.1)
move to the step in the same place: Quicker → Fast, Balanced → Balanced,
Smoother → Smooth.

Pitch comes from Echo's own pitch tracker (YIN), not RVC's neural pitch
models (RMVPE, FCPE); octave mistakes on breathy or noisy speech are
possible.

Where there is no pitch (consonants, breaths) the index pulls only a third as
much, like RVC's "protect" at its default of 0.33: these sounds stay closer to
what was said. Measured as the likeness of the speech features of the result
to those of the input (1 = the same words): Goku at 100 % Voice match 0.944 →
0.968 on sounds without a pitch, the second voice 0.901 → 0.938; at 50 %
0.974 → 0.976 and 0.951 → 0.958.

### How it works

Echo reads the .pth file itself (a PyTorch zip; the pickled settings are
interpreted, never run) and builds the voice network as an ONNX graph for
ONNX Runtime: the text encoder (6 transformer layers with relative
positions), the normalizing flow run backwards, and the NSF HiFi-GAN vocoder.
ContentVec is built the same way from its PyTorch weights. Per run:
16 kHz audio → ContentVec features (50 a second) → doubled to 100 a second
with the pitch of every 10 ms → blended towards the voice's index → the voice
network → audio at the voice's rate. As in RVC's real-time mode, the
text encoder reads the whole block, the flow runs on the newest frames plus
the 24 it looks back on, and the vocoder makes only the newest frames (plus
60 ms, its reach back, which is not played); the index is applied where the
flow runs. The pitch and the 16 kHz audio a run shares with the last one are
kept, so only the newest audio is resampled and tracked. The index is searched
for all frames at once (the voice's cluster centres are read once per run, not
once per frame), with AVX2 where the processor has it.

On a graphics card with native 16-bit arithmetic both networks are built in
half precision (weights rounded once, straight from the file); only the sine
that carries the pitch stays in 32 bits, as half precision would detune it.
The two are loaded at the same time.

Tools (`echo_hwtest`): `torch-info <file>` lists a checkpoint;
`rvc-convert <voice folder> <in.wav> <out.wav> [pitch] [match] [quality 0-4] [gpu 0/1] [piece context blend lookahead [fast]]`
converts a recording through the real-time effect (default Balanced, on the
CPU; the four sizes, in ms, replace the step's) and prints the delay (its
range over the recording); with `fast` it doesn't wait for real time, for
comparing sound only;
`rvc-offline` converts it in one piece; `rvc-time <voice folder> <in.wav> <context ms> <piece ms> [gpu]`
times each step of a run; `faiss-info <index>` times retrieval.

## Echo model packages (advanced)

Besides RVC voices, a folder can hold an Echo package: an ONNX graph that
takes and returns audio.

```
%APPDATA%\Echo\models\my-voice\
    model.json
    model.onnx
```

`model.json`:

```json
{
  "format": "echo.voice-model",
  "version": 1,
  "name": "My voice (v2)",
  "author": "...",
  "license": "CC-BY-4.0 / custom / ...",
  "source": "where it came from",
  "description": "what it does",
  "consent": "who owns the voice and how consent was given",
  "onnx": "model.onnx",
  "sample_rate": 40000,
  "chunk_ms": 200,
  "context_ms": 100,
  "crossfade_ms": 10,
  "input": "audio",
  "output": "audio_out",
  "pitch_input": "pitch_shift"
}
```

Echo refuses manifests without a `license`. `consent` is shown in the UI.

| Name | Type/shape | Meaning |
|---|---|---|
| `<input>` | float32 `[1, N]` | mono audio at `sample_rate`, range -1..1. N = context + chunk samples (varies by ±1). |
| `<pitch_input>` (optional) | float32 `[1]` | pitch shift in semitones |
| `<output>` | float32 `[1, N]` | converted audio, same rate and length, time-aligned with the input |

Echo plays `chunk` samples of each output, ending the crossfade length plus
up to 10 ms before its end: each is lined up with the end of the last
(within those 10 ms, SOLA) and crossfaded with it. `context_ms` must be at
least the crossfade plus 10 ms for the lining up.
`tools/make_test_model.py` builds a contract-compliant test graph (a
low-pass filter).

## Privacy

Everything runs on this PC; nothing is uploaded. Official ONNX Runtime builds
contain Microsoft trace logging (only collected if a Windows diagnostic
trace session is active); Echo calls `DisableTelemetryEvents()` right after
loading it. Echo loads ONNX Runtime only from these full paths, never from
Windows' own copy: `<Echo>\ai\`, `%APPDATA%\Echo\ai\`, or the
`ECHO_ONNXRUNTIME` environment variable.

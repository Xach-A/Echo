# Troubleshooting

Start with **Diagnostics** (bottom panel): engine state, DSP load, per-device
buffer fill, drift, underruns/overruns and estimated latency, plus the log.
"Save diagnostic report" writes a text file you can share (nothing is sent
anywhere automatically).

## No sound / meters don't move

* **Microphone meter flat**: Windows may block desktop apps from the microphone.
  Settings > Privacy & security > Microphone > allow "Let desktop apps access
  your microphone". Also check the device isn't muted in Windows Sound settings.
* **Strip shows a red status** ("Device not connected"): pick the device again
  from the strip's source button, or plug it back in — Echo reconnects
  automatically within a second or two.
* **Nothing in headphones**: inputs are only heard where they are routed.
  Light the A1 button on the strip (or use Routing). By default the microphone
  goes only to the virtual mic, so you don't hear yourself.
* **Bus "No device"**: a B bus needs a virtual cable (see `VIRTUAL_DEVICES.md`).

## Discord / OBS / game doesn't hear the virtual mic

1. In Echo the B bus meter must move when you speak.
2. The app must use the cable's *recording* side (e.g. `CABLE Output`), not
   `CABLE Input`.
3. Run Devices > Virtual devices > Run loopback test.
4. Some apps open microphones in exclusive mode or cache the device list;
   restart the app after installing the cable.

## Crackles, dropouts, robotic glitches

Echo covers gaps of a few milliseconds by continuing the sound, and gives a
device a little more buffering when it runs dry or comes close to it (shown as
its extra margin in Diagnostics). After ten minutes without problems the extra
goes again. So a dropout counted now and then is usually not heard; many of
them are.

* Raise the buffer size (Settings > Audio engine > 1024) and press Apply.
* Turn off "Low-latency shared mode", and exclusive mode on headphones and
  speakers. (On the virtual mic it keeps your voice out of screen shares, see
  below; turn it off there only to check whether it causes the clicks.)
* High DSP load: remove heavy effects (High-quality pitch shifting, AI voice),
  or use the "Low latency" pitch quality.
* Check Diagnostics: underruns on one device point to that device/driver;
  many on the AI effect mean the model is too slow (raise its Buffer).
* Bluetooth headsets switch to low-quality "hands-free" mode when a microphone
  stream is open on them; use a wired mic or a separate device.

## Occasional clicks on the virtual microphone

Measured with VB-CABLE: the cable driver sometimes delivers a ~10 ms gap,
mostly right after streams start (also without Echo). If you hear clicks in
Discord/OBS regularly, raise the buffer/latency setting in VB-CABLE's control
panel, keep Echo's sample rate at 48 kHz like the cable, and check
Diagnostics for Echo dropouts (those would be Echo's, and are counted there).

## Feedback / howling / echo

* Echo blocks routing loops it can detect (yellow/red warnings, red send
  buttons). If you disabled "Feedback protection", turn it back on.
* Acoustic feedback (speakers into the microphone) cannot be detected: use
  headphones when monitoring yourself.
* Capturing "Output loopback" of the device you route to creates a loop; use
  "All system audio (except Echo)" instead.

## Noise suppression / echo cancellation

* **Voice sounds thin or words get cut**: lower *Strength* (60–85 %) in
  Voices > Noise & echo, or turn off the *Voice gate* / lower its
  threshold. Very quiet speech far from the microphone is harder to separate
  from noise — move closer or raise the input gain.
* **Background voices or TV are not removed**: noise suppression keeps
  anything that sounds like speech by design.
* **Turn it off**: Noise & echo tab, the strip's "..." menu, or remove the
  effect. A removed suppressor stays removed; uncheck "Turn on noise
  suppression for newly added microphones" to stop it being added to new ones.
* **Echo cancellation does nothing**: choose the device your speakers are on
  under *Speakers to cancel* (status must show the speakers' level). It needs a
  few seconds of playback to adapt and is not needed with headphones. Audio
  enhancements that change the speaker signal after Windows' loopback point
  (some Realtek/Dolby effects) reduce how much echo can be removed.

## Friends hear my voice twice when I share my screen

Discord's screen share with sound (like OBS's application audio) records what
other apps play, on every device, not only on your speakers. Echo plays your
voice into the virtual cable, so a shared screen could carry it as well: your
friends heard it from your microphone and again, a little later, from the
stream.

Echo therefore plays into the cable in exclusive mode: Mixer > the virtual
mic's "..." menu > **Keep my voice out of screen shares**. Your voice then goes
straight to the cable, where screen shares can't record it. Sessions from
earlier versions get it turned on once.

* "Windows didn't allow exclusive mode" under that option: another app is
  playing into the same cable. Close that app, then choose the virtual mic's
  device again.
* Sharing only the window you want to show (for example the browser) instead
  of the entire screen also helps: Discord then takes only that app's sound.

## Sound only through Echo, not twice

An app captured with Applications > Capture still plays normally. Use its
**App output** selector to send it to a device you don't listen to (e.g. a
virtual cable), or lower it in the Windows volume mixer — note that muting it
there also mutes Echo's capture.

## Echo won't start / crashes

* After Echo crashed it offers safe mode on the next start (not after Windows
  shut down, restarted or signed out while Echo ran). Start menu also has
  "Echo (safe mode)", or run `Echo.exe --safe-mode`.
* Reset all settings: `Echo.exe --reset-settings` (keeps a backup) or Settings >
  Startup & data > Reset to defaults.
* Logs: `%LOCALAPPDATA%\Echo\logs\echo.log`; crash dumps: `%LOCALAPPDATA%\Echo\crashes`.
* "Could not initialise Direct3D 11": update the graphics driver; Echo falls
  back to software rendering (WARP) when hardware fails.

## Girl voice

* **Only the quick voice is heard**: the panel on the Voices screen says why. The
  realistic one needs its download and a graphics card with some power to spare.
  "Too busy or too slow" while a game runs: limit the game's frame rate or lower
  its graphics settings, and keep the game in front; the voice comes back by itself.
  "Your graphics card stopped answering": Echo has tried three times by then. Click
  **Try again**; if it keeps coming, update the card's driver. "Too little free
  memory": close a game or another program, then **Try again**.
* **You're heard late**: the realistic voice needs to hear a little of what follows,
  so it comes about half a second later, and more while a game uses the graphics
  card. **Quick** is heard almost at once.
* **Does it have to learn your voice first?** Not the realistic one: it is ready from
  the first word, and keeps nothing of your voice. It only follows how loud you speak.
  The quick one learns how you speak within a few seconds, and remembers it.
* **It's hard to talk**: you hear yourself late, too. Switch **Hear myself** off
  (Home) once you know how you sound.
* **It says something else, or mumbles**: speak clearly and closer to the
  microphone, and keep music and other people out of it. In a noisy place it gets
  more words right with **Noise removal** off (then it sounds a little less clean).
* **Not convincing**: the voice changes, not the way you speak. Speak a little
  livelier.
* **Singing is out of tune**: the Girl Voice doesn't stay on your tune. Pick
  **Feminine-style Voice** for songs, on its own or together with Studio Singer.
* **Quick: too high, too low or too small**: it adapts to one speaker and
  microphone. If either is new, click **Learn my voice again** and talk for a few
  seconds. **Pitch** and **Tone** set the rest.

## AI voice (RVC)

* "ONNX Runtime is not installed": see `AI_VOICE.md`.
* "Model does not match its manifest": the input/output names in `model.json`
  don't exist in the ONNX file.
* Real-time factor near or above 1.0: the model is too slow; try GPU
  (DirectML build), a smaller model or larger chunks.

## Sample rate / device format changes

Changing a device's format in Windows Sound settings invalidates its stream;
Echo reconnects with the new format automatically and resamples as needed.

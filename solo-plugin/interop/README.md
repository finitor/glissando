# Interop with the Glissando app

This bench checks that the plugin in Solo and the Glissando app hear and answer
each other. It puts the app's own chat stack on Solo's pipe audio, so no sound
card, radio or virtual audio device is needed.

`app_station` is the app without its windows. It compiles these unchanged:

- `modem/`;
- `app/src/text_messaging/`;
- the chat modem, transport and transmit queue from `app/src/pipeline/`;
- the codec2 in `app/`.

It wires them as the app's main window does (`startTextMessaging_()` and
`applyGlissandoToModem_()` in `app/src/`), with the console's default settings:

- pentatonic scale, automatic tempo starting at G3;
- opening and closing chords;
- a CW identification tail every 10 minutes;
- the 180 s transmit time-out.

Only the sound card, the radio and the windows are replaced. It reads and
writes raw float32 mono at 8 kHz on two named pipes, which is what
`solo-host --audio-io pipe:IN,OUT` writes and reads. It prints what the chat
window would show, and the tempo of every frame sent and heard. It takes
commands on standard input; the top of `app_station.cpp` lists them.

## Build

It needs a C and C++ compiler and CMake 3.24 or later. It runs on POSIX
systems only, because it opens named pipes.

```bash
cmake -S solo-plugin/interop -B build-interop -DCMAKE_BUILD_TYPE=Release
cmake --build build-interop -j
```

## Run

You need the plugin built as the main README describes, and a `solo-host`
from a Solo build. Then run:

```bash
solo-plugin/interop/bench.sh path/to/solo-host build-solo-plugin/libglissando_protocol.so build-interop/app_station
```

The plugin's library is `.so` on macOS and Linux, because CMake builds it as a
module. The bench starts one Solo host as W1AW and `app_station` as K2XYZ,
joined by two named pipes. It runs these cases:

1. **Solo only watching Glissando**, with no protocol selected:
   - the app's CQ is heard;
   - the app's ping is answered;
   - the app's message is read and acknowledged, Solo taking the call.
2. **Glissando selected in Solo**, both ways:
   - CQ;
   - ping and its answer;
   - a message and its acknowledgement.
3. **Tempo pinned**:
   - Solo calls at G4;
   - the app calls at G3, then as a G5 duet;
   - both call at G3, G2 and G1.
4. **A broadcast with one frame lost**, both ways. The bench silences the
   middle of the third frame of a G4 keying. The receiving end should show the
   rest of the text, with "..." where the frame was.

It prints PASS or FAIL for each case, and takes about 16 minutes, because the
cases run at the speed of the air. It leaves these logs in its work folder:

- `solo.log`: Solo's log at debug level, with a line for every frame decoded;
- `app.log`: what the app's chat window would show;
- `app.err`: the app's own log.

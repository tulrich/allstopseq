# All Stops EQ

All Stops EQ is a parameter EQ plugin that tries to do the basic things very well,
while piling a lot of options on top. It has:

*   8 band parametric EQ with Low Pass, High Pass, Low Shelf, High Shelf, Peak,
    Band Shelf, Band Pass, and piles on Tilt, Fletcher-Munson, Vowel Formants, and K-weight.
*   Dynamics detector with sidechaining, assignable to gain, frequency or morphing targets.
*   Frequency curve displays, that update in response to dynamics.
*   Very basic in/sidechain-in/out routing (that's what Logic supports) but you can split
    the output across L/R channels for implementing crossovers downstream of the plugin,
    e.g. for processing a mono bass track.

You can use the extra features to do things like:
*   duck the midrange of the guitars in response to the vocal track
*   split the snare into transient and sustain parts
*   gate a high shelf on a snare to cut hi-hat bleed
*   dynamically boost low/high shelf on drums in time with beats
*   do touch-wah style filters with vowel formants on guitars

It's probably too much but I think it's fun.

I've only tested in Logic so far but it targets Windows and Mac, VST and AU etc.

## Install (macOS)

Download `AllStopsEQ-<version>.pkg` from
[Releases](https://github.com/tulrich/allstopseq/releases) and open it. It's
signed and notarized, so it installs without Gatekeeper warnings. It installs:

| Format | Location |
| :--- | :--- |
| Standalone app, with the Audio Unit v3 inside it | `/Applications/AllStopsEQ.app` |
| Audio Unit (AUv2), for Logic Pro, GarageBand, etc. | `/Library/Audio/Plug-Ins/Components` |
| VST3 | `/Library/Audio/Plug-Ins/VST3` |
| CLAP | `/Library/Audio/Plug-Ins/CLAP` |

Click **Customize** in the installer to leave out formats you don't use.
In Logic, the Audio Units are listed under **tulrich**: *All Stops EQ* is the
AUv2 and *All Stops EQ (AUv3)* the AUv3. They sound the same; either is fine.
Requires macOS 13 or later, on Apple Silicon or Intel.

If Logic doesn't list the plugin after installing, quit Logic, run
`killall -9 AudioComponentRegistrar` in Terminal, and reopen it.

To uninstall, delete those four items.

## Status

Early and in beta. It has been used in Logic Pro on Apple Silicon; the VST3
and CLAP versions pass the standard plugin validators but haven't been tried
in other hosts yet. Windows builds and passes the same tests and validators
in CI, but isn't released yet. Bug reports are welcome in
[Issues](https://github.com/tulrich/allstopseq/issues).

While in beta, the plugin keeps a small diagnostics log of audio timing and
glitches (block sizes, processing load, signal levels and dropouts; no
audio, and nothing else about your project) at `~/Library/Application Support/All Stops EQ/Logs/audio.log`
(the AUv3 keeps its own inside its sandbox container). It's capped at 8 MB.
If you report a dropout or glitch, attaching it helps.

`ABOUT.md` is the detailed design and reference: every band type, the
dynamics engine, the routing and the UI.

## Building

```
scripts/setup-deps.sh                     # iPlug2 and plugin SDKs
cmake -S . -B build -G Ninja && cmake --build build && (cd build && ctest)
cmake -S plugin -B build-plugin -G Ninja -DCMAKE_BUILD_TYPE=Release -DEEQ_INSTALL_PLUGINS=ON
cmake --build build-plugin                # installs to ~/Library/Audio/Plug-Ins
```

`scripts/release-mac.sh` builds the signed, notarized installer (it needs a
Developer ID; see `ABOUT.md`, D11). `PLAN.md` has more on the build and tests.

## License

Apache 2.0 (`LICENSE`). Third-party code and data it includes are listed in
`THIRD_PARTY_NOTICES.md`.

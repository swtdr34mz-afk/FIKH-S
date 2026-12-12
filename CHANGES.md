# FIKH-S – changes

The newest first. To release a new version: raise the number in VERSION and put its notes here under
"## <the new number>", each point on one line (the notes go into the Discord post as they are). After the merge into
main the release v<VERSION> is made by itself (auto-release.yml) and the .fwsc is built into it.

## 0.5.0
<!-- no-announce -->
- MIDI CC for every knob: each page's K1-K4 in the pages' order from CC 20 (GEN 20-23 ... VERB 2 40-43), 0..127 over the knob's range - the scheme all swtdr34mz FM-1 firmwares share. PROGRAM CHANGE picks the algorithm. CC 1 stays MORPH. (Thanks eighthblackbird for the wish!)

## 0.4.4
- No more crackle when SEED is turned (or REC throws the dice) while it sounds: the generator fades out for a few milliseconds, takes the new throw and fades back in, while the delay and the reverb ring on.
- No more crackle when the algorithm changes while it sounds (PRESET, snapshots): the processor's loop glides into the new algorithm instead of jumping, and a processor change starts from a truly silent loop.

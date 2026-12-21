HELLDIVERS 2 in VR, in first person, with your hands on the gun: a HellForge mod, through OpenXR. **Beta.**

**Install:** download `hd2-vr-0.44.0.zip` below, unzip it into HellForge's `mods` folder (so you get `mods\hd2-vr`; delete
an older `hd2-vr` folder first), turn HellForge's **Sandbox off** in its Settings, press PLAY. The whole guide, the controls,
the recommended Virtual Desktop settings and what to test are in the README on this project's main page.

Needs a Quest 2, 3, 3S or Pro (Virtual Desktop, SteamVR or Meta Quest Link; Steam Frame and Valve Index controllers have
bindings too). **3D now works on AMD, Intel and older NVIDIA cards too**, through the game's own FSR.

## New in 0.44

- **3D on any card the game's FSR runs on.** Each eye gets its own FSR, as it gets its own DLSS on an RTX card. `upscaler` in
  `hd2vr.ini`: `auto` (DLSS on RTX, FSR elsewhere - the default), `dlss` or `fsr`. Tried in our lab with FSR forced on an RTX
  card; **not yet on an AMD or Intel card, nor with FSR 4 on a Radeon RX 9000: please tell us how it runs.**
- **RELOAD by hand** (VR SETTINGS, CONTROLS; off unless you choose it): close your free hand at your hip for a magazine, push it in
  under the gun. The game's own reload runs meanwhile, so it is no slower than B; B still reloads.
- **Your teammates see your VR arms**: torso and arms reach where your hands really are, for every player who has 0.44.
  Not tried with a real second player yet: please tell us how it looks.
- **Fix:** switching the game's upscaler in its options could crash the game.

## Also since 0.42 (0.43 was not released)

- **Valves: Y at the valve, then the left grip turns it left, the right grip right.**
- **The Breaching Hammer** strikes with its head only, lies further forward in one hand, and the left hand can take its shaft
  anywhere, as on a staff.
- **Support weapons are heavier**: they come after your hand more slowly, which steadies the aim.
- **The arm pad's plate** stands a little further off the armour, so the armour's own screen no longer pokes through it.

## Known, being worked on

- Not tried in a headset yet: everything above. The support shovel (CQC-72) is still untested.
- In 3D, distant lights can look doubled and slide as you turn your head. With 3D on, the right eye sees the left eye's markers.
- Fast 3D (experimental): arms and gun can still flicker at their edges in close fights. 3D on is the steady one.

Please send your `mod-local.hd2-vr.log` (HellForge's `logs\sessions\<latest>`) with any report.

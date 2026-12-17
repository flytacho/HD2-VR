# HD2 VR 0.40.0 (beta)

HELLDIVERS 2 in VR, in first person, with your hands on the gun. It runs as a HellForge mod, through OpenXR.

This is a test version. It has been played on several PCs so far (RTX 4070 laptop, 3090, 4080 Super, 5060 Ti, 5070 Ti and an
AMD RX 6800 XT; Quest 2, 3, 3S and Pro; over Virtual Desktop, SteamVR and Meta Quest Link), so what it does on yours is exactly
what we want to know.

**Download:** `hd2-vr-<version>.zip` from the [Releases](../../releases/latest) page of this project on GitHub, then follow
[Install](#install).

**The controls are in pictures beside this file:** `controls.png` on one page, and in more detail
[`controls-1-mission.png`](controls-1-mission.png) and [`controls-2-menus-keyboard.png`](controls-2-menus-keyboard.png).

![All the controls on one page](controls.png)

**Turn HellForge's Sandbox off before you start** (Install, step 3). With it on, the game cannot reach your headset at all.

## New in 0.40

From a Virtual Desktop session with 0.39.1 (a Quest 3S, an RTX 4070 laptop). Checked in missions with a stand-in headset.

- **YOUR BODY: hands only** (VR SETTINGS). Nothing of the Helldiver is drawn but his hands and what they hold: no arms,
  no chest, no shoulder pads, no backpack, no cape. Only what is drawn changes - he is hit and moves as ever - and as soon as
  you see him from outside (third person, a scene, a car from behind, a death) all of him is back (`body=hands` in
  `hd2vr.ini`).
- **Guns put away are not drawn** (VR SETTINGS, GUNS ON YOUR BACK: *hidden*, the default). A support weapon on your back
  crossed your view as you turned your head or looked down. It is still carried; it shows again in your hand, and when you
  drop it or die (`hide_back=0` in `hd2vr.ini` to see them).
- **Markers on the floor no longer vanish near your feet.** What the game marks in the world (pick-ups, pings, objectives) is
  shown over the view, but the top and bottom 17% of it were left out, for the HUD's own rows - and a thing on the floor within
  a couple of metres sits there. So its marker went and came back as you moved. Now only the outer 9% is left out, where the
  game's HUD really is.
- **The VR page in three columns**: PICTURE, YOU AND YOUR HUD, CONTROLS. The left stick goes up and down and changes, the
  right stick goes to another column; pointing and pulling the trigger works as before.
- **Fast 3D is marked experimental.** It gives nearly the frame rate of 3D off, but your arms and gun can flicker or show gaps
  while they move. 3D on is the steady one.
- **Known, being worked on:** in 3D (most of all fast), distant lights can look doubled and slide as you turn your head, and
  the sky or an explosion can look blocky for a moment. In the lab, while the head turns, the two eyes' far scenery was now and
  then a degree apart for one frame; that is the lead for the next version.


## What you need

- HellForge, with its game installed and starting normally without this mod.
- A headset with Touch controllers: Quest 2, 3, 3S or Pro (Steam Frame and Valve Index controllers have bindings too, less
  tried). Virtual Desktop is the tested way to connect it.
  SteamVR and Meta Quest Link work too. With Link, a refresh rate of 72 or 90 Hz in the Meta Quest Link app suits the
  game better than 120.
- For 3D, an NVIDIA RTX card. On any other card both eyes see the same picture.

## Install

1. Close the game.
2. Unzip the mod's zip (`hd2-vr-0.40.0.zip`) into HellForge's `mods` folder (usually `Documents\HellForge\mods`), so that you get
   `mods\hd2-vr` with this file in it. If you have an older version, delete its `hd2-vr` folder first.
3. In HellForge's Settings, turn the **Sandbox** off. New installs have it on. Windows then keeps the game away from the
   headset's software: the game stays flat on the monitor, and the log says `XR_ERROR_FORM_FACTOR_UNAVAILABLE`. It makes no
   difference whether you use Virtual Desktop or SteamVR.
4. Press PLAY. The first time, HellForge builds the mod and may download its compiler for that.

With the sandbox off, every mod you have installed can change files on your PC. Play with mods you trust, and turn the
sandbox back on when you stop testing.

**Add mods...** on HellForge's Mods page takes the zip too. The mod then runs from a copy, and you cannot change
`hd2vr.ini`. Use one way or the other: with both, neither copy loads.

Change the mod's files only while the game is closed. HellForge switches a mod off when new files appear in its folder
during a session. If VR does not start, first look on the Mods page whether HD2 VR is still on.

## First start

1. Connect the headset to the PC, put it on, then press PLAY. (The other way around works too: VR starts once it is there.)
2. The title and the menus show on a screen in front of you. The controllers work there as a gamepad.
3. Around the title the picture stops for a moment, once: the mod sets the display settings VR needs.
4. On the ship, stand straight, look ahead and press **F9** on the keyboard. That sets your height and your forward. (Or choose
   RECENTER in VR SETTINGS, in the game menu.)

If the game stays on the monitor, a note at its top says what is missing:

| The note | What to do |
|---|---|
| HellForge's Sandbox is on | Close the game, turn it off in HellForge's Settings, press PLAY |
| VR is waiting for your headset | Connect the headset and put it on. With Virtual Desktop, the headset must show your PC |
| VR found no headset software | Start Virtual Desktop Streamer (or SteamVR) and make it the OpenXR runtime in its settings, then F11 |
| The game runs on another graphics card | On a laptop: Windows Settings, System, Display, Graphics, `helldivers2.exe`, High performance |
| VR could not start | F11 tries again. If it stays, send us the log |
| VR gets no picture: another program holds the game's | Close the program it names (RivaTuner / MSI Afterburner, an overlay), then start again |

## Frame rate

Press **F3** for the next graphics level: low, medium, high, ultra, and around again. Your choice is kept for next time, and
a short note in the headset says which one you are on. It starts with the one that should suit your card.

| Level | Each eye | Each eye, 3D PICTURES trimmed | Frames a second in a mission, RTX 4070 laptop: 3D off / on / fast, trimmed | Start here with (a guess) |
|---|---|---|---|---|
| low | 1536 x 1616 | 1240 x 1344 | 62 / 40 / 60 | RTX 4070, 3080, 3090 |
| medium | 1832 x 1920 | 1480 x 1600 | 51 / 33 / 51 | RTX 4070 Ti, 5070, 3090 Ti |
| high | 2176 x 2288 | 1752 x 1904 | 44 / 29 / 43 | RTX 4080, 4090, 5070 Ti, 5080 |
| ultra | 2560 x 2688 | 2064 x 2224 | 36 / 23 / 34 | RTX 4090, 5090 |

(Measured in 0.39 with a stand-in for a Quest 3, unlocked, in a mission. Trimmed, the sizes depend on your headset's view:
these are a Quest 3's. Fast: while you aim down a sight, the frame rate of 3D on. 3D PICTURES whole, the default since 0.39.1,
draws each eye at the first size: about a quarter fewer frames with 3D, 22 on and 33 fast at high.)

With the frame lock on (F5) the game is held to a steady step of the headset's rate: 90 Hz gives 90, 45 or 30 a second,
72 Hz 72 or 36, 60 Hz 60 or 30, whichever your PC holds. If a mission runs at 30 to 40 unlocked, setting the headset to
72 Hz (or 60) in Virtual Desktop or the Meta app gives a steady 36 (or 30), which feels smoother than an uneven 35. With
Virtual Desktop's spacewarp on, the steps are of the rate it asks for (45 at 90 Hz). Aim for 45 in a mission if you can. The frame rate is on your arm pad: turn the back of your left
wrist to your face. The mod leaves most of the game's other graphics options (shadows, fog, reflections
and so on) as you set them, and lower ones help. It keeps the volumetric clouds at their highest quality and async compute off, because
the two eyes only match that way, and depth of field and motion blur off.

## Virtual Desktop settings

What we use and recommend with this mod (Quest 3 / 3S, Virtual Desktop):

| Setting | Value | Why |
|---|---|---|
| OpenXR runtime | VDXR (Virtual Desktop's own) | the shortest path; SteamVR's menu button also takes the game's menu |
| Refresh rate | 90 Hz, or 72 Hz if missions run under 40 a second | the frame lock (F5) holds 45 or 36 steadily |
| VR graphics quality | Ultra or Godlike | the mod draws each eye at the graphics level you pick with F3 |
| Video codec | AV1 10-bit (RTX 40 / 50 cards), else HEVC 10-bit | sharper at the same bitrate |
| Bitrate | the highest your Wi-Fi holds steadily (AV1: 200 Mbps) | fine detail far off is the first thing a low bitrate loses |
| Foveated encoding | off | it blurs everything away from the middle of the view (testers' finding) |
| Synchronous Spacewarp (SSW) | off | the mod paces the frames itself; spacewarp smears fast moves |
| Sharpening | 0 to 0.5 | more makes the edges of DLSS's picture flicker |

Blocks in far smoke, fire and beams are in the game's own picture (they show on your monitor too): no streaming setting
changes them. See New in 0.36.


With each report, please send:

- your graphics card, headset, how it is connected, and its refresh rate
- the graphics level and the frame rate on the arm pad
- the file `mod-local.hd2-vr.log` from the newest folder in `HellForge\logs\sessions`. After a crash, send it before you
  start the game again, and say what you were doing.
- when something looks wrong: press F12 while you see it, and send the pictures beside that log too. They can show your
  player name.

## Known limits

- What marks a place in the world (objectives, pings, names): the game draws it once a frame, for its camera. With 3D on that
  camera is the left eye's, so the right eye sees the same marks and they look far away (near things' marks a little to the
  side in that eye); fast 3D gives each eye its own. While
  you shoot they sit where the game's camera then points: along your gun.
- The game's green laser runs from the muzzle to where the game's own aim ends, so it can sit a little beside your shots,
  most of all up close. LASER SIGHT red (VR SETTINGS) is drawn exactly along them.
- The gun is always in the right hand: there is no left-handed mode yet.
- The game's own menu is a flat screen; the title and the moments the game only loads are a small console below your eyes.
- The ship around a menu's screen is one picture for both eyes.
- Distant lights can look doubled and slide while you turn your head with 3D on or fast, and the sky or an explosion can look
  blocky for a moment (see New in 0.40). 3D off does not have the doubling.
- Fast 3D (experimental) makes one eye's picture from the other's, so it cannot be perfect where that eye sees something the other does not:
  in a close fight, bugs moving right beside your gun can leave smears for a moment, and your arms and gun can flicker or show
  gaps at their edges while they move. Full 3D (on) has none. While you aim
  down a sight, fast draws both eyes too, so the frame rate drops to that of 3D on for as long as the gun is up.
- READY UP (hold the menu button half a second) works once your stratagem slots are filled.
- If something to use does not react to Y: tap Y twice. The controllers are a gamepad then, until you walk away or tap Y twice again.
- Alt+Enter in the game's window can break the picture. Press it again to go back.
- With SteamVR in between, the left menu button opens SteamVR's own dashboard, not the game's menu: click both sticks at
  once instead. And turn SteamVR's Motion Smoothing off (SteamVR settings, Video) with fast 3D: it guesses movement between
  pictures, and fast 3D's made eye gives it the wrong idea.

## What it changes on your PC

- In your HellForge profile's display settings: windowed, the window's size, NVIDIA DLSS, the highest cloud
  quality, better models far away, Particle Quality at least High, no HDR, no variable rate shading, no motion blur, no depth of
  field, no async compute, no dynamic resolution, no V-sync and no frame limit. The first time, the old file is kept beside the new one, as
  `HellForge\userdata\profiles\<profile>\user_settings.config.before-hd2vr`.
- In your HellForge profile's game settings: the camera shake strength is 0 (it shook one eye only). Set it again in
  the game's options if you play without VR.
- While the game runs, Windows' Sticky, Filter and Toggle Keys shortcuts are off. They come back when it ends.

To remove the mod, remove it on HellForge's Mods page. To get the display settings back, delete `user_settings.config`
and take `.before-hd2vr` off the old one's name, or set them again in the game's options.

Everything else is in `hd2vr.ini` in the mod's folder, with a comment for each setting: the HUD's distance, how high you sit at
a gun emplacement, in a mech and in a car, the keys the controllers press. It is read when the game starts.

## Licence

HD2 VR is under the MIT License (`LICENSE.txt`): use the code, change it, share it, put it in your own mod. Just keep the
licence text with it.

Two parts are the Khronos Group's and keep their own licences: `bin\openxr_loader.dll`, the OpenXR loader 1.1.65, under the
Apache License 2.0 (`bin\openxr_loader-LICENSE.txt`), and the OpenXR headers in `src\openxr`, under Apache 2.0 or MIT.

HELLDIVERS 2 and everything in it belong to their owners. This is a fan-made mod, and they have no part in it.

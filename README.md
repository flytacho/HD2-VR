# HD2 VR 0.33.1 (beta)

HELLDIVERS 2 in VR, in first person, with your hands on the gun. It runs as a HellForge mod, through OpenXR.

This is a test version. It has been played on several PCs so far (RTX 4070 laptop, 3090, 4080 Super, 5060 Ti, 5070 Ti and an
AMD RX 6800 XT; Quest 2, 3, 3S and Pro; over Virtual Desktop, SteamVR and Meta Quest Link), so what it does on yours is exactly
what we want to know.
Your donations keep me motivated ❤️ https://revolut.me/nitope

**Download:** `hd2-vr-<version>.zip` from the [Releases](../../releases/latest) page of this project on GitHub, then follow
[Install](#install).

**The controls are in pictures beside this file:** `controls.png` on one page, and in more detail
[`controls-1-mission.png`](controls-1-mission.png) and [`controls-2-menus-keyboard.png`](controls-2-menus-keyboard.png).

![All the controls on one page](controls.png)

**Turn HellForge's Sandbox off before you start** (Install, step 3). With it on, the game cannot reach your headset at all.

## What you need

- HellForge, with its game installed and starting normally without this mod.
- A headset with Touch controllers: Quest 2, 3, 3S or Pro. Virtual Desktop is the tested way to connect it.
  SteamVR and Meta Quest Link work too. With Link, a refresh rate of 72 or 90 Hz in the Meta Quest Link app suits the
  game better than 120.
- For 3D, an NVIDIA RTX card. On any other card both eyes see the same picture.

## Install

1. Close the game.
2. Unzip the mod's zip (`hd2-vr-0.33.1.zip`) into HellForge's `mods` folder (usually `Documents\HellForge\mods`), so that you get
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

## Frame rate

Press **F3** for the next graphics level: low, medium, high, ultra, and around again. Your choice is kept for next time, and
a short note in the headset says which one you are on. It starts with the one that should suit your card.

| Level | Each eye | Frames a second in a mission, RTX 4070 laptop | Start here with (a guess) |
|---|---|---|---|
| low | 1536 x 1616 | 30 to 40 | RTX 4070, 3080, 3090 |
| medium | 1832 x 1920 | 29 | RTX 4070 Ti, 5070, 3090 Ti |
| high | 2176 x 2288 | 24 | RTX 4080, 4090, 5070 Ti, 5080 |
| ultra | 2560 x 2688 | 18 | RTX 4090, 5090 |

Aim for 45 in a mission; that is half of a 90 Hz headset. The frame rate is on your arm pad: turn the back of your left
wrist to your face. The mod leaves most of the game's other graphics options (shadows, fog, reflections
and so on) as you set them, and lower ones help. It keeps the volumetric clouds at their highest quality and async compute off, because
the two eyes only match that way, and depth of field and motion blur off.

## What to test

Please play one whole mission, from the war table to the extraction, then tell us:

1. **3D on against 3D off (F6).** Stand still in a mission and look at something near and something far, then press F6
   and look again. Which one looks right to you? Do the sizes of the gun, the Helldivers and the bugs feel real? Any
   double edges, ghosts, or things that differ between your left and right eye? (Close one, then the other.)
2. **The landing.** The drop should be in VR and first person should start in the pod. Does it ever stay on the flat
   screen once you have landed?
3. **The HUD (F1).** Can you read it, and is it in the way? Is anything missing that you need?
4. **The war table and the hellpod.** Do you see your ship around the screen? Can you read everything on it?
5. **A mech, a car, a gun emplacement.** Is the view from behind near enough, and does it ever end up inside a wall? Does the gun go
   where you point? How do curves feel? Tell us about the tank: we could not try it.
6. **The picture while you turn your head**: does anything shake, swim, flicker or leave a ghost? In the menus, or in a mission?
   Press F5 and look again.
7. **Things to use:** a terminal, a radar dish, a SAM site's valve, the SEAF artillery's shells, the extraction's code. Which one does
   not work? The log says what the mod saw.
8. **The extraction.** Does the Pelican's ride show as it should, and does the game survive it?
9. **Walking (F2).** Which of the three ways feels right?
10. **VR SETTINGS** in the game menu. Can you reach it and read it? Is a setting missing?
11. **Guns.** Do the bullets go where the sight says, near and far, on every gun you try?
12. **Comfort.** Did you feel ill, and at which moment?

With each report, please send:

- your graphics card, headset, how it is connected, and its refresh rate
- the graphics level and the frame rate on the arm pad
- the file `mod-local.hd2-vr.log` from the newest folder in `HellForge\logs\sessions`. After a crash, send it before you
  start the game again, and say what you were doing.
- when something looks wrong: press F12 while you see it, and send the pictures beside that log too. They can show your
  player name.

## Known limits

- What marks a place in the world (objectives, pings, names) is at the same place in both eyes, so it looks very far away.
- The game's green laser runs from the muzzle to where the game's own aim ends, so it can sit a little beside your shots,
  most of all up close. LASER SIGHT red (VR SETTINGS) is drawn exactly along them.
- The gun is always in the right hand: there is no left-handed mode yet.
- The title, the launch film, the game's own menu and the time you are dead are on a flat screen in the dark. This is on
  purpose.
- The ship around a menu's screen is one picture for both eyes.
- READY UP (hold the menu button half a second) works once your stratagem slots are filled.
- If something to use does not react to Y: tap Y twice. The controllers are a gamepad then, until you walk away or tap Y twice again.
- Alt+Enter in the game's window can break the picture. Press it again to go back.

## What it changes on your PC

- In your HellForge profile's display settings: windowed, the window's size, NVIDIA DLSS, the highest cloud
  quality, better models far away, no motion blur, no depth of field, no async compute, no dynamic resolution, no V-sync
  and no frame limit. The first time, the old file is kept beside the new one, as
  `HellForge\userdata\profiles\<profile>\user_settings.config.before-hd2vr`.
- In your HellForge profile's game settings: the camera shake strength is 0 (it shook one eye only). Set it again in
  the game's options if you play without VR.
- While the game runs, Windows' Sticky, Filter and Toggle Keys shortcuts are off. They come back when it ends.

To remove the mod, remove it on HellForge's Mods page. To get the display settings back, delete `user_settings.config`
and take `.before-hd2vr` off the old one's name, or set them again in the game's options.

Everything else is in `hd2vr.ini` in the mod's folder, with a comment for each setting: the HUD's distance, how high you sit at
a gun emplacement, in a mech and in a car, the keys the controllers press. It is read when the game starts.

`bin\openxr_loader.dll` is the Khronos Group's OpenXR loader 1.1.65, under the Apache License 2.0
(`bin\openxr_loader-LICENSE.txt`).

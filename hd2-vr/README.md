# HD2 VR 0.33.1 (beta)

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

## New in 0.33.1

- **The jump pack: hold A.** A tap of A still dives (as you let go); held past a quarter of a second, A holds the game's
  jump key for as long as you hold it, so a jump pack charges and lifts you, as on the keyboard. It also climbs where the
  game's auto-climb does not.

## New in 0.33

- **The war table in 3D.** You stand at it as your Helldiver does, leaning over the table: its globe is a hologram right in
  front of you, with its operations, rings and markers. The game's own picture of it (what is chosen, the briefings) is a
  console below your eyes: look down to read it. The sticks and A work it as before. (WAR TABLE, LOADOUT in VR SETTINGS:
  "in your ship", the default; it needs an RTX card.)
- **Each gun held the game's way.** Grab the front of a gun with your left hand: the hand goes to the place the game itself
  gives that gun's left hand (its foregrip, its handguard, a pistol's other hand), and the gun points along your hands from
  there.
- **Emotes: raise your left hand over your head and close its grip**, as you would signal your squad, then push the right
  stick towards one. The menu button is only the game menu again: Virtual Desktop uses its holds and double taps.
- **The stim is the game's own syringe** in your left hand while you hold Y, no longer a picture.
- **HEIGHT** in VR SETTINGS: your eyes up to 15 cm lower or 20 cm higher than the Helldiver's.
- **The Senator shows its rounds** (it showed 0).
- **SteamVR:** the frame lock no longer follows SteamVR down when it slows the headset (two testers' logs showed the game held
  at 24 to 45 frames a second).
- **On the ship the arm pad shows only the frame rate**, no radar.

## New in 0.32

- **Emotes: tap the menu button twice** (in a mission), then push the right stick towards one. (0.33: raise your left hand
  over your head and close its grip instead; Virtual Desktop takes the menu button's double taps too.)
- **Recoil you can see.** The gun climbs as far as the game's recoil lifts its shots, and kicks a little with each one, so
  it points where the bullets go.
- **No camera shake.** The game shook only one eye (explosions, sprinting). The mod sets the game's camera shake to 0 in
  its settings, as it already did with motion blur.
- **Terminals and valves: the arrow keys on your arm.** Turn the back of your left wrist to your face: the stratagem
  keys show in the map's place; press them with your right fingertip. The sticks still work.
- **The left hand under the gun.** Holding the gun with both hands, the left palm now turns up under its front instead of
  closing round it like a vertical grip. `support_hand_roll_deg` in `hd2vr.ini` (0: as before). (0.33: each gun's own place
  for the left hand, where the game has one.)
- **The pointer in the game menu.** The white dot now shows wherever your right hand points at the menu's screen, so the
  VR SETTINGS tab is easy to find. The game's own menu still goes by the sticks, A and B.

## New in 0.31

- **Emotes.** The game's emote wheel in a mission (since 0.32: tap the menu button twice); push the right stick towards
  one. You see your own Helldiver do it: the arms are the animation's until you move, fire or close a grip.
- **Valves and dishes by hand.** At one, close a grip and turn your wrist, right round for right, as on a real wheel. The sticks
  still work.
- **Energy weapons pulse in your hand** while they fire (the Scythe, the laser cannon, flamers), harder as they heat up.
- **WORLD SIZE** in VR SETTINGS: how big the world feels, 80 to 130%.
- **The arm map shows the roads**, checks off the places you have been to, and an objective once the game has it done.
- `controls.png`: all the controls on one page.

## New in 0.30

- **Stratagems, running, diving, melee and the support weapon work with your own key bindings.** Until now the mod pressed the
  keys of one player. If you could enter a code and no ball came, this was why. The mod reads your controls from the game;
  change them there whenever you like.
- **Y uses what you look at,** wherever the gun points, and a short tap is enough. Shells, terminals and buttons only reacted
  when the gun happened to point at them.
- **Terminals and dishes without Y twice.** Look at it and tap Y. A terminal starts up first; tap again once its screen is on. Then
  both sticks are its arrows, also for turning a dish left and right.
- **Cars and mechs from behind.** The vehicle no longer fills your view. The camera stays level and comes round with the car.
  VR SETTINGS, CARS AND MECHS, puts you back in the seat.
- **Laser and flashlight.** Hold the right stick's click for the green laser, the left stick's click for the flashlight. Both are in
  VR SETTINGS too, and stay as you left them.
- **An empty hand.** Squeeze the right grip twice, away from your body. Twice again, the trigger or a weapon from your shoulder
  brings the gun back.
- **Faster throws.** A grenade is ready 0.2 s sooner, a stratagem's ball as soon as the last arrow is in, and you can let go at once.
- **The flat screen faces you,** wherever your head goes, and comes along when you look away from it.
- One health bar: the second one on the arm pad is gone.
- The view no longer hops up for a moment when you change weapons.

## New in 0.29

- **Cars.** The right trigger gives gas, the left one brakes and goes back. Steer with the left stick, or close your grips on
  the wheel and turn it. A is the hand brake, the right stick up and down changes the gear, Y held gets you out. As a
  passenger, hold the left trigger to lean out of the window and fire. The roof gun turns after your right hand.
- **When VR does not start, the monitor says why**: the Sandbox, no headset, no headset software, the wrong graphics card.
- **VR starts by itself** when you connect the headset after the game, and comes back by itself after the headset was gone.
- **3D is there from the first moment on the ship.** On some starts it came three seconds late, with a hitch.

## New in 0.28

- **Gun emplacements:** you look over the gun, not at its back. It turns after your right hand, and its bullets leave its own
  barrels.
- **Mechs:** the right trigger fires the right gun, the left trigger the left one. The mech aims where your right hand points
  and walks with the left stick.
- **Less flickering.** Small letters in the menus no longer shimmer as much, and the HUD no longer jumps back to the edges for
  single frames.
- **VR settings in the game's own menu.** Press the menu button (left hand): beside the game's tabs there is **VR SETTINGS**.
  Point at it with the right hand and pull the trigger, or click the left stick. Graphics, 3D, frame lock, walking, HUD, turning
  and more; the F keys still work. What you choose is kept.
- **Bullets leave along the barrel** and meet the sight's line where you aim. They used to leave at hand height, far too low on
  the machine guns.
- **Both controllers kick** when both hands are on the gun.
- **The stim shows in the left hand** (since 0.33 the game's own syringe).

## New in 0.27

All of this was checked without a headset, so tell us what is wrong with it.

- **The HUD is in VR.** Health, stims, grenades, magazines, the compass and the objectives float on a visor in front of you.
  On the ship, so do your level and the orders. **F1** moves the HUD to your left forearm, or back to the game's own place.
- **The gun shows its rounds** on its left side, or its heat.
- **The war table, the hellpod's loadout and the armory stand in your ship.** You stay where you are, and the game's own
  screen floats in front of you with everything on it. NVIDIA RTX cards only.
- The pad, the keys and the codes stay on your arm when it moves fast. Their lettering is smooth.
- The stratagem codes say when your hands are full: with a shell or a canister in hand the game gives you no ball.
- **F12** keeps pictures of what you see, for a report.

New in 0.26: the view no longer shakes, 3D stays on, the clouds are right in 3D, F2 chooses the walking direction, and the mod
picks a graphics level for your card.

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

# HD2 VR 0.44.0 (beta)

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

## New in 0.44

The three big ones testers kept asking for. Checked in missions with a stand-in headset on an RTX 4070 laptop; nobody has worn
it yet.

- **3D on AMD, Intel and older NVIDIA cards, through the game's own FSR.** Both kinds of 3D (on and fast) give each eye an upscaler
  of its own, so neither eye's picture is blended with the other's. Up to now that was DLSS alone. The game also ships AMD's FSR
  (4.0.3; cards before the Radeon RX 9000 run its FSR 3.1), and each eye now gets its own FSR the same way. `upscaler` in
  `hd2vr.ini` chooses: `auto` (DLSS on an RTX card, FSR on any other - the default), `dlss` or `fsr`, and the mod sets the game's
  upscaler to match. With FSR forced on our RTX laptop: 44 frames a second with 3D on, 56 fast, 58 off (DLSS in the same kind of
  mission: 43, 45, 56), both eyes equally sharp. Not tried yet on an AMD or Intel card, nor with FSR 4 on an RX 9000: please
  tell us.
- **RELOAD by hand** (VR SETTINGS, RELOAD; off unless you choose it). Close your free hand at your hip, on the side away from the
  gun, to take a magazine: the game starts its reload, and the gun's own magazine is in your hand. Push it in under the gun: a
  click, and it fires again. The trigger waits until then, but the game's reload runs all the while, so it is no slower than B.
  Let go of the magazine anywhere else and it is dropped: the next one is at your hip. About half the guns name their magazine;
  on the others nothing shows in your hand, and it goes in at the place under the grip. B still reloads.
- **Your teammates see your VR arms.** Twenty times a second the mod tells the other players' copies of it how your torso and arms
  lie, and draws theirs the same way: arms reaching where the hands really are, not the game's idle aim. Every player needs 0.44;
  a player without it sees the game's animation as before. Only tried by sending it back to ourselves in the lab: please tell us
  how it looks with a friend.
- **Fix: switching the game's upscaler could crash the game.** For one frame of the switch the mod could take another of the
  game's textures for the HUD's layer. It now waits for the switch to settle (the lab switched six times in a row without trouble).

## New in 0.43

From a session in a headset with 0.42 (a Quest 3S). Checked in a mission with a stand-in headset.

- **Valves: the left grip turns it left, the right grip right.** Press Y at the valve as ever; once he holds its wheel, close a hand
  and it turns that way for as long as you hold it (a tick in that hand while it goes). Y lets go, the stick walks off. 0.42 did not
  notice you were at a valve at all.
- **The Breaching Hammer strikes with its head**, not with the whole length from your hand: the hit box sits on the head only. It
  lies further forward in one hand, and with two hands the left one can take the shaft anywhere, as on a staff: it runs through both.
- **Support weapons are heavier**: they come after your hand more slowly, which steadies the aim.
- **The arm pad's plate** stands a little further off the armour, so the armour's own screen no longer pokes through it.

## New in 0.42

Made with a map of the game's own code to go by, checked in missions with a stand-in headset and played once in a real one (a Quest 3S).
The last changes after that - commands with a gun in the hand, the switches' icons, the mirrored left-handed gun - only with the stand-in.

**Seeing**

- **Fast 3D: your gun and arms flicker less.** The eye that is made from the other one showed parts of your gun where it had been a frame
  before, a scope's lens beside its scope, and a blur where the gun had just been - another every frame, which was the flicker. Now the
  mod tells it exactly how your gun, hands and arms moved, the lens goes with its gun, and each eye remembers the land behind them.
  In the lab the worst spots on the gun are off by two fifths less. Not gone: 3D on is still the steady one.
- **The scenes around you no longer shake** (the jump, the launch, the flight home). Your eye was placed where the game's camera had
  been one frame earlier - 11 metres behind on average at the launch, another distance every frame.
- **The mission's summary without its square**: only what is written stands before you, the view behind it stays open.
- **Foveation** no longer goes down to blocks of four pixels, which showed and sparkled.

**Your body**

- **HEIGHT: automatic** (VR SETTINGS). The Helldiver is as tall as you, by your headset over your room's floor: stand up straight for a
  few seconds. Whatever HEIGHT says, he grows to it now - legs, back and arms; up to 0.41 only your eye was lifted.
  **If you had set HEIGHT by hand, set it to automatic** (or to 0), or he is a giant now.
- **His arms are as long as yours**: reach further than he can and they grow to it, so the drawn hand stays in your own.
- **The forearm turns with the hand**, as a real one does; only the hand did, and the wrist was wrung thin.
- **The arm pad lies on the armour's own screen**: hold your left arm as if to look at a watch. A solid plate with the map, the time left,
  your rounds and kills; the compass, your health and what you carry, and the objectives folded round the arm beside it.
  It stays there while you carry something.

**Weapons**

- **Melee hits what it meets.** The game's own hit box is on your blade, your gun as a club or your fist for as long as you swing, and
  what it goes through is hit there. Before, a fast swing pressed the game's attack, which came too late. The shovel you find on a
  mission (CQC-72) is set to strike like its sister CQC-73 (the lab had none to hold: tell us).
- **WEAPON WEIGHT** (VR SETTINGS: none, light, real). The gun comes after your hand as heavy as it is, by the game's own ergonomics of
  each: a pistol at once, a machine gun slower, quicker with both hands on it.
- **Gun switches:** both hands on the gun, the left trigger pulled twice, and the right stick works them - up the scope's zoom, right the
  fire mode, down the flashlight, left what else the gun has. They stand beside the gun as a cross of icons,
  each where the stick finds it. Twice again, or letting go, ends it.

**Squad and mission**

- **Commands:** hold the left trigger, one hand on the gun or none, for the game's wheel of commands. Pick with the right
  stick, or move your left hand that way; letting go sends it. It takes the place of the big map in front of you: the map is on your
  arm (`left_trigger=map` in `hd2vr.ini` brings the big one back).
- **Reach out and take:** stretch the free hand out, or down to the ground, and close it: what it reaches for is used or picked up, as Y
  does with what you look at. It opens a mech's hatch, too.
- **Valves** turn when you take the wheel and go round with your hand, as well as with a twist of the wrist (not tried on a real valve yet).

**Left-handed (experimental)**: GUN HAND in the VR SETTINGS. The gun - mirrored, the writing on it too -, its trigger and its buttons in your left hand, the map, grenades
and stratagems in your right; the sticks stay, or trade places too.

## New in 0.41

Checked in a mission with a stand-in headset, not in a real one yet.

- **Fast 3D: the sky no longer breaks up while you turn your head.** After a stutter one eye's clouds could stand beside the
  other's, smeared and in blocks, for a second or so. In the lab that was in 20 to 50 of 100 pictures with the head turning,
  and in none now. The frame rate is the same.
- **Fast 3D: far fire, smoke and glows match better in both eyes.** The made eye could show them one frame old, so the edge of
  a distant explosion stood double.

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
  the sky or an explosion can look blocky for a moment.

## New in 0.39.1

From the first sessions in a headset with 0.39 (Virtual Desktop and SteamVR, a Quest 3S, an RTX 4070 laptop). Checked in a
mission with a stand-in headset.

- **Sky, fog and lamps right in 3D.** 0.39 drew each eye's picture only as far as that eye sees. But the game lights its fog
  and sky as if the picture were centred straight ahead, so in each eye they were lit for the wrong places: the glows of lamps
  (an Automaton base's red lights) and of the sun stood double and moved as you turned your head, and the sky and lightning
  looked different in each eye. Measured: the far sky differed by 11 (of 255) between the eyes; drawn whole, by under 1.
  So each eye is drawn whole again by default: **3D PICTURES** on the VR page. *Trimmed* is still there: a quarter more
  frames, with that fault. High, our laptop, in a mission: 3D on 22 whole / 29 trimmed, fast 33 / 44, 3D off 46.
- **Markers stay on what they mark.** The game places its markers (pings, what lies on the ground to pick up, objectives) a
  frame before it draws, for where its camera was then; in fast 3D that was the other eye. They now show from that place:
  steady while you move, and in fast 3D each eye gets its own, at the right depth. With 3D off too: they no longer trail your
  head.
- **RUNNING** on the VR page: *always* runs whenever the left stick is pushed far; a click of the left stick walks until you
  let go of it. Firing, a grenade, the stratagems or a terminal stop the run for a moment (`running=always` in `hd2vr.ini`).

## New in 0.39

The picture: two bugs that kept people out, and much more speed with 3D on. Measured with a stand-in headset on an
RTX 4070 laptop; nobody has worn it yet, so please tell us what you see (What to test, 1).

- **No more double picture over Meta Quest Link and Air Link.** Meta's PC software shows each eye's picture over a smaller
  view than the one it was drawn for, so the two did not meet. Each eye now gets exactly the part Meta shows. (By itself;
  `crop_views` in `hd2vr.ini` if not.)
- **HDR no longer stops VR.** With Windows' or the game's HDR on, the game drew a picture no headset software takes: "VR
  could not start", "no picture format both the game and the headset know". The mod switches the game's HDR off now, and
  turns an HDR picture into a normal one if it still gets one.
- **Motion blur is off for everyone**, in the game's engine, with every graphics level and with your own settings
  (`graphics=custom`) too. That last one used to leave it on; with it, HDR and motion blur go off from the next start.
- **3D costs less.** Each eye's picture reaches only as far as that eye can see: about a third fewer pixels, the same
  sharpness. On our laptop 3D went from 22 to 28 frames a second in a mission at the level high.
- **3D, fast** (VR SETTINGS, 3D: *fast*). The game draws one eye a frame, and the mod makes the other from
  it, its depth and that eye's own last picture. Real 3D at the speed of 3D off: 43 frames a second where full 3D gives 29
  and 3D off 44 (high, our laptop). While you aim down a sight both eyes are drawn, at the frame rate of 3D on: the made eye
  cannot know the side of a gun right before the other eye, and it flickered (`fast_aim=by_turns` in `hd2vr.ini`: fast all
  the same). New, so it is not the default: try it.
- **Frame generators: OFXR Bridge, VectorXR.** They get each of the game's pictures once now, which is what they need to make
  the ones between. The mod sees them by itself and the log names them; FRAME GENERATION in VR SETTINGS turns it on or off
  by hand. F7 is left to OFXR Bridge while it runs; its other keys are F6, F9, F10 and F11 too, the same as the mod's: give
  them others in its tray menu (Configure keybinds). Use them with 3D off or on, not fast: OFXR Bridge takes the game's DLSS
  motion data and does not work with mods that make one eye from the other (its own notes say so). Without either of them,
  leave FRAME GENERATION on automatic: forced on, SteamVR's motion smoothing makes the pictures between instead, and
  everything swims and flickers (a tester's session: SteamVR dropped to 30 a second and made the rest).
- **Foveated rendering, fixed** (VR SETTINGS, FOVEATION: off, light, medium, strong). The edges of the view, which the
  lenses blur, are drawn coarser: from 42 degrees out (light), 34 (medium) or 26 (strong). It gives little here, about 6% at
  ultra with 3D on and nothing at high, and the coarse parts can shimmer (DLSS moves its samples each frame), so it is off.
- **The frame lock (F5) climbs back.** Once it had stepped down - a heavy fight, another graphics level - it could stay at the
  slower step for good (30 a second at 90 Hz where the game made 51). Now it tries the faster one again, once, a few seconds
  after the graphics level, 3D or a menu change, and 20 s after it had to step down. In fast 3D it steps along at once as the
  gun comes up to your eye and goes down again.
- **SteamVR: the stratagem codes, the pointer and the fingertip light are back.** SteamVR lets a game hold 16 pictures for the
  headset and no more; the mod had up to 23 (0.38 already lost the pointer and the fingertip there, 0.39's first builds the
  codes too). All the small ones now share one: 8 in all.
- **The menu without the menu button:** click both sticks at once. SteamVR keeps the left menu button for itself.
- **EYES FORWARD** in VR SETTINGS moves your eyes ahead of the Helldiver's, up to 15 cm, or 6 cm back: less of your own
  chest in view as you look down.
- **The log** names the headset's software, each OpenXR layer between it and the game, and each eye's view.

## New in 0.38

The weapons of the warbonds we do not own, tuned from their models in the game's files (109 of them measured). Nobody has
held these in a headset yet: please tell us how they feel (What to test, 12).

- **Melee weapons lie in your hand.** They go along the controller's handle now, as a stick in your fist would; they were
  held like a rifle and stood too steep. Still not right for you? **MELEE ANGLE** in VR SETTINGS leans them further
  forward or back, at once. One weapon alone: `weapon_tilt` in `hd2vr.ini` (`weapon_tilt=CQC-19=20`), for guns too.
- **Swing them.** A chop, a swing across or a thrust strikes with the weapon's own attack; before, only a punch straight
  ahead counted. The trigger still attacks as well, and they strike where you look.
- **Both hands** hold the hammer, the flag and the Defoliation Tool at their own places.
- **A gun no longer swings round as your left hand takes it.** Holding the launchers, the Meltagun or a short gun (Carbine,
  StA-52, Trident, Gallant, Crossbow) with both hands could turn it by 40 degrees and more at that moment. Now it stays where
  it points, then follows your hands.
- **Five guns shoot along their barrel:** the MA5C, Maxigun, Bullet Storm, Cremator and the belt-fed GL-28 sent their shots
  to the left of it and over it. What the game calls their sight is a point in the air beside the gun.
- **The log names the weapons**, so a report says which one it was.

## New in 0.37.1

- **No more black when your support weapon crosses your view.** The darkening inside a model is off by default: the
  weapon on your back could pass before your eye and leave you blind for a while. `blind_surfaces=1` turns it back on.

## New in 0.37

- **The war table without a window.** The game's cards - the planet's, the sector's, the mission's, the difficulty, QUICKPLAY
  and the prompts - float over the table as a see-through sheet of light just below the globe: the game's own interface
  alone, with the real hologram (the globe, the galaxy map) through it and around it. 0.33 to 0.36 showed the game's whole
  picture there as a console, its own small globe and all. Your hand still turns the globe, and the right trigger still
  takes what is under the game's pointer (as A).
- **Lighter stratagem keys.** The keypad and the list of codes are drawn again only when something on them changes - a key,
  your finger, a cooldown's second - instead of 30 times a second: the open stratagem menu took about 2 ms of every frame.
- **What you change on the VR SETTINGS page is in the log now.** A 0.36.1 log showed 3D turned on there in the middle of a
  mission, and the frame rate going from 37 to 21 a second: with 3D on the game draws each eye on its own. If your
  missions suddenly run slower, check 3D (F6).
- `dlss_preset` is gone: the game's DLSS already uses its newest model (K), so the setting changed nothing. The log still
  names the model.

## New in 0.36.1

- **No more small screen between the scenes.** While the game swaps its worlds and loads - between the bridge and the launch,
  between the launch and the drop - the last view of the scene stays all around you, instead of the game's loading picture
  on a small screen below you.
- **You arrive on the ship as your Helldiver** again when the game starts, after the flight in from space (which stays
  around you); 0.35 and 0.36 showed the walk-in from a camera of the game's.
- **Boarding a hellpod** is seen from the game's camera, all around you, as the game walks your Helldiver in, then the
  loadout as before - not from inside a body bent by the boarding.
- **Darkening inside a model:** never while you dive or lie (the ground has its own rule), and no flicker on the way out.
- The log no longer fills with the war table's mission previews.

## New in 0.36

- **The jump between planets all around you.** The destroyer over the planet, the fleet below, the arrival at the next
  world: you are out there with them, looking around, for the whole jump. The game draws it in a world of its own, and the
  mod now puts its second camera there too (0.35 showed it in first person on the bridge). The ship's flight in, as the game
  starts, is around you the same way.
- **The mission's summary around you.** When a mission fails, its summary stands before you over your fallen Helldiver, with
  the mission's world all around from the game's camera, not a flat screen in the dark. After an extraction it stands over
  the flight home the same way.
- **No more black when you are thrown.** Knocked over by an explosion, you see it in first person, as the game throws you.
  The view darkens only when your eye goes into a model - a wall, a rock - and would see through it, judged by the game's
  depth; your own Helldiver, its gun and grass never count (`blind_surfaces=0`: never).
- **The war table by hand.** Close a grip and move your hand: the globe turns with it, as a real globe would, and the
  operations on it with it. A quick squeeze without moving is still the pad's bumper (the difficulty), and the right trigger
  takes what is under the game's pointer (as A). The game's picture is still the console below you, for its cards.
- **Fixed:** after the ship's arrival the view could stay in the arrival's film for good - no play, Y doing nothing. The mod
  had not learnt its own camera yet and took it for the game's.
- **Blocky smoke, fire and beams far off:** the game's DLSS already uses its newest model (K, the transformer); the blocks
  are DLSS rebuilding fine see-through effects from two thirds of the picture's resolution, and the game's own picture on
  your monitor shows them the same, so no headset setting can take them away. A higher graphics level (F3: ultra) gives them
  more pixels, if your card has the room. See [Virtual Desktop settings](#virtual-desktop-settings) for the rest.

## New in 0.35

- **More of the game's films all around you.** Wherever the game moves its own camera through a film, you now stand where
  that camera is, inside the game's real world, and look around freely, as the launch already was:
  - **the bridge after READY UP**, your Helldiver with the officer and the planet in the windows, as the game shows it (before:
    some seconds in first person from inside the pod),
  - **the ship's arrival** as the game starts: the hellpod bay, then your Helldiver (before: first person on the bridge),
  - **the destroyer's jump between planets**, and **the Pelican lifting off** at the extraction (before: first person, a flat
    screen). These two we could not reach in our tests: tell us.
  - **the mission's summary** over the flight home: the film around you, the summary's screen in front of you.

  At each of the game's own cuts you face what its camera looks at; in between, only your head turns you. The title (the
  Ministry of Truth's notice, the logo) stays a small screen in the dark: the game shows flat pictures there over an empty
  world. (`scenes_360=0`: all of these as before.)
- **Black only when you are really thrown.** The view now goes dark only while the game's physics has your Helldiver (a
  ragdoll: an explosion, a charger), about a second, and never when you climb, vault, dive or sit in the Pelican. 0.34.1
  took any low head for a knock-down: 21 times in one mission, 18 of them climbs - and once in the Pelican, where it stayed
  dark through the whole flight.
- **Valves by hand, for real.** Close a hand on the wheel and twist your wrist clockwise (the top of your hand going right):
  the valve turns for as long as you twist, and half a second more. Open the hand, turn it back, close it and twist again to
  keep it going; anticlockwise turns it back. A tick in the hand every 30 degrees. (0.34 wanted a whole quarter turn of the
  wrist at once, which no wrist does comfortably: nobody's valve turned.) The sticks still work as before.
- **The stratagem keys look as in 0.33 again**, flat like the rest of the arm's displays, at 0.34's smaller size and seated
  on the armour.
- **Far-off smoke, fire and explosions no longer blocky.** The mod turns the game's variable rate shading off (it shades the
  low-detail parts of the picture in 2x2 and 4x4 blocks) and keeps Particle Quality at High at least (the lower ones draw
  effects at a lower resolution). The log says what they are. A blur toward the edges of the view is Virtual Desktop's
  foveated streaming: turn it down in Virtual Desktop if it bothers you.
- **The war table** is as in 0.34.1 for now. We tried putting you where the game's own war-table camera is, so its picture
  would line up with the bridge: that camera is a telephoto on the balcony, 7.5 m behind your Helldiver, and from there the
  table is far away and the picture small. Choosing on the globe itself with your hand is the next step.

## New in 0.34

- **The game's own scenes all around you.** When the game shows a scene through a camera of its own - the launch above
  the planet, the destroyer's jump between planets, the flight home - you now stand where that camera is, inside the
  game's real world, and look around freely: the planet below with its clouds and city lights, its moons, the stars,
  the other hellpods streaking down. No flat screen. Where the game only loads (a world swapping in) its picture is a small
  console below your eyes in the dark. (`scenes_360=0`: the flat screen. RTX cards.)
- **Markers stay on what they mark.** The game places its markers (pings, objectives, names) for its own camera, which used
  to follow your gun: looking elsewhere, they slid off. Now the game's camera follows your view while you only hold the
  gun, and the gun once you shoot (for a second after) or hold it with both hands. Your shots still leave the barrel. The
  laser sight is the mod's own, along the barrel (`aim_with_view=0` in `hd2vr.ini`: as before).
- **Steadier frame lock.** The lock (F5) now takes every 1st, 2nd, 3rd or 4th frame the headset takes, whichever your PC
  can hold, and only tries a faster one when a frame's time says it fits. At 72 Hz it can hold 36 a second, at 60 Hz 30.
  Before, below 90 Hz it fell straight to unlocked. See Frame rate below.
- **Dying is in VR too.** The time you are down is seen from the game's own camera over your fallen Helldiver, looked
  around with your head, then the reinforcement's drop (`down_3d=0`: the flat screen).
- **The Pelican's departure** is one of those scenes when the game plays it as one; before that, seated, the view stays
  on your head (it used to sink under your boots when the ship leaned).
- **The hellpod's loadout from outside the pod**, where the game's own camera is, not from inside it.
- **No more looking at the world from under the ground.** In a dive or the landed pod the eye stops over your feet. Knocked
  over by an explosion, the view goes black only while you tumble, and comes back the moment you lie still. Leaning,
  crouching and diving never darken it.
- **A combo counter.** Kills less than 3.5 s apart make a combo: it shows under the gun's round count with the time left
  to keep it going, and the arm pad keeps the mission's kills and your best combo.
- **The stratagem keys look like a device on your wrist**: a housing with raised keys that sink when pressed and glow,
  smaller and seated on the armour. They work as before.
- **Valves by hand.** Close a hand and turn it like a valve's wheel: each quarter turn sends the next arrow round the circle
  (up, right, down, left). Open the hand, turn it back and close it again to go on. It works at terminals taken with Y
  twice too.
- **Terminals:** the card with the controls now floats above the terminal, out of the way of its screen.
- **The flashlight** no longer shows a note each time you switch it with the left stick.
- **The GATER (mobile E-711 extraction):** its seat high up gave you the triggers as a gun's. Now the triggers also drive
  it (right gas, left brake) and the left stick steers. Not tried in the game yet: tell us.
- **Steam Frame and Valve Index controllers** get their own bindings (a Steam Frame user's buttons did nothing). The log
  says which controllers the runtime gave the mod.
- **Shots no longer drift to one side** while you turn: the game's own sway of the gun is taken off them.
- **When another program holds the game's picture** (RivaTuner Statistics Server / MSI Afterburner, some overlays), the mod
  now tries to get past it, and if it cannot, the monitor names it. Close it and start again.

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
- A headset with Touch controllers: Quest 2, 3, 3S or Pro (Steam Frame and Valve Index controllers have bindings too, less
  tried). Virtual Desktop is the tested way to connect it.
  SteamVR and Meta Quest Link work too. With Link, a refresh rate of 72 or 90 Hz in the Meta Quest Link app suits the
  game better than 120.
- For 3D, the game's DLSS (an NVIDIA RTX card) or its FSR (any other card: AMD Radeon, Intel Arc, older NVIDIA - new in 0.44 and
  less tried). Without either, both eyes see the same picture.

## Install

1. Close the game.
2. Unzip the mod's zip (`hd2-vr-0.44.0.zip`) into HellForge's `mods` folder (usually `Documents\HellForge\mods`), so that you get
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
Virtual Desktop's spacewarp on, the steps are of the rate it asks for (45 at 90 Hz). Aim for 45 in a mission if you can. The frame rate is on your arm pad: hold your left arm as if to
look at a watch. The mod leaves most of the game's other graphics options (shadows, fog, reflections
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

## What to test

Please play one whole mission, from the war table to the extraction, then tell us:

1. **3D: off, on, fast (VR SETTINGS, 3D).** Stand still in a mission, look at something near and something far, then turn
   your head, walk, aim down a sight and fight, in all three. Which one do you stay with, and what frame rate does the arm
   pad show in each? Any double edges, ghosts, flicker, black at the sides of the view, or things that differ between your
   left and right eye? (Close one, then the other.) In fast: does the drop in frame rate while you aim down a sight bother
   you more than flicker would (`fast_aim=by_turns`)? Over **Meta Quest Link or Air Link**: is the double picture gone?
2. **The landing.** The drop should be in VR and first person should start in the pod. Does it ever stay on the flat
   screen once you have landed?
3. **The HUD (F1).** Can you read it, and is it in the way? Is anything missing that you need?
4. **The game's films in 360**: the ship's arrival, the bridge after READY UP, the launch, a jump to another planet, the
   Pelican lifting off, the flight home, the mission's summary. Is each one around you, from a good place? Does any turn into
   first person, a flat screen, or black? Did one make you feel ill? And the war table: does turning the globe by hand feel
   right - too fast, too slow, the wrong way? Can you read its cards over the table, and are they in a good place?
5. **A mech, a car, a gun emplacement.** Is the view from behind near enough, and does it ever end up inside a wall? Does the gun go
   where you point? How do curves feel? Tell us about the tank: we could not try it.
6. **The picture while you turn your head**: does anything shake, swim, flicker or leave a ghost? In the menus, or in a mission?
   Press F5 and look again.
7. **Things to use:** a terminal, a radar dish, a valve (Y, then the left grip turns it left and the right grip right), the SEAF artillery's shells, the extraction's
   code. Which one does not work? The log says what the mod saw.
8. **Black moments.** The view should darken only when your eye goes into a wall or a rock. Did it ever darken anywhere
   else, or stay clear while your eye was inside something?
9. **The extraction.** Does the Pelican's ride show as it should, and does the game survive it?
10. **Walking (F2).** Which of the three ways feels right?
11. **VR SETTINGS** in the game menu. Can you reach it and read it? Is a setting missing? EYES FORWARD: which step feels right,
    and do you still see into your own body? FOVEATION: do you notice the edges, and does the frame rate rise?
    With **OFXR Bridge or VectorXR**: does it hook in now, and is the motion smooth?
12. **Guns and melee weapons.** Do the bullets go where the sight says, near and far, on every gun you try? Does a melee weapon
    lie in your hand as it should, and does a swing strike - each time, and only then? If it lies wrong: its name, and the
    MELEE ANGLE (VR SETTINGS) that feels right. For a gun that lies wrong: its name and an F12 picture, pointing straight ahead.
13. **Comfort.** Did you feel ill, and at which moment?
14. **New in 0.44.** On an AMD or Intel card: does 3D work, and how many frames a second do you get with 3D off, on and fast?
    RELOAD by hand: can you find the magazines at your hip, and does pushing one in feel right? With a friend who has 0.44 too:
    do their arms move as their hands do?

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
- Left-handed (GUN HAND) is experimental: the hand that presses the stratagem keys does not point its finger, the stim is a small picture
  in the hand, and a fist of the other hand does not strike.
- The game's own menu is a flat screen; the title and the moments the game only loads are a small console below your eyes.
- The ship around a menu's screen is one picture for both eyes.
- Distant lights can look doubled and slide while you turn your head with 3D on or fast. 0.41 mends the sky and far explosions
  in fast 3D; whether the lights are right too is still to be seen in a headset. 3D off does not have the doubling.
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

- In your HellForge profile's display settings: windowed, the window's size, NVIDIA DLSS (AMD FSR on other cards), the highest cloud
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

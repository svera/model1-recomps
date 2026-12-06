# Model 1 Recomps

<p align="center"><b>SEGA classic arcade games on your computer or Android device, with sharper graphics,
widescreen support, and smooth motion at up to 120 FPS.</b></p>

This project forks Mr. Finster's superb [Virtua Fighter recomp](https://github.com/mr-finster/vf1-recomp), refactoring it to support the rest of Sega's Model 1 arcade hardware games library as native runtimes for multiple systems: *Virtua Racing*, *Star Wars Arcade* and *Wing War*.

<p align="center">
  <a href="https://github.com/svera/model1-recomps/releases"><img alt="Latest release" src="https://img.shields.io/github/v/release/svera/model1-recomps?include_prereleases&amp;label=release"></a>
  <a href="LICENSE"><img alt="Licence: MIT" src="https://img.shields.io/badge/licence-MIT-blue"></a>
  <img alt="Platforms" src="https://img.shields.io/badge/platforms-macOS%20%7C%20Windows%20%7C%20Steam%20Deck%20%2F%20Linux%20%7C%20Android-informational">
</p>

<p align="center">
  <a href="#common-features">Features</a> ·
  <a href="#virtua-racing">Virtua Racing</a> ·
  <a href="#star-wars">Star Wars Arcade (1993)</a> ·
  <a href="#wing-war">Wing War (1994)</a>
 </p>

<h2 align="center" id="common-features">Features</h2>

Every game includes:

- Sharper graphics, with widescreen and ultrawide views (up to 32:9) that don't stretch the HUD.
- **Display:** **Picture** has screen shape, frame rate, fullscreen and free camera; **Quality**
  has render scale, antialiasing, LOD and draw distance; **Screen filter
  and colours** has screen filters, CRT colours, brightness and gamma.
- **Display > Screen filter and colours > CRT colours / Brightness / Gamma:** adjust the picture's colours and tones without changing the menus. These require SDL's GPU renderer (Metal on macOS, Vulkan or Direct3D 12 elsewhere); unsupported renderers show “not with this renderer”. Defaults leave the original picture unchanged.
- **Display > Quality > LOD:** Off (default) keeps the most detailed models at every distance; On restores
  the arcade's simpler distant models.
- **Display > Quality > Rival cars (Virtua Racing):** Arcade (default) uses the arcade's simpler rival car
  models; Player draws rivals with the player car's more detailed models, transferring rival paint
  by matching nearby body surfaces. Colour boundaries may differ. Player can lower performance.
- **Display > Quality > Draw distance:** Full (default) draws beyond the arcade's original limits; Arcade
  restores the original draw distance and pop-in.
- **Display > Picture > Frame rate:** 30 FPS shows the arcade's original motion; 60 and 120 FPS use
  interpolation for smoother motion. The choice applies immediately and is saved as `fps` in
  each game's `settings.ini` (default: 120). Game logic and audio timing are unchanged; screen
  refresh rate and system performance limit the visible frame rate.
- Free camera: press **F4**, **View/Back + R3** on a controller, or choose
  **Display > Picture > Free camera**.
  Use **W/A/S/D** to move,
  **Q/E** to move vertically, the **arrow keys** to look, and **R** to reset; hold **Shift**
  to move faster. Game controls are disabled while it's active. Tile-based text, HUD and
  foreground 3D overlays.
- Keyboard and gamepad support, with customizable controls.
- **Game > Play style:** PC starts without coins; Arcade uses the cabinet's coin settings.
- **Sound:** adjust the audio levels.
- Saved settings and the arcade's own difficulty options.
- Packages for macOS, Windows and Steam Deck / Linux; experimental Android builds.

Open the menu with **Esc**, **View / Select**, or the Android **Menu** touch button.
Higher graphics settings need a faster system;
if play feels slow, lower the render scale or frame rate.

Each game's section below lists what is specific to that game.

<h2 align="center" id="virtua-racing">Virtua Racing Refueled</h2>

<p align="center">
  <img src="assets/games/vr/screenshots/bay-bridge.png" alt="Racing on Bay Bridge in widescreen" width="900">
</p>

> [!IMPORTANT]
> You need your own **`vr.zip`** and **`model1io.zip`** ROM archives. Neither is included.
> Both are needed for steering and pedals to work. This is an unofficial fan project,
> not affiliated with or supported by SEGA.

<p align="center">
  <a href="https://github.com/svera/model1-recomp/releases">Download</a> ·
  <a href="#getting-started">Getting started</a> ·
  <a href="#controls">Controls</a> ·
  <a href="https://github.com/svera/model1-recomp/issues">Report a bug</a>
</p>

### Features

- All three courses, four camera views, and the original arcade racing.
- Local split-screen multiplayer: a second controller can press Start to join; disconnecting it returns to solo play.
- Experimental LAN rooms for two to four systems: create a room or find and join one without entering IP addresses.
- Optional original Live Monitor broadcast above the players or in a spectator window.
- **Race replays:** watch the last 30 seconds of a solo race, or replay a completed solo or multiplayer race while the live multiplayer session continues.
- Saved high scores.
- Car color, language, and course settings.

### Getting started

On macOS, Windows and Linux:

1. [Download](https://github.com/svera/model1-recomp/releases) the package for your system and extract it.
2. Keep **`vr.zip`** and **`model1io.zip`** together in the same folder. Leave them zipped.
3. Start the game and select **`vr.zip`** when asked. It remembers your files for next time.
4. Press **1** on the keyboard or **Start** on your gamepad to play.

**Live Monitor:** choose **Display > Picture > Live Monitor > Above players** or
**Spectator window**.
Watch the original arcade broadcast with Virt McPolygon during solo or two-player games,
above the action or in a window you can move to another display. It follows
**Display > Picture > Picture shape** and is off by default. Enabling or disabling it restarts
the game; switching layouts does not. Enabling it may reduce performance.

**Known limitation:** with arcade detail enabled, Virt McPolygon can intermittently
disappear in the Live Monitor, as in the original.

**macOS:** open **Virtua Racing Refueled.app**. If macOS blocks it, allow it through
**System Settings > Privacy & Security**.

**Windows:** run the included executable. Windows may show a SmartScreen warning for preview builds.

**Steam Deck / Linux:** put both ROM archives in the package's **roms** folder and run
**VirtuaRacing.sh** instead of using a file picker. On Steam Deck, add the launcher as a
Non-Steam Game and set **Start In** to the extracted **VirtuaRacing** folder.

**Android:** install the APK, import both ROM archives in the launcher, then use
the on-screen **Start** button or press **Start** on a controller.

### Controls

| Action | Keyboard | Gamepad |
| --- | --- | --- |
| Steer | Left / Right | Left stick |
| Accelerate | Up | Right trigger |
| Brake | Down | Left trigger |
| Shift up / down | X / Z | A / B (Cross / Circle) |
| Change camera | C | Y / Triangle |
| Look back while racing | Hold V | Hold right stick down |
| Start | 1 | Start |
| Insert coin (Arcade mode) | 5 | D-pad Up |
| Open menu | Esc | View / Select |
| Race replay | F8 or Android Replay button | Share / Replay |
| Play replay backward / forward | Left / Right | D-pad Left / Right |
| Replay speed (0.25x to 4x) | Down / Up | L / R (LB / RB) |
| Pause replay | Space | A (Cross) |
| Pause / resume replay | Enter | Start |
| Next frame while replay is paused | Right | D-pad Right |
| Restart replay from the beginning | Home | Y (Triangle) |
| End replay | P | B (Circle) |
| Replay: game screen / LIVE camera | L | ZR (RT) |
| Replay: V.R. view | C (remappable Camera key) | ZL (LT) |
| Follow previous / next captured car in replay | [ / ] | D-pad Up / Down |
| Restart current solo race | Shift+F3 | Hold View / Select for 1 second |

To see or change your actual controller bindings, open **Esc > Controls > Player 1 >
Pad buttons**.
During solo play, **P** pauses into a replay viewer at the latest recorded frame,
when a recording is available. The live race stays frozen while you seek, change
cameras or play the replay. Completed race recordings end on the last frame before
the GAME OVER lettering appears. **P** resumes the live race. **Esc** opens the
settings menu directly, without starting replay. **Left / Right** or the
controller D-pad starts backward / forward playback; repeated presses keep that
direction without jumping. **Down / Up** or controller **L / R** changes speed through
**0.25x, 0.5x, 1x, 2x and 4x**. **Space** or controller **A** pauses
or resumes forward playback at the selected speed, even after rewinding.
While paused, **Right** advances one frame without resuming playback. **Home**
restarts from the beginning, and **Enter** pauses/resumes playback.
**L** switches between game screen and LIVE camera groups; **C** (or your remapped
Camera key) cycles views within the current group, like controller **ZL**.
The keyboard keeps **Up / Down** for speed and **[ / ]** for car selection.
**Esc** while viewing opens the separate settings menu;
its **Resume** returns to live play. Replay has no on-screen control buttons.

On a controller, replay follows the SEGA AGES Virtua Racing layout. Face buttons
go by their printed labels, so Nintendo controllers match the manual exactly and
PlayStation's Cross, Circle, Square and Triangle act as A, B, X and Y; unlabelled
controllers use positions (A south, B east, X west, Y north). **A** pauses or resumes.
**Start** pauses a solo race into the replay viewer. In an
active replay, **Start** pauses/resumes playback.
Tap **View / Select** to open the settings menu, including while paused.
While paused, **D-pad Right** shows the next frame. **Y** restarts from the beginning,
**B** ends the replay and returns to the race. **ZR** switches between the game screen views and the LIVE
camera, remembering the last view of each. **ZL** is the V.R. button: on the game
screen it cycles the four views like the arcade (cockpit is skipped for Arcade
rivals); on the LIVE camera it switches between Helicopter and Trackside.
**D-pad Up / Down** selects the previous / next car in every view.
**L / R** keep their display shortcuts while **View / Select** is held. During
replay the controller's remappable **Camera** button is not used, because Y
restarts the replay.

Before a recording exists, **P** remains a normal pause, with an orange **Paused**
notification matching the replay status.
Local/LAN multiplayer and free-camera pause behavior are unchanged.
During a solo race, **F8** or **Replay** starts the instant replay. After a race,
the same control plays it back. **Page Up / Page Down** still seek one second, and
**R** toggles between **0.5x** and **1x**. On a controller, **Share** toggles
replay. On Android, the on-screen stick acts as the D-pad during replay, **SHIFT+**
pauses, **VIEW** changes camera, and **MENU > Resume** returns to live play.
Playback starts at normal **1x** speed; reopening replay restores normal speed.
Replay playback is silent and does not
pause other players in a local or LAN multiplayer session.
A thin progress bar spans the bottom of the screen throughout replay, including while
paused or in settings. Elapsed replay time appears on the left, its marker contains the
selected playback speed, and the recording's total time appears on the right.
The bar is display-only and sits below the LIVE
Monitor captions and car panel. It replaces the replay status and beginning/end
notifications, and disappears when replay closes. Pausing does not show a controls guide;
**X** does not hide the bar.
Replays pause at the end instead of returning to the race automatically. Seek
backward to watch again, or use **P / F8**, **Share / Replay**, or Android
**MENU > Resume** to return to the live race.
During playback, the remappable **Camera** control (**C**, or Android
**VIEW**) cycles the four player-car views plus LIVE Monitor-style **Helicopter**
and **Trackside** views, including while paused.
**[ / ]** or controller **D-pad Up / Down** selects the previous / next captured car.
With **Rival cars** set to **Player**, other cars also have all six views,
including cockpit. **Arcade** retains five external views; switching from
the player's cockpit to an Arcade rival selects an external view. Switching back
to Arcade while following a rival in cockpit also selects an external view.
Player-model rivals include all four wheels in cockpit and external views.
Cockpit views include the steering wheel and driver's hands for both your car and Player-model rivals.
The selected car and view
survive seeking. Replay keeps its starting camera until you change it, ignoring
camera switches made during the race. Reopening replay resets the camera selection.
Trackside uses the original course camera positions and distance-dependent zoom,
returning to helicopter framing outside their covered sections. In these views the
replay draws the LIVE Monitor's own caption in its place on the arcade's tile layer,
such as **FROM HELICOPTER** or **FROM BAY BRIDGE**, together with the monitor's
car panel for the followed car: its color name and **CAR No.**, **LAP**, **SPEED**
in km/h, and **RANK** in linked races. Computer-controlled cars show only lap and
speed, as the monitor never follows them. The automatic
LIVE Monitor director and multi-car group framing do not run during replay.
Pausing preserves the current fractional picture instead of snapping back a frame;
resuming continues forward from that same moment, including after rewind.
The rest of the game HUD is hidden during replay; replay controls and cockpit instruments remain visible.
While following a rival, rewinding pauses at its last available frame instead of
crossing into an unavailable view. Select your own car to rewind farther.
If the selected car becomes unavailable during forward playback, the banner
reports it and shows the recorded view until that car returns
or you select another target. Other cars may appear less detailed.
Replay uses your current graphics settings, including changes made while paused.
External rear views swing around the car so it stays visible; the onboard view turns in place.
Release the look-back control to return to the selected camera. The keyboard binding can
be changed in Controls; the right stick's look-back axis is not remappable.
On Android, hold the on-screen stick down to look back.

Under **Controls > Player 1 > Analog axes > Steering curve**, **Arcade** (formerly
Linear) keeps the original response. **Standard** (the default) replaces Exponential with a nonlinear
stick curve, speed-sensitive steering range, and an anti-snap rate limiter.
It retains full steering range at low speed and progressively reduces it at high
speed. Keyboard/D-pad steering uses a more strongly smoothed timed accumulator: holding a direction
ramps toward the speed-limited lock, releasing smoothly returns to center, and
repeated taps build intermediate steering angles. Reversing direction also ramps
through center. Arcade retains instant digital steering. Pedals, course selection
and initials entry are unchanged. Each local player has their own setting; saved Exponential settings
automatically migrate to Standard. Saved Linear settings remain Arcade.

### Game-specific settings

- **Display > Quality > Ray tracing:** experimental hard shadows, water and car-paint reflections, and Medium tunnel lighting. Off by default; Half trades detail for fewer rays, while Full traces at full resolution. Uses the GPU when supported; CPU fallback can be very slow.
- **Game:** choose your car color, language, course, and difficulty.
  With two players, Language is directly under Game and applies to both players
  and the Live Monitor. Player submenus keep car color, difficulty and service settings.

### Ray tracing comparison

Beginner's bridge with ray-tracing disabled and enabled.

| RT off | RT on |
| --- | --- |
| <img src="assets/games/vr/screenshots/ray-tracing-off.png" alt="Beginner bridge with ray tracing off: no bridge shadows on the road or reflections on the water" width="450"> | <img src="assets/games/vr/screenshots/ray-tracing-on.png" alt="Beginner bridge with ray tracing on: bridge shadows across the road and reflections on the water" width="450"> |

### Local multiplayer

Virtua Racing starts in solo play and supports up to four local players.
The first controller to press Start becomes Player 1 and starts solo play, regardless of
connection order. Start on another controller joins Player 2 from the demo or
course-selection screen. Further controllers join Players 3 and 4 the same way.
Pressing Start again on an active player's controller does not add a player.
Joining restarts all players at linked course selection.
If a race is already underway, the join waits until the game returns to
the demo or course-selection screen, without interrupting Player 1's race.
If a player's controller disconnects, only that player leaves. The remaining
players continue the ongoing race with the corresponding split-screen layout.
The game returns to a single-player view only when one player remains. Original
race IDs stay fixed until the race ends; the next session uses consecutive IDs.

With three players and Live Monitor off, Player 1 occupies the top half; Players 2
and 3 share the bottom half. With Live Monitor enabled, it occupies the top-left
quadrant, followed by Players 1, 2 and 3 in reading order. Four players use four
quadrants in player order; joining Player 4 turns Live Monitor off, and it cannot
be enabled with four players. Players 3 and 4 have no default keyboard bindings;
assign keys under Controls or use controllers. Each player's settings are saved
separately. **Return to solo play** in the menu removes the additional players.

### LAN multiplayer (experimental)

Race with friends on **two to four devices, one player per device**, connected to
the same Wi-Fi or wired network. Everyone needs the same game version and ROM
set. No IP addresses or account are needed.

1. On each computer, choose **PC** play style. Use one local player and turn
   **Live Monitor** off.
2. Wait for the demo or course-selection screen, then open the menu
   (**Esc** on a keyboard) and choose **LAN**.
   **Your name** starts with a random name and is remembered; select it to change it
   (up to 10 letters, numbers, spaces, dots or hyphens).
3. One player chooses **Create room**. This player is the **host**.
4. The other players choose **Find rooms**, then select the host's room.
5. Once everyone is ready, the host chooses **Start linked race**.
   Wait for the game to load, then press your usual **Start** button to race.

Choose your race settings before creating the room. Everyone uses the host's
language, race type and course-selection settings for the session; your own
display, sound, controls and car color stay unchanged.

**Pausing:** opening the host's menu pauses everyone. Closing it resumes the
race after a **3–2–1 countdown**. The host can also press **P** to pause or resume.
Other players' menus do not pause the race, and only the host can resume it.

**Leaving:** choose **LAN > Leave room**. If a guest leaves or loses their connection,
the remaining players keep racing while at least two are connected. If the host
leaves, or only one player remains, the race ends and the remaining players return
to rooms. To race together again, join the same room and have the host start a
new session. Players cannot join a race already underway. LAN cannot be combined
with local split-screen or Live Monitor.
A disconnected player's car may remain on track until the current race ends.

**Room not appearing?** Check that all computers are on the same network and
running the same game version. Allow local-network access or firewall permission
if asked. Try a regular home network instead of guest Wi-Fi, and disconnect any VPN.

### Screenshots

| Big Forest · Beginner | Acropolis · Expert |
| --- | --- |
| ![Big Forest gameplay](assets/games/vr/screenshots/big-forest.png) | ![Acropolis gameplay](assets/games/vr/screenshots/acropolis.png) |

<h2 align="center" id="star-wars">Star Wars Arcade Recomp</h2>

<p align="center">
  <img src="assets/games/swa/screenshots/death-star.png" alt="Approaching the Death Star from the X-wing's cockpit in widescreen" width="900">
</p>

> [!IMPORTANT]
> You need your own US **`swa.zip`** and **`model1io.zip`** ROM archives. Neither is included.
> Both are needed for the flight stick and buttons to work. This is an unofficial fan project,
> not affiliated with or supported by SEGA or Lucasfilm.

<p align="center">
  <a href="https://github.com/svera/model1-recomp/releases">Download</a> ·
  <a href="#getting-started-1">Getting started</a> ·
  <a href="#controls-1">Controls</a> ·
  <a href="https://github.com/svera/model1-recomp/issues">Report a bug</a>
</p>

### Features

- The whole arcade game, in both the Rebel Attack and Training missions.
- Two players on one machine: the **Pilot** flies and fires, the **Gunner** aims a second laser.
  Gunner assist lets one player fly with both lasers firing.
- In widescreen, the X-wing cockpit continues out to the screen edges.
- Saved rankings and the arcade's service menu.

Online multiplayer is not supported.

### Getting started

On macOS, Windows and Linux:

1. [Download](https://github.com/svera/model1-recomp/releases) the package for your system and extract it.
2. Keep **`swa.zip`** and **`model1io.zip`** together in the same folder. Leave them zipped.
3. Start the game and select **`swa.zip`** when asked. It remembers your files for next time.
4. Press **1** on the keyboard or **Start** on your gamepad to play. For two players, pull back
   on the stick while choosing the mode to select PILOT & GUNNER.

**macOS:** open **Star Wars Arcade Recomp.app**. If macOS blocks it, allow it through
**System Settings > Privacy & Security**.

**Windows:** run the included executable. Windows may show a SmartScreen warning for preview builds.

**Steam Deck / Linux:** put both ROM archives in the package's **roms** folder and run
**StarWarsArcade.sh** instead of using a file picker. On Steam Deck, add the launcher as a
Non-Steam Game and set **Start In** to the extracted **StarWarsArcade** folder.

**Android:** install the APK, import both ROM archives in the launcher, then use
the on-screen **Start** button or press **Start** on a controller.

### Controls

| Action | Pilot keys | Gunner keys | Gamepad |
| --- | --- | --- | --- |
| Fly / aim | Arrows | I / J / K / L | Left stick, d-pad |
| Throttle | W faster, S slower | - | Right stick up / down |
| Laser | Z | U | Right trigger |
| Torpedo | X | O | Left trigger |
| Change view | C | - | Y / Triangle |
| Start | 1 | 2 | Start |
| Insert coin (Arcade mode) | 5 | 6 | Left bumper |
| Open menu | Esc | - | View / Select |

To see or change your actual controller bindings, open **Esc > Controls**. Hold **Tab** to
fast-forward, including through attract mode;
**P** pauses and resumes.

### Game-specific settings

- **Display > Picture > Widescreen cockpit:** On (default) continues the cockpit's canopy struts and side
  consoles to the edges of a 16:9 or wider screen, following their lines instead of stretching
  the panel. Off leaves the sides open. Other 2D art, such as the notices and the Rankings,
  keeps its 4:3 proportions; tiled backgrounds on 4:3 screens continue across the selected shape.
- **Game:** invert flight Y, and the arcade's difficulty (player, enemy, timer) and attract
  sound settings. Changing one of these restarts the game when the menu closes.
- **Game > Service menu:** opens the arcade's own test menu. **9** moves and **F2** selects;
  choose EXIT to return.
- **Cheats > Gunner assist:** in PILOT & GUNNER mode, the Gunner's laser aims at the nearest
  enemy by itself.

#### Differences from the arcade

- In 16:9 and wider, the game's view test covers the whole picture, so ships and scenery no
  longer pop in at the old 4:3 edges. Enemies in the extra width act as if on screen (turrets
  and fighters can fire from there), so play differs slightly from 4:3.
- Some pop-in remains because the arcade does it too, such as surface blocks at the sides of
  the screen over the Death Star.
- The black box behind the cockpit's SEGA logo is part of the original artwork.

### Screenshots

| Asteroid field | Death Star surface |
| --- | --- |
| ![Star Destroyers in the asteroid field](assets/games/swa/screenshots/asteroid-field.png) | ![Flying over the Death Star's surface](assets/games/swa/screenshots/death-star-surface.png) |

<h2 align="center" id="wing-war">Wing War Recomp</h2>

<p align="center">
  <img src="assets/games/wingwar/screenshots/city-harbor.png" alt="A Mustang barrel-rolling over the harbor in widescreen" width="900">
</p>

> [!IMPORTANT]
> You need your own MAME World **`wingwar.zip`** and **`model1io2.zip`** (the Advanced I/O board)
> ROM archives. Neither is included. Both are needed for the flight stick, throttle and buttons
> to work. This is an unofficial fan project, not affiliated with or supported by SEGA.

<p align="center">
  <a href="https://github.com/svera/model1-recomps/releases">Download</a> ·
  <a href="#getting-started-2">Getting started</a> ·
  <a href="#controls-2">Controls</a> ·
  <a href="https://github.com/svera/model1-recomps/issues">Report a bug</a>
</p>

### Features

- The whole single-cabinet arcade game.
- Experimental two-player local split-screen using linked cabinets.
- Experimental two-player LAN rooms.
- Optional cheats: invincibility and infinite missiles.

### Getting started

On macOS, Windows and Linux:

1. [Download](https://github.com/svera/model1-recomps/releases) the package for your system and extract it.
2. Keep **`wingwar.zip`** and **`model1io2.zip`** together in the same folder. Leave them zipped.
3. Start the game and select **`wingwar.zip`** when asked. It remembers your files for next time.
4. Press **1** on the keyboard or **Start** on your gamepad to play.

**macOS:** open **Wing War Recomp.app**. If macOS blocks it, allow it through
**System Settings > Privacy & Security**.

**Windows:** run the included executable. Windows may show a SmartScreen warning for preview builds.

**Steam Deck / Linux:** put both ROM archives in the package's **roms** folder and run
**WingWar.sh** instead of using a file picker. On Steam Deck, add the launcher as a
Non-Steam Game and set **Start In** to the extracted **WingWar** folder.

**Android:** install the APK, import both ROM archives in the launcher, then use
the on-screen **Start** button or press **Start** on a controller.

### Controls

| Action | Keyboard | Gamepad |
| --- | --- | --- |
| Yaw | Left / Right | Left stick X or D-pad |
| Pitch | Up / Down | Left stick Y or D-pad |
| Throttle | W / S | Right trigger |
| Machine gun | Z | A / Cross |
| Missile | X | B / Circle |
| Smoke | V | X / Square |
| Change view | C | Y / Triangle |
| Start | 1 | Start |
| Insert coin (Arcade mode) | 5 | D-pad Up |
| Open menu | Esc | View / Select |

To see or change your actual controller bindings, open **Esc > Controls**. Hold **Tab** to
fast-forward; **P** pauses and resumes.

### Local multiplayer

In PC play, a second controller can press Start during the demonstration or game selection to join.
A request made during play waits until the demonstration returns; joining restarts both cabinets
and starts both players at game selection. Disconnecting Player 2 or pressing F3 returns to solo.
The default Player 2 keyboard uses **2** for Start, the numeric keypad for flight and weapons,
and keypad plus/minus for throttle; bindings can be changed under Controls.

### LAN multiplayer (experimental)

Play on two devices on the same local network, with the same game version and ROMs.
Both players need PC play style and one local player. At the demonstration or game
selection screen, open **LAN** in the menu. One player creates a room; the other
finds and joins it. The host chooses **Start linked game**, then both press Start.
**Your name** is randomly chosen initially and remembered; select it to change it.

The host's game assignments apply for the session; each player's settings are restored
afterward. Only the host can pause; resuming uses a 3–2–1 countdown. Leaving or losing
either connection ends the session. LAN cannot be combined with local split-screen.

### Game-specific settings

- **Game:** the arcade's Game Assignments: difficulty (1 easy - 8 hard, default 1), expert-mode
  time and aircraft life. Changing one restarts the game when the menu closes.
- **Game > Service menu:** opens the arcade's own test menu. **9** moves and **F2** selects;
  choose EXIT to return.
- **Cheats:** invincibility (your aircraft takes no damage and doesn't spin when hit) and infinite
  missiles. CPU opponents are unchanged. Both are off by default and reset when the game restarts.
- The **Sound** menu also has the arcade's attract-mode sound setting.

Wing War recompiles your ROM's V60 program to native code at startup; use `--interp` to run on the
Model 1 interpreter instead.

### Screenshots

| Forest dogfight | Canyon river |
| --- | --- |
| ![A Yak-141 chasing an Apache over the forest](assets/games/wingwar/screenshots/forest.png) | ![A Yak-141 flying low along a canyon river](assets/games/wingwar/screenshots/canyon.png) |


## Shared Model 1 implementation

The shared runtime models the Model 1 board around its main NEC V60 CPU: the Fujitsu MB86233 geometry
coprocessor (TGP), polygon rasterizer, System 24 tile layers, sound board, and I/O board. The V60 interpreter,
TGP core, and much of the machine implementation are based on MAME. The SDL 3 host supplies the window, input,
audio, saves, and menus.

The CPU renderer reproduces the arcade's 1x picture. Optional higher render scales, antialiasing, and GPU rendering
are host-side features. On supported systems, the GPU renderer is checked against the CPU renderer and falls back
to the CPU if it detects a difference or error.

The recompiler translates the V60 program at startup using an address-only function map and SLJIT. It reads the
game program from the user's ROM set; ROM bytes are not shipped. The developer-only ahead-of-time path emits C++
from analyzed V60 functions and keeps ROM-derived output under `build/`.

## Build and test

Development requires a C++20 compiler, zlib, SDL 3, and FreeType. On macOS, install the latter dependencies with
`brew install sdl3 freetype`. Games have separate build instructions in their guides.
Every game has the same make targets, made from its `src/games/<game>/game.mk`: `<game>`, `<game>-native`,
`<game>-regions`, `<game>-coverage`, `<game>-static`, `<game>-lockstep`, and `<game>-native-lockstep`.

Release packaging is enabled for Virtua Racing, Star Wars Arcade, and Wing War on macOS, Windows,
and Linux. Each platform's `package.sh` builds all enabled games by default.

Useful shared checks:

```sh
make test-model1io-adc
make test-host-gamepads
make test-host-fullscreen
make test-host-graphics
make test-vr-profile test-vr-gameplay test-vr-tgp-track
make test-wingwar-profile
```

`test-host-graphics` needs a working SDL graphics driver (it uses a hidden window).

## Repository layout

| Path | Contents |
| --- | --- |
| `src/core` | NEC V60 interpreter and Fujitsu MB86233 (TGP) core |
| `src/machine` | Shared Model 1 memory map, interrupts, TGP, rasterizer, tile chip, sound and I/O boards |
| `src/rt` | Recompiler runtime and startup native recompilation |
| `src/host` | SDL 3 host, input, pacing, and RmlUi menu |
| `src/games/<game>` | Game profiles, OM tables, scripted play and host, and game-specific behavior |
| `assets/games/<game>` | Game address map, icon and other artwork |
| `src/gpu` | Metal and SDL_GPU renderers and shaders |
| `tools/recomp` | Ahead-of-time V60-to-C++ recompiler |
| `tools/mac`, `tools/win`, `tools/linux` | Each platform's `package.sh [game ...]`: the downloads, the same for every game |
| `tools/release` | What the platforms share: game settings (`games.sh`), third-party sources (`deps.sh`), `LICENSES.txt` |
| `tools/games/<game>/release` | A game's download settings (`game.sh`), READMEs and launcher |

## Project notes

- [How it was made and validated](docs/HOW-IT-WAS-MADE.md)

## Credits and licence

The project incorporates work from MAME, Musashi, ymfm, SLJIT, the Z80 core, RmlUi, GLM, stb_image, SDL 3,
FreeType, and [arcade-lan](https://github.com/cheviman/arcade-lan). `tools/release/licenses.sh` gathers the third-party notices for distribution packages.

The project's own code is MIT-licensed: see [LICENSE](LICENSE). Third-party components retain their respective
licences. This project is not affiliated with or endorsed by Sega.

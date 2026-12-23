# Model 1 Recomps

<p align="center"><b>SEGA classic arcade games on your computer or Android device, with sharper graphics,
widescreen support, and smooth motion at up to 120 FPS.</b></p>

Play *Virtua Racing*, *Star Wars Arcade* and *Wing War* on modern systems.
Based on Mr. Finster's [Virtua Fighter recomp](https://github.com/mr-finster/vf1-recomp).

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

- Sharper graphics, with widescreen and ultrawide views (up to 48:9) that don't stretch the HUD.
  At 48:9, Virtua Racing's edge HUD, spinning SEGA logo, and app menus stay within the center 16:9 display.
  Menus also stay there when the picture is letterboxed in a taller window.
  With three players and Live Monitor above, the monitor occupies the center display's upper area.
- **Display:** adjust screen shape, frame rate, fullscreen, graphics quality and screen filters.
- **Screen filter and colours:** CRT colours, brightness and gamma where supported.
- **Quality:** choose detailed models and full draw distance, or the original arcade appearance.
- **Frame rate:** choose 30, 60 or 120 FPS, depending on your screen and system performance.
- Free camera: press **F4**, **View/Back + R3** on a controller, or choose
  **Display > Picture > Free camera**.
  Use **W/A/S/D** to move,
  **Q/E** to move vertically, the **arrow keys** to look, and **R** to reset; hold **Shift**
  to move faster. During replay, these controls move the replay camera; arrow keys and **R** no
  longer change replay speed or direction while free camera is active. In live play, game controls
  are disabled while it's active.
- Keyboard and gamepad support, with customizable controls.
- **Game > Play style:** PC starts without coins; Arcade uses the cabinet's coin settings.
- **Sound:** adjust the audio levels.
- Saved settings and the arcade's own difficulty options.
- Packages for macOS, Windows and Steam Deck / Linux; experimental Android builds.

Open the menu with **Esc**, **View / Select**, or the Android **Menu** touch button.
Use `--ui-font ttf` for the legacy TTF fonts and colours, or `--ui-font bitmap` (the default)
for ROM bitmap fonts and colours in menus, replay controls, FPS and toasts.
Games without bitmap artwork keep the TTF styling. This flag is not saved in settings.
Higher graphics settings need a faster system;
if play feels slow, lower the render scale or frame rate.
During a VR race, game and multiplayer settings are available after the race.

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
- Local split-screen for up to four players, with controllers joining and leaving during play.
- Experimental LAN rooms for two to four systems: create a room or find and join one without entering IP addresses.
- Optional original Live Monitor broadcast above the players or in a spectator window.
- **Race replays:** watch your solo race so far or a completed race, rewind to the beginning, and change cameras or follow other cars. Multiplayer replay does not pause the other players.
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
| Restart current solo race | Shift+F3 | Hold View / Select for 1 second |

VR's Game menu contains player settings only. Maintenance shortcuts remain available:
**F3** resets the game and returns local multiplayer to solo; **F2** opens the arcade
service menu with the game running. In that menu, **9** moves and **F2** selects; choose
EXIT to return. Reset and service access are disabled while in a LAN room.

To see or change your actual controller bindings, open **Esc > Controls > Player 1 >
Pad buttons**.
The triggers provide proportional accelerator and brake input across their full
travel; keyboard pedal inputs remain on/off.
On Android, hold the on-screen stick down to look back.

### Replays

During a solo race, **P**, **Esc**, **Start** or **View / Select** opens the
pause menu. Choose **Replay** when a recording is available to view the race at
the current moment. After a race, choose **Watch replay** from the menu to play
the completed recording from the beginning. It stays available across game-setting
changes and resets until the next race begins or you close the game.

Choose **Quit race** during a race or its instant replay to return to attract
mode. Local players stay joined; in a LAN race, this leaves the LAN session and
returns your game to solo attract mode.

Choose **Restart race** during a solo race or its instant replay to restart
from the countdown. This is also available through the on-screen Android menu.

Solo replay keeps the race paused; multiplayer replay does not pause other players.
Replay audio includes sound effects and voices, but no music.

| Replay action | Keyboard | Gamepad |
| --- | --- | --- |
| Play backward / forward | Left / Right | D-pad Left / Right |
| Speed (0.25x to 4x) | Down / Up | L / R (LB / RB) |
| Pause / resume playback | Space / Enter | A (Cross) |
| Previous / next frame while paused | Left / Right | D-pad Left / Right |
| Restart from the beginning | Home | Y (Triangle) |
| Show / hide replay HUD, time bar and input indicators | H | X (Square) |
| Exit completed / multiplayer replay | P | Start |
| Switch game views / LIVE cameras | L | ZR (RT) |
| Cycle views in the current group | C (your Camera key) | ZL (LT) |
| Follow previous / next car | [ / ] | D-pad Up / Down |

Resume playback before choosing a direction for continuous playback.

LIVE cameras include helicopter and trackside views. To use cockpit views for
other cars, set **Display > Quality > Rival cars** to **Player**. If a car is
unavailable at an earlier moment, select your own car to rewind farther.
The recorded game HUD appears only when following your own car in a game view.
Wheel and pedal indicators are available only for the recorded driver.

On Android, the on-screen stick acts as the replay D-pad, **SHIFT+** pauses,
**VIEW** changes camera, and **Start** opens the menu during a solo-race replay
or returns to live play in other replays.

### Game-specific settings

- **Display > Quality > Ray-traced shadows / Ray-traced reflections:** independently
  control experimental shadows and water and car-paint reflections. Medium tunnel
  lighting requires both. Off by default; choose Half for better performance or Full
  for more detail. CPU fallback can be very slow.
- **Display > Quality > Rival cars:** choose the original Arcade models or more
  detailed Player models. Player models may reduce performance.
- **Display > Quality > Background filter:** Smooth softens course backgrounds in
  live play and replay at render scales above 1x; Off keeps their original pixels.
- **Controls > Player 1 > Analog axes > Steering curve:** Standard smooths steering
  for sticks and keyboards; Arcade keeps the original response.
- **Game:** choose your car color, language, race type, course, and difficulty.
  **Race type > Grand Prix** enables the arcade's 20-lap race, including solo play;
  **Normal** keeps the original course-specific race length. Changing race type
  restarts the game when the menu closes, and your choice is saved.
  Normal and Grand Prix have separate saved rankings. Existing shared rankings
  become the Normal rankings; Grand Prix starts with new defaults adjusted for
  its 20-lap races.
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
The game returns to a single-player view only when one player remains.
**Show FPS** stays beside Player 1's HUD, scaled to that player's picture rather
than the full window. During a replay, it follows the replaying player's picture.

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
   Select **Your name** to change your player name.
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

- **Display > Picture > Widescreen cockpit:** extends the cockpit to the edges of
  widescreen displays. Turn it off to leave the sides open.
- **Game:** invert flight Y, and the arcade's difficulty (player, enemy, timer) and attract
  sound settings. Changing one of these restarts the game when the menu closes.
- **Maintenance shortcuts:** **F3** resets the game; **F2** opens the arcade's own test
  menu with the game running. **9** moves and **F2** selects;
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

- **Display > Quality > Ray-traced shadows / Ray-traced reflections:** independently
  enable experimental scene shadows and water reflections. Both are off by default;
  Half trades detail for speed and Full traces at full resolution. CPU fallback can
  be very slow.
- **Game:** the arcade's Game Assignments: difficulty (1 easy - 8 hard, default 1), expert-mode
  time and aircraft life. Changing one restarts the game when the menu closes.
- **Maintenance shortcuts:** **F3** resets the game and returns local multiplayer to
  solo; **F2** opens the arcade's own test menu with the game running. **9** moves and **F2** selects;
  choose EXIT to return.
- **Cheats:** invincibility (your aircraft takes no damage and doesn't spin when hit) and infinite
  missiles. CPU opponents are unchanged. Both are off by default and reset when the game restarts.
- The **Sound** menu also has the arcade's attract-mode sound setting.

### Screenshots

| Forest dogfight | Canyon river |
| --- | --- |
| ![A Yak-141 chasing an Apache over the forest](assets/games/wingwar/screenshots/forest.png) | ![A Yak-141 flying low along a canyon river](assets/games/wingwar/screenshots/canyon.png) |


## Project notes

- For technical details and development information, see [How it was made](docs/HOW-IT-WAS-MADE.md).

## Credits and licence

The project incorporates work from MAME, Musashi, ymfm, SLJIT, the Z80 core, RmlUi, GLM, stb_image, SDL 3,
FreeType, and [arcade-lan](https://github.com/cheviman/arcade-lan).

The project's own code is MIT-licensed: see [LICENSE](LICENSE). Third-party components retain their respective
licences. This project is not affiliated with or endorsed by Sega.

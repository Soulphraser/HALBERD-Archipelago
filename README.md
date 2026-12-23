<p align="center">
  <img src="assets/halberd-archipelago-icon.png" alt="HALBERD Archipelago icon" width="128">
</p>

<p align="center">
  <img src="assets/halberd-archipelago-logo.png" alt="HALBERD Archipelago" width="560">
</p>

<h1 align="center">HALBERD Archipelago</h1>

<p align="center">
  Kirby 64: The Crystal Shards on PC, recompiled from your own ROM,<br>
  with <a href="https://archipelago.gg">Archipelago</a> multiworld support and an offline randomizer built in.
</p>

<p align="center">
  <a href="https://github.com/Soulphraser/HALBERD-Archipelago/releases"><img alt="Releases" src="https://img.shields.io/github/v/release/Soulphraser/HALBERD-Archipelago?include_prereleases&label=release"></a>
  <a href="COPYING"><img alt="License: GPL-3.0" src="https://img.shields.io/badge/license-GPL--3.0-blue"></a>
  <img alt="Platforms" src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux-ff8fba">
</p>

> [!NOTE]
> **This is the Archipelago edition of HALBERD.** It adds Archipelago and a randomizer on top of
> HALBERD. **If you just want to play Kirby 64 normally, use the original HALBERD by JR3DFUL:
> <https://github.com/JR3DFUL/HALBERD>.** This fork follows its releases (it's on HALBERD 0.3.2
> now) and can still play the normal game, but the original is where HALBERD itself is made.
> Please report problems with the normal game there, and Archipelago or randomizer problems here.

<table>
  <tr>
    <td width="50%"><a href="assets/screenshots/piggyback-mine-cart.jpg"><img alt="Four Kirbys riding on each other in a mine cart, among glowing crystals" src="assets/screenshots/piggyback-mine-cart.jpg"></a></td>
    <td width="50%"><a href="assets/screenshots/kirby-forest.jpg"><img alt="Kirby walking through an autumn forest" src="assets/screenshots/kirby-forest.jpg"></a></td>
  </tr>
  <tr>
    <td width="50%"><a href="assets/screenshots/abilities-water.jpg"><img alt="Four Kirbys using their abilities by reflecting water" src="assets/screenshots/abilities-water.jpg"></a></td>
    <td width="50%"><a href="assets/screenshots/piggyback-beach.jpg"><img alt="A Kirby flying over the beach with two others on its head" src="assets/screenshots/piggyback-beach.jpg"></a></td>
  </tr>
</table>

<p align="center">Up to 4 Player Co-Op, with path tracing, bloom, depth of field and motion blur.</p>

> [!IMPORTANT]
> The game isn't included. You need a legal dump of **Kirby 64: The Crystal Shards (USA)** from a
> cartridge you own. This is an unofficial fan project, not affiliated with or endorsed by
> Nintendo or HAL Laboratory. Kirby is a trademark of Nintendo and HAL Laboratory.

## Download

> [!WARNING]
> **HALBERD Archipelago is still being tested, and not everything has been checked.** Expect bugs, and
> please report them in [Issues](https://github.com/Soulphraser/HALBERD-Archipelago/issues).

Get it from the [Releases page](https://github.com/Soulphraser/HALBERD-Archipelago/releases): the
newest **test release**, or a **pre-release** for the very latest build.

- **Windows:** `HALBERD-Archipelago-…-Windows-x64.zip`. Unzip it anywhere and run `HALBERD-Archipelago.exe`.
- **Linux:** the `.AppImage` (make it executable and run it), or the `.tar.xz`.

The first time it starts, pick your Kirby 64 ROM: the USA version, as a `.z64`, `.v64` or `.n64`
file, or a `.zip` with one inside. Other versions are rejected.

| Version | Game code | Size (.z64)      | CRC32 (.z64) | SHA-1                                      |
| ------- | --------- | ---------------- | ------------ | ------------------------------------------ |
| USA     | `NK4E`    | 33,554,432 bytes | `20a1c120`   | `6cea2d46b929a3bb347b060a77fccc83526fb855` |

Press **Esc** (or Back on a controller) at any time to open the menu. Archipelago is the
**AP** tab.

## Playing on Archipelago (step by step)

[Archipelago](https://archipelago.gg) is a multiworld randomizer: your items are spread across
everyone's games, and theirs across yours. HALBERD Archipelago connects to a room by itself:
you don't need BizHawk, an emulator or a separate client.

Kirby 64 support comes from **Silvris's Kirby 64 APWorld**. HALBERD Archipelago plays the same
seeds it generates.

### 1. Make your YAML (your options file)

1. Start HALBERD Archipelago and press **Esc**, then go to the **YAML** tab.
2. Type your **Player name**. This is your slot name in the room, so it must be different from
   everyone else's (max 16 characters).
3. Choose your options (hover one to see what it does): goal, how many Crystal Shards, stage shuffle, boss shuffle, consumables,
   Kirby's color, DeathLink and so on.
4. Changed too much? **Reset to defaults** puts every option back (your name stays).
5. Press **Save YAML**, then **Open folder** to find the file (`<your name>.yaml`).

### 2. Generate the game (whoever hosts does this)

The Kirby 64 world isn't part of the main Archipelago download yet, so the seed has to be
generated with the APWorld installed:

1. Install [Archipelago](https://github.com/ArchipelagoMW/Archipelago/releases) (0.6.7 or newer).
2. Get the Kirby 64 APWorld (`k64.apworld`) from [Silvris's releases](https://github.com/Silvris/Archipelago/releases)
   (Kirby 64 v0.4.0 or newer) and double-click it, or put it in Archipelago's `custom_worlds` folder.
3. Put everyone's YAML files in Archipelago's `Players` folder.
4. Open the **Archipelago Launcher** and click **Generate**. A `.zip` appears in the `output` folder.
5. Host it: upload that `.zip` at <https://archipelago.gg/uploads> and click **Create New Room**,
   or run it yourself with the Launcher's **Host**. You get an address like `archipelago.gg:38281`.

### 3. Connect and play

1. In HALBERD Archipelago press **Esc** and open the **AP** tab.
2. Under **Mode**, pick **Archipelago**.
3. Fill in **Server** (for example `archipelago.gg:38281`), **Slot name** (the Player name from your
   YAML) and **Password** if the room has one. Tick **DeathLink** if you want it.
4. Press **Connect**. The status turns green when you're in.
5. The first time you join a new seed, HALBERD Archipelago restarts once by itself (or shows **Restart now**)
   to open that seed's own save file. Then pick a file and play.

Next time, HALBERD Archipelago remembers the room and connects when it starts. If the connection drops, keep
playing: your checks are saved and sent when you're back online. The AP tab also shows the room's
messages, a chat box (`!hint` works there), and how far your seed has got.

**Message box:** items you get pop up in a box over the game. In the AP tab's **Messages** section
you can tick **Keep the message box on screen**, change its **opacity**, how many lines it shows
and which corner it sits in, and (on Archipelago) show everyone's messages, not only yours.

### How it plays

- **Items you receive:** copy abilities (you can only keep an ability once you have it), Power
  Combos (if split), the friends Waddle Dee, Adeleine and King Dedede (they only help once you
  have them), Crystal Shards, and filler (1-Ups, Maxim Tomatoes, food, Invincibility Candy, stars).
- **Checks:** clearing a stage, each Crystal Shard, each boss, and (if turned on) 1-Ups, food and
  stars you touch or swallow.
- **Unlocks:** a planet opens after the boss before it is beaten; a boss opens once you have
  enough Crystal Shards. Dark Star needs all three friends and enough shards.
- **Goal:** beat Zero-Two in Dark Star.
- **What's there, in the game:** Crystal Shards (and consumables, when they're checks) look like the
  item they hold: a Maxim Tomato, a 1-Up, a cake and so on. A copy ability shows its HUD icon as a
  small 3D shape (a Power Combo shows both icons side by side). Another player's item, or a friend,
  shows as a spinning 3D Archipelago logo (six coloured spheres in a ring).
  A spot you've already collected looks as usual.

## Tracker

Press **Esc**, open the **AP** tab, pick **Archipelago** or **Randomizer**, and press
**Open PopTracker**. The tracker opens in a window of its own, so it can sit beside the game or on
another screen, and it keeps itself up to date while you play:

- **Randomizer:** it follows the seed you're playing.
- **Archipelago:** it joins the room by itself, as long as the server and slot name are filled in.

It shows your abilities, friends, items, Crystal Shards and bosses, and a map of every planet:
**green** is something you can get now, **red** isn't reachable yet, **grey with a tick** is done.
Hover anything for details. The stage Kirby is in has a yellow frame.

- **Follow Kirby:** the map changes to the planet you're on.
- **Combos:** shows or hides the Power Combos. On by default when they're split into items; on other
  seeds, tick it to see every combo your abilities can make.
- **Reveal stages** (shuffled seeds): a spoiler that tells which spot each stage is at.

The tracker's pictures and maps are **Run_In_A_Week's**
[Kirby 64 Archipelago Tracker](https://github.com/RunInAWeek/Kirby-64-Archipelago-Tracker). They
aren't part of this download: HALBERD Archipelago gets them (1 MB) from that project's release page the first
time you open the tracker.

## Randomizer (offline, no server)

Want to play a randomized Kirby 64 by yourself without setting up Archipelago? Use the
randomizer. It uses the same logic as the APWorld, so every seed can be beaten.

1. Press **Esc**, open the **AP** tab and pick **Randomizer** under **Mode**.
2. Type anything as the **Seed**, or press **Random**. The same seed text with the same options
   always makes the same game, so you can race a friend.
3. Pick your options. **Reset options to defaults** undoes everything you changed.
4. Press **Make this seed and play it**, then restart when it asks (**Restart now**). Picking
   Randomizer alone doesn't switch anything until you've made a seed; if a game is ever started
   with nothing to play, a box at the top of the screen says what to do.
5. Items you find pop up on screen and in the AP tab.

**Spoiler log:** every seed's spoiler log is saved when you make it. It lists the stage layout,
boss requirements, a playthrough, and where every item is. **Save spoiler log** writes it again and
**Open spoiler folder** shows you where it is.

Pick **Normal** under Mode to go back to the regular game and your regular saves.

## Controls

| Button        | Keyboard         | Controller       |
| ------------- | ---------------- | ---------------- |
| D-pad         | Arrow keys       | D-pad            |
| Control stick | W A S D          | Left stick       |
| A             | X                | A                |
| B             | C                | X                |
| Z             | Z                | Either trigger   |
| L / R         | A / S            | Shoulder buttons |
| C buttons     | I J K L          | Right stick      |
| Start         | Enter            | Start            |
| Settings menu | Esc              | Back             |
| Fullscreen    | F11 or Alt+Enter |                  |
| Quit          | Ctrl+Q           |                  |

Esc > Controls has a page for each of the four players: keyboard or controller, and their own buttons.
The menu's tabs: **AP** (Archipelago, randomizer and tracker), **YAML**, Display, Mods, Cheats, Assets, Controls, General.

## Features

- **Graphics:** resolution scaling, supersampling, MSAA, widescreen, frame rates above 30
  (interpolated), texture filtering, FPS counter, 2D texture filters (xBRZ, ScaleFX) and
  screen filters (CRT, LCD, ScaleFX, xBRZ) from RetroArch slang presets; add your own in
  the data folder's `filters/texture` and `filters/screen`.
- **Effects:** ambient occlusion, bloom, depth of field, and motion blur.
- **Path tracing (experimental):** sun and sky shadows, bounced light, light from stars, flames, lava and
  lamps, and reflections on water, ice and crystals, on any GPU.
- **Japanese version:** its title, text, HUD and rice ball in the USA game, from your own
  Japanese ROM (Esc > General).
- **Mods:** Back to Main Menu, Boss Battles Extended, Co-Op, Crystal Tracker, Kirby Colors and
  Kirby Tweaks are included; add others, or `.bps` ROM hacks, to the `mods` folder
  ([making one](docs/mod-template)).
- **Asset packs:** textures, pictures, models, music, sounds, and lighting for path tracing; switch
  them on and put them in order in Esc > Assets. **Dump Assets** there saves the game's own, to
  [make a pack](recomp/README.md#asset-packs) from.
- **Cheats:** infinite health, lives and flight, any power, all stages and more; or paste
  GameShark codes for the USA version in Esc > Cheats.
- **Audio and controls:** volume; keyboard and controller switched on for each player, button remapping
  with the names on Xbox, PlayStation and Switch controllers, stick deadzone, rumble.
- **General:** portable mode, and an option to pause the game while the menu is open.
- **RecompLauncher support:** setup, settings on the game page, save backups, logs in crash
  reports, fullscreen in Big Picture mode, and
  [Recomp Achievements](https://github.com/elripalda/RecompAchievements) (once a list for Kirby 64
  exists).

Some settings need a restart.

## Co-op (experimental)

> [!WARNING]
> Co-op is experimental and has known bugs. To report one, include the level, what happened, and
> `halberd.log` from the data folder.

Enable it in Esc > Mods.

- 1 to 4 players, each with its own colour and HUD section.
- Press START on a controller to join. Hold START for 2 seconds to leave; you keep
  your health for when you come back. Unplugging the controller can do the same (an option,
  off by default).
- Each player joins with full health. Going down costs a life; with none left, you come back
  with half health. This can be turned off.
- The level ends only when all players are down.
- Shared camera. Players who fall behind or into a pit fly back to the group.
- Jump on another player to ride on their head. Stacks of riders go through doors together.
- After eating food, touch another player to share health.
- Players can inhale and spit each other, and combine ability stars.
- Everyone can ride King Dedede and Waddle Dee's vehicles.
- Boss Battles works in co-op, with one life each per run.
- Settings: Boss Health, Deaths Use Lives, Friendly Fire, Leave When Unplugged and Piggyback Flight Exhaustion.

Known issues: little testing with more than two controllers, and some boss and helper scenes were
only partly tested.

## Saves

Saves, `settings.toml` and `halberd.log` are stored in the data folder. Archipelago and randomizer
files go in its `archipelago` folder (YAMLs in `archipelago/yamls`, spoiler logs in
`archipelago/spoilers`), and each seed gets its own save in `saves/archipelago`, so your normal
saves are never touched.

| System         | Data folder                                    |
| -------------- | ---------------------------------------------- |
| Windows        | `%APPDATA%\halberd-recomp\`                    |
| Linux          | `~/.local/share/halberd-recomp/`               |
| macOS          | `~/Library/Application Support/halberd-recomp/` |
| RecompLauncher | `recompdata` in the game's folder              |

For portable mode, turn on Esc > General > Portable Mode, or create an empty file named `portable.txt` next to the program (the `.exe`, the
AppImage or `HALBERD.app`). HALBERD Archipelago then keeps everything in a `halberd-data` folder beside it.

## Building from source

No game files are needed to build. On Debian or Ubuntu:

```sh
sudo apt install cmake ninja-build clang lld python3 git \
     libsdl2-dev libvulkan-dev libgtk-3-dev libx11-dev libxrandr-dev
git clone https://github.com/Soulphraser/HALBERD-Archipelago && cd HALBERD-Archipelago
recomp/build.sh
recomp/build/HALBERD-Archipelago /path/to/your/kirby64.z64
```

Windows and macOS instructions are in [`recomp/README.md`](recomp/README.md) under "Other
platforms". Or run `Play HALBERD.bat` (Windows), `Play HALBERD.command` (macOS) or
`play-halberd.sh` (Linux), which install the build tools (after asking), build and start HALBERD Archipelago.

## Reporting problems

Archipelago or randomizer problems: open an issue
[here](https://github.com/Soulphraser/HALBERD-Archipelago/issues). Problems with the normal game:
check them on the [original HALBERD](https://github.com/JR3DFUL/HALBERD) first. Don't attach ROMs,
saves or anything made from the ROM.

## Credits

- **[JR3DFUL](https://github.com/JR3DFUL)**: [HALBERD](https://github.com/JR3DFUL/HALBERD), the
  Kirby 64 PC port this is built on, and the Kirby 64 decompilation it uses.
- **[Silvris](https://github.com/Silvris)**: the
  [Kirby 64 APWorld](https://github.com/Silvris/Archipelago). Everything Archipelago here comes from
  that work: the items, locations, logic, slot data, the base patch's rules (friends, consumables,
  DeathLink, unlocks) and Kirby's color palettes. The offline randomizer runs the APWorld's own
  item pool and logic. Huge thanks!
- **[Run_In_A_Week](https://github.com/RunInAWeek)**: the
  [Kirby 64 Archipelago Tracker](https://github.com/RunInAWeek/Kirby-64-Archipelago-Tracker), the
  PopTracker pack whose pictures, maps and layout the tracker window shows. Thank you!
- **[PopTracker](https://github.com/black-sliver/PopTracker)** (black-sliver and contributors): the
  tracker that pack is made for, and the format it uses. HALBERD Archipelago's window reads the pack itself;
  the pack also works in PopTracker.
- **The [Archipelago](https://archipelago.gg) team and community**: the multiworld system, server
  and network protocol.
- **[N64Recomp](https://github.com/N64Recomp/N64Recomp)** and
  **[N64ModernRuntime](https://github.com/N64Recomp/N64ModernRuntime)** (Wiseguy and contributors),
  and **[RT64](https://github.com/rt64/rt64)** (Dario and contributors): the recompiler, runtime and
  renderer under HALBERD Archipelago.
- **The Kirby 64 decompilation contributors**: the game's code and symbols that HALBERD Archipelago relies on.
- Libraries: [IXWebSocket](https://github.com/machinezone/IXWebSocket),
  [Mbed TLS](https://github.com/Mbed-TLS/mbedtls), [zlib](https://github.com/madler/zlib),
  [nlohmann/json](https://github.com/nlohmann/json), [Dear ImGui](https://github.com/ocornut/imgui),
  [SDL](https://github.com/libsdl-org/SDL), [stb](https://github.com/nothings/stb), [miniz](https://github.com/richgel999/miniz)
  and the others listed in the downloads' `licenses/` folder.

## License

HALBERD Archipelago is licensed under the [GPL-3.0](COPYING) (GPL-3.0-or-later). The downloads include the
licenses of all bundled libraries in their `licenses/` folder.

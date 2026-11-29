# NFS Carbon for Android

Play your own copy of Need for Speed: Carbon on Android, natively and with touch controls made for phones.
It is not an emulator: the game's code is recompiled into native code for your phone, from your own disc, on your phone,
and runs on the runtime of [SpeedBreaker: Carbon](https://github.com/SpeedBreakerProject/speedbreaker-carbon), with its
graphics drawn through Vulkan.

**This project includes no game code, game files, disc images or keys. You need your own copy of the game.**

[Lee esta guía en español](README.es.md)

Talk with other players and ask for help in the community's [Discord](https://discord.gg/sk5xEjEMwF).

## What it does

### Display and performance

- **Your screen's whole shape:** the game fills 20:9, 19.5:9, 16:9 and 4:3 screens, with the HUD where it belongs on
  each.
- **Target FPS:** Auto (60, or 30 when the phone gets hot), 30, 60, and 90 or 120 on screens that have them: above 60 the
  game still runs its 60 steps a second (the same physics and timing) and a picture goes between each two. The FPS you
  choose never drops by itself: not for heat, not for load, not when the settings open or close. Only Auto adapts.
- **In-between pictures** at 120: **Generated** (the default) builds each one from the two pictures around it, following
  the motion, for a small part of what drawing it costs: one for each of the game's own pictures, always, so the frame
  rate stays steady and doesn't swing. **Redrawn** draws the whole scene again half-way, one a step: sharper, but each
  one costs almost a whole picture. See [what to expect](#generated-in-between-pictures-what-to-expect).
- **When the phone can't keep up**, each picture stays on screen as long as the game time it brings, so the race doesn't
  go at half and double speed in turns (a car that seems to shake). Closing the settings brings the delay from the game
  to the screen back to normal.
- **The screen follows what's shown:** at 90 or 120 the screen runs at that rate only while in-between pictures are
  shown; in the menus, the pause, loads and movies it goes to 60 Hz, which saves battery and heat, and back in the race
  the in-between pictures start again within a second.
- **3D resolution racing:** the race's 3D scene at 25 % to 100 % of the internal resolution, while the HUD and the text
  stay sharp. **Scaling filter:** bicubic, linear, sharp pixels or FSR 1.
- **Low-end mode** (Auto, On, Off): less resolution and fewer effects on weaker phones; Auto turns it on by itself where it
  is needed.
- **Low-end mode** also has **Toaster** and **Brick**, the lowest of everything for the smallest phones (Brick takes the
  textures down to a quarter of their size).
- **The game's detail:** world detail, car reflections (down to Off), road reflection, motion blur, shadows, bloom and
  particles, each on its own, most of them at once.
- **Field of view:** the driving cameras' field of view from 75 % to 130 % (100 % is the game's).
- **Steady frame rate** (an even 60 or an even 30) and **Frame generation** at 30 (60 shown) and at 60 (it fills every
  refresh the game misses: a steady 60 even when the phone holds the game back, with about 33 ms more delay while it
  generates), both off by default.
- **Colour:** ready-made styles (Vivid, Cinema, Neon night, Warm, Black and white), or contrast, saturation, gamma,
  temperature, hue and tint by hand, with three presets of your own. **PS1 mode**, for the fun of it: a low-resolution
  grid, 15-bit colour, dithering, scanlines and wobbling vertices.
- **GPU driver:** a driver of your own (Turnip and the like, as the emulators' packages come); if it doesn't start, the
  app goes back to the system's by itself.

### Touch controls

- Made for a racing game, not a controller drawn on the screen: steering on the left (a wheel, arrows, a slider or
  tilting the phone), gas and brake on the right, with nitro, the handbrake, the speedbreaker and your crew.
- **Slide between buttons:** the button your finger landed on stays pressed while the finger is down; slide it onto
  another and that one is pressed too, until the finger leaves it. Gas and nitro, or gas and brake, with one thumb.
- **Speedbreaker** is a switch: one tap turns it on, the next one off. The button lights up only while the game has it
  on (it doesn't start below 30 mph, while crashing or with an empty bar).
- **Look around** by dragging on a free part of the screen; let go and the camera comes back.
- The controls change by themselves between the menus and a race. In the menus: tap to choose, swipe to move, two
  fingers sideways to change tabs; **Back** always goes back. **Controller-style controls** puts a D-pad and A/B/X/Y on
  the screen instead.
- **Edit controls** (Settings, **Touch**): move, resize, fade or hide each control, and the game's own HUD too (the
  minimap, the tachometer, the nitro and speedbreaker bars, the lap counter, the pursuit icons...), drawn sharp wherever
  you put it. Layouts are kept per screen shape, in profiles you can export and import.
- A **gear** next to PAUSE opens the settings; hold it for the controls editor. A long press on an empty spot hides every
  touch control, and another shows them. The game's rumble on the phone too, and your own pictures on the buttons.

### Controllers

- A controller works as soon as it connects, and the touch controls hide until you touch the screen again (the gear
  stays).
- **Mapping** of each button, stick and trigger dead zones, and vibration; face buttons by position or by label; **Map a
  controller** step by step for one the phone doesn't know; the keyboard's keys.

### Mods and cheats

- File mods over the disc, in load order; the game's own cheats (infinite nitrous, speedbreaker and crew charge, the
  360's unlocks, Castrol cash); Xenia's `.patch.toml` patches; texture packs and dumping the game's textures.

### Your save

- **Import** a save from a `.zip` or a folder (exported here, another phone's, or Xenia's) and **Export** it in Xenia's
  format; a copy of what you had is kept first. A **Save folder** of your own choosing, to sync it.

### And more

- Every screen of ours (the settings, the layout editor) pauses the game, and nothing is saved until you tap **Save**.
- If the game closes because of an error, a screen says what happened and lets you share the log; the next start is in
  a safe mode, and the one after it as usual.
- **Check for updates:** the app tells you when a new version is out (see [Official downloads](#official-downloads)).

## How well does it run?

Measured with the on-screen counter during development, at each phone's own resolution, with the settings it gets by
default:

| Device | Chip | GPU | RAM | Frames a second |
|---|---|---|---|---|
| Galaxy S25 Ultra | Snapdragon 8 Elite | Adreno 830 | 12 GB | at 120 with generated in-between pictures, in Game Booster's battery-saving profile (Samsung limits its CPU and GPU): about 90 shown in a race (45 of them the game's own); at 60 with frame generation, an even 60 |
| Anbernic RG406V | Unisoc T820 | Mali-G57 | 8 GB | about 40 in a race, about 44 in the city; at 30 with frame generation, an even 60 shown, a little lower for a few seconds in heavy stretches |
| moto g06 power | MediaTek Helio G85 | Mali-G52 MC2 | 4 GB | with Low-end mode (Auto turns it on): about 40 in a race and 49 in the city, the slowest 1 % at about 29; at 30, an even 30, with some dips when it's hot; the system keeps its screen at 60 Hz for games |

**If your phone runs hot, lower the Target FPS** to 30, or turn on Low-end mode. If it holds the game back (on a Samsung
phone, Game Booster's battery-saving profile), 60 with **Frame generation** gives an even 60.

### Generated in-between pictures: what to expect

- They are made only while the game's HUD is up (a race, the city). In the menus, the pause, the movies and the waiting
  camera you see the game's own pictures, with none between: the scene is never drawn twice. The HUD, the touch controls
  and our menus are drawn over each picture: they are never warped.
- One for each of the game's own pictures, always. Making them costs GPU, so the game's own pictures drop a little: a
  Galaxy S25 Ultra in Game Booster's battery-saving profile shows about 90 in a race, 45 of them the game's own.
- They add one refresh of delay (about 8 ms at 120 Hz).
- Where the motion can't be followed (something thin passing very fast, a light strip coming into view, a sign rushing
  past) a made picture shows a brief double outline, for one in-between picture (8 ms). If it bothers you: Settings,
  **Graphics**, **Presentation**, **In-between pictures**, **Redrawn**.
- Only at 120 Hz; at 90 you see the game's own pictures (Redrawn makes in-between pictures at 90 too).
- **Frame generation at 30** needs room on the GPU: on a phone whose GPU is already full (a moto g06 power) the game falls
  under 30 with it. There, leave it off (it comes off by default).

## What you need

- **An Android device:** Android 9 or newer, 64-bit, with Vulkan 1.1. Tested on Adreno and Mali GPUs, with 4 GB of RAM
  or more. A phone with a 32-bit Android (many Android Go phones) can't install the app: Android says something about
  "ABI".
- **Free space:** about 15 GB to set it up: your disc image (7.8 GB), the installed game (5.7 GB) and about 1 GB to build
  the game's code (the app checks before it starts). About 6 GB stay: the game, its code and the builder's files (about
  330 MB, so that an update only has to link the code again). Once the game is installed you can delete the disc image.
- **Your own copy of the game:** Need for Speed: Carbon, the **Collector's Edition for the Xbox 360, from the USA**, as a
  disc image (`.iso`) of your own disc. Other editions (the standard edition, other regions) and the PC version aren't
  supported yet.

This project does not explain how to make a disc image of your game, and does not provide game files, keys or links to
them.

## Setup

You do this once. In short:

1. Copy your disc image (`.iso`) to your phone.
2. Install the APK.
3. Open the app and choose your disc image: the app checks it, installs the game and builds the game's code on the phone.
4. Race.

Something went wrong? Most problems are in [If something goes wrong](#if-something-goes-wrong), with what to do.

### Step 1: Copy your disc image to the phone

Copy your `.iso` to the phone, for example into `Download`, with a USB cable. Any file name works. Use an image of your
own disc: disc images from other places are often modified, incomplete or of another edition, and then the app stops
with an error that says so.

### Step 2: Install the APK

Download the APK from [Releases](../../releases/latest) on your phone and open it. Android may ask you to allow installing
apps from your browser. On a Samsung phone, see also [Samsung: Game Booster](#samsung-game-booster).

### Step 3: Install the game and build its code

The app has no game code in it, so it makes yours from your own disc, once, on the phone, with no PC. Nothing of yours is
sent anywhere.

1. Open **NFS Carbon**. The first screen, **Import your game**, says what to do.
2. Tap **Import game (.iso)** and choose your `.iso`. The app checks that there is room, copies the game into its folder
   and checks all of its 78 files against the Collector's Edition's own list (a minute or two). A disc image of another
   edition, or one that is damaged or modified, is refused with a message that says which. (**Import folder** takes a
   disc you already extracted.) On Android 13 and newer it asks to show notifications: allow it, to see the progress.
3. When the import ends, the app builds the game's code by itself (**Build the code** starts it if it didn't). The first
   time it downloads its compiler, Zig 0.13.0 (about 78 MB, from PyPI, checked by its SHA-256 before it is used); nothing
   of the game is ever downloaded or sent. It translates your disc's code with XenonRecomp (in the app) and compiles it
   with the same options and profile as our builds. It took **12 minutes** on a Galaxy S25 Ultra, **13** on an Anbernic
   RG406V and **30 to 40** on a moto g06 power (4 GB of RAM). It goes on with the screen off or in another app, with its
   progress in a notification (**Cancel** stops it); warm, it goes slower, and it waits when the phone gets too hot or
   the battery too low. If it is cut, **Go on building** goes on from where it stopped (**Start over** begins again). The
   phone gets warm: keep it charging, out of its case if you can.
4. When it says it's ready, **Play** starts the game. Once the game is installed you can delete the `.iso`.

**The game's code is made from your disc: keep it for yourself and don't share it.**

Your saves and settings are kept apart, in `Android/data/com.nfsc.native/files/data`.

## Update to a new version

Download the new APK from [Releases](../../releases/latest) and open it: it installs over the app you have. Your saves,
settings, control layouts and the installed game stay. When a new version brings a new runtime, the app updates the
game's code by itself when it opens: as a rule it only links it again (a few seconds), from what it compiled the first
time; a version that changes how the code is compiled builds it again, which takes as long as the first time.
What changed in each version is in [CHANGELOG-android.md](CHANGELOG-android.md).

## Switch to the official app

Did you get the app from another website? That copy was signed by someone else. Android only installs an update signed
like the app you have, so the official APK won't go over it: Android says "App not installed" or "package conflicts with
an existing package". Do this once:

1. Keep your saves: with a file manager or a PC, copy the folder `Android/data/com.nfsc.native/files/data` somewhere else,
   such as `Download`.
2. Uninstall the copy you have.
3. Install the APK from [Releases](../../releases/latest) and set the game up again (Setup, step 3).
4. Close the app, copy the `data` folder from step 1 back into `Android/data/com.nfsc.native/files`, replacing the one
   there, and open the app.

The official APK is only on this page's [Releases](../../releases/latest): see [Official downloads](#official-downloads).

## Settings

Press your phone's **Back** (with a controller: **Back** and **Start** together) to open the settings, over the game,
which waits paused; the gear on the screen opens them too. They have eight sections, in the column at the left:
**Graphics**, **Performance**, **Touch**, **Controller**, **Sound**, **Mods & cheats**, **System** and **Credits**.
The **?** at a row's
right says what it does. Changes show at once, but are kept only when you tap **Save**; **Close** with changes asks
whether to save them. A few options say they apply at the next start.

- **Target FPS** and **In-between pictures** (Graphics, Presentation): as [above](#display-and-performance). 90 and 120
  show only on screens that have them.
- **3D resolution racing** (Graphics, Picture): 100 % is the game's internal resolution; lower is lighter on the phone.
- **Low-end mode** (Performance): Auto, On or Off.
- **Sustained performance** (Performance): steady clocks the phone can hold without overheating, a little less at its
  peak.
- **Edit controls** (Touch): the layout editor, for the touch controls and the game's HUD.
- **Verify the game's files** (System): checks the installed game against the disc's list and says what is missing or
  damaged.
- **Share the log** (System): see [If something goes wrong](#if-something-goes-wrong).
- **Check for updates** (System): see [Official downloads](#official-downloads).
- **Clear the shader cache** (System, Advanced): for a picture that shows something wrong after a GPU driver update.
- **Import save**, **Export save** and **Save folder** (System, Your save); **Restart** and **Exit game** (System, The
  app). Only **Save folder** asks for access to all files.
- **Reset this page** at the end of every tab, and **Reset this section** in each section.

## Samsung: Game Booster

Samsung's performance panel only shows for apps it recognizes as games, and an APK installed by hand doesn't count. To get
it, install the APK once from a PC with [adb](https://developer.android.com/tools/adb):

```
adb install -r -i com.nfsc.native NFS-Carbon-<version>.apk
```

Use the name of the APK you downloaded. It's optional: the game runs the same without it.

Game Booster also keeps a performance profile for each game. With the game in its battery-saving profile, Samsung limits
the CPU and GPU from about 12 s after the start, even with the phone cool, and a race at 120 gets about 45 of the
game's own pictures a second: for an even 60 there, choose 60 with **Frame generation** (Graphics, Presentation).

## If something goes wrong

| Problem | What to do |
|---|---|
| "App not installed", or "package conflicts with an existing package" | You have a copy of the app from another website, signed by someone else. Follow [Switch to the official app](#switch-to-the-official-app) |
| The installer talks about "ABI", or says the app isn't compatible | This phone runs a 32-bit Android (for example Android Go). The app needs a 64-bit one, so it can't be installed on this phone |
| The app says the disc image isn't the Collector's Edition from the USA | Only that edition is supported for now. Make the image from your own disc of that edition |
| The app says a file of the disc is missing, damaged or changed | The image is incomplete or modified. Make it again from your own disc, as [step 1](#step-1-copy-your-disc-image-to-the-phone) says |
| There isn't enough room | Free some space (see [What you need](#what-you-need)) and choose the image again |
| The build says the phone ran out of memory | Close the other apps and tap **Go on building**: it goes on with fewer compilers at a time |
| The build stopped halfway (the app was closed, the phone restarted) | Open the app and tap **Go on building** |
| It runs slowly or the phone gets hot | Lower the **Target FPS** to 30 or the **3D resolution racing**, or turn on **Low-end mode** |
| With **Frame generation** at 30 the game runs under 30 | The phone's GPU has no room for it: turn it off (Graphics, Presentation) |
| On a Samsung phone, 50 to 55 a second that feel uneven | The game may be in Game Booster's battery-saving profile (see [Samsung: Game Booster](#samsung-game-booster)): choose 60 with **Frame generation** for an even 60 |
| With 90 or 120 chosen the game runs as at 60 | The phone keeps its screen at 60 Hz for games (a moto g06 power does). The menu shows the screen's real rate |
| The game closes by itself | Close other apps: it's usually a lack of memory. Then share the log |
| A picture that shows something wrong after a GPU driver update | Settings, **System**, **Clear the shader cache** |

If it still fails, ask in the [Discord](https://discord.gg/sk5xEjEMwF) or open an [issue](../../issues) with your
device's model, the app's version and the log. **Bug reports without a log can't be looked into.** If the game closes
because of an error, a screen lets you share it; if not, it's in the settings, **System**, **Share the log** (on the
import screen, **Share the log**). If the game closed by itself, open it again and share the log from there: the session
that closed goes in. The log carries nothing of the game and no data of yours. Don't attach game files.

## Building the app

For developers; players only need the APK from Releases. On Windows (Git Bash), Linux or macOS, with the Android SDK
(platform 35) and NDK 27.0.12077973, CMake 3.25 or newer, Ninja, Python 3.10 or newer and a JDK 17:

```
sh scripts/setup_tools.sh                                    # XenonRecomp, with SpeedBreaker's patches, into tools/
sh scripts/android/build_deps.sh                             # SDL3, Vulkan-Headers, glslang and FFmpeg (XMA), once
PGO=carbon.profdata sh scripts/android/build_builder_kit.sh  # the on-phone builder's programs and its kit
sh scripts/android/build_apk.sh                              # the launcher, then Gradle: build/android/NFS-Carbon-<version>.apk
```

`carbon.profdata` is the profile the release's code is compiled with, on a PC and on the phones (counters of our own
runs, no game code); every release has it among its files. The builder's kit is the runtime compiled with it, the NDK's
pieces of the link and the headers the game's recompiled code includes, and nothing of the game: the runtime is
configured with a stub in place of the recompiled code. `scripts/android/build_game_lib.sh` builds the runtime with the
game's code (`libspeedbreaker.so`) on a PC, from the game's code you recompiled from your own disc (SpeedBreaker:
Carbon's README, Building from source); with `-DSB_PGO=<the profile> -DSB_RECOMP_ZIG=<Zig 0.13.0's zig program>` it has
the same code a phone builds. Players don't need it. `scripts/android/env.sh` says where each tool is looked for.

The version is set in one place, `android/version.properties`. Sign with your own key: a `keystore.properties`
(`storeFile`, `storePassword`, `keyAlias`, `keyPassword`) given as the Gradle property `nfscSigning` or put in
`android/`; without one you get an APK signed with Android's debug key. `android/` is the app (with the on-phone builder,
`BuilderService`), `runtime/port/` the Android port's layer over the runtime (its settings, touch controls and layout
editor), `scripts/android_builder/` the builder's tools and kit, and the rest is SpeedBreaker: Carbon (see its
[README](https://github.com/SpeedBreakerProject/speedbreaker-carbon)).

## Legal

This project is not affiliated with, endorsed by or sponsored by the Great E or the Great M. Need for Speed is a trademark
of the Great E. The Xbox 360 is a trademark of the Great M. The game is named only to say which game this app runs.

This repository and its releases contain no game code, game data, disc images or keys. Use it only with a copy of the game
you own. Requests for game files, keys or ready-made game code will be closed.

Rights holders: please open an issue to get in touch.

## Credits

- The game's recompilation, the runtime and the disc's installer come from
  [SpeedBreaker: Carbon](https://github.com/SpeedBreakerProject/speedbreaker-carbon) by project(u), on the engine of
  [SpeedBreaker](https://github.com/SpeedBreakerProject/speedbreaker) (GPL-3.0-or-later).
- They stand on [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) and
  [Unleashed Recompiled](https://github.com/hedge-dev/UnleashedRecomp) by hedge-dev, and on the
  [Xenia](https://github.com/xenia-project/xenia) project's research.
- From the same author: [MHGU for Android and PC](https://github.com/khorne-hub/gu-native) and
  [MH4U for Android and PC](https://github.com/khorne-hub/4u-native), recompiled for Android the same way.
- To build the game's code on the phone, the app uses XenonRecomp (above, MIT, in the app) and downloads
  [Zig](https://ziglang.org) 0.13.0 (MIT; with LLVM, Apache 2.0 with LLVM exceptions) the first time it runs; Zig isn't in
  the APK, and the app's **Credits** name its licenses.
- The libraries this project uses, with their licenses, are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
  Their licenses are also in the app: Settings, **Credits**, **Licences**.

## Official downloads

NFS Carbon for Android is free. The only official downloads are the links khorne-hub gives, starting with this
repository's [Releases](https://github.com/khorne-hub/carbon-native/releases). If you got it anywhere else, paid for it,
or your copy came with ads, it is not the official one. In the app, Settings, **Credits**, **GitHub** opens this page in
your browser, and **Discord** the community's [Discord](https://discord.gg/sk5xEjEMwF).

Every official APK is signed with the same key. Its certificate's SHA-256 fingerprint is:

```
EC:77:9A:03:72:50:34:5E:03:A3:6F:33:EA:EA:FC:D0:70:AE:A4:B7:D9:4B:BF:E9:F2:B1:E0:61:1E:0D:89:A5
```

To check an APK: `apksigner verify --print-certs NFS-Carbon-<version>.apk` (Android SDK build-tools). A copy signed with
another key can't be installed over the official app either, and the app says so once when it starts.

The app also tells you when a new version is out. At most once a day it asks GitHub for this repository's latest release
(nothing else is sent, not even the phone's model), and at the next start it offers to open the release page. It never
downloads or installs anything by itself. Settings, **System**, **Check for updates** turns it off.

## License

NFS Carbon for Android is free software under the [GNU General Public License, version 3](COPYING) or (at your option)
any later version, like the SpeedBreaker: Carbon runtime it builds on. The third-party parts keep their own licenses
([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md), [NOTICE](NOTICE)).

The code by khorne-hub carries [additional terms](ADDITIONAL-TERMS), which section 7 of the GPL allows. Whoever shares the
app, changed or not, must:

- keep the author's credits: the app's **Credits** page, and this file's **Credits** and **License** sections;
- mark a changed version as changed, and not present it as the official one;
- give, with the app, its license and its complete source code, as the GPL requires.

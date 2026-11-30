# Changelog: NFS Carbon for Android

(The changelog of SpeedBreaker: Carbon itself, the runtime this app builds on, is CHANGELOG.md.)

[Español más abajo](#español)

## 1.0.0.2

- **Movies and cutscenes play to the end.** From about 20 seconds into a session, the game's movies (the story's
  cutscenes, the crew's and the bosses' videos, the tutorials, the title's attract movie) could stop on one picture while
  the sound went on, and a tutorial could show the garage where its video goes. A shortcut meant for races left out the
  movie's picture. It is never taken while a movie plays now. It showed most where the game's motion blur is off (the
  low-end mode turns it off).
- **Movies keep up with their sound on slower phones.** The movie's decoder was taken for a thread loading the game's
  files and moved to the slow cores: on a moto g06 an 11-second movie took 18. It runs on the fast cores now.
- **PowerVR (and other Vulkan 1.1 drivers): the crash when the game starts drawing.** 1.0.0.1 closed itself there 3
  seconds in, on the game's first picture: the driver read the colour slots a picture doesn't use as if they were
  there. The render passes it draws with now leave those slots out, and the log says step by step how the first
  pictures' pipelines are made. (We have no PowerVR phone to try it on: tell us how it goes, with the log.)
- Older Mali drivers (Vulkan 1.1) get the settings of the newer ones (shaders made one at a time, among others).
- What Vulkan's validation layer reported on our phones, fixed: among it, the draws with clipping off asked for depth
  clamping also where the GPU doesn't offer it (moto g06).

## 1.0.0.1

- **Phones whose GPU driver is Vulkan 1.1 without dynamic rendering now show the game.** On them the game ran with its
  sound, but the screen stayed black. It now draws there with classic render passes: the same picture and the same
  speed as on the phones that have it.
- **If the graphics still can't start,** a message says so instead of a black screen, with **Share the log** right
  there (from Android 14 on, the log's folder can't be opened with a file manager).

## 1.0.0

The first version of NFS Carbon for Android: your own copy of Need for Speed: Carbon (the Collector's Edition for the
Xbox 360, from the USA), native on Android, on the runtime of SpeedBreaker: Carbon.

### Setup

- **Your disc, on your phone, with no PC:** choose your disc image (`.iso`) in the app. It checks that there is room,
  checks every file against the Collector's Edition's own list and installs the game (a minute or two), then builds the
  game's code from it on the phone: it translates your disc's code with XenonRecomp (in the app) and compiles it with
  Zig, which it downloads once (about 78 MB, checked by its SHA-256). 12 minutes on a Galaxy S25 Ultra, 13 on an Anbernic
  RG406V, 30 to 40 on a moto g06 power (4 GB). The code a phone builds is the same, byte for byte, as ours.
- It goes on in the background with the screen off, with a notification and **Cancel**; it slows down when the phone is
  warm and waits when it is too hot or the battery too low; on a 4 GB phone it starts only as many compilers as the
  memory holds. A build or an import that is cut goes on from where it stopped (**Go on building**, **Go on importing**).
- An update of the app updates the game's code by itself when it opens: as a rule a link of a few seconds.
- The app carries nothing of the game and never downloads or sends anything of it.

### Display and performance

- The game fills your whole screen (20:9, 19.5:9, 16:9, 4:3), with its HUD placed for each shape.
- **Target FPS:** Auto (60, or 30 when the phone gets hot), 30, 60, and 90 or 120 on screens that have them, with a
  picture between each two of the game's 60 steps; 90 and 120 never drop to 60 by themselves.
- **In-between pictures** at 120: **Generated** (the default) builds each one from the two around it, following the
  motion, for about 1-1.5 ms of GPU instead of almost a whole picture. **Redrawn** is sharper.
- Generated doubles the game's pictures: one generated for each of its own, always. Frame generation at 30 does the
  same (60 shown), and at 60 it fills every refresh the game misses. Redrawn: one a step, always. Nothing changes how
  many by itself, so the frame rate doesn't swing. With Generated the scene is never drawn twice: where none can be
  generated (menus, the pause, movies) you see the game's own. If the phone gets hot, lower the FPS or the graphics.
- At 120 with Generated, each made picture goes right between two of the game's and nothing holds them back: on a
  Galaxy S25 Ultra held back by its battery profile the game went from 42 to 47 pictures a second, and a picture
  reaches the screen in about 16 ms instead of 40 to 49.
- After closing our menu the pictures go on as before, with no stretch of judder or extra delay (at 30 with frame
  generation they used to stutter for 15-30 s).
- **3D resolution racing** from 25 % to 100 %, with the HUD and the text sharp; bicubic, linear, sharp-pixel or FSR 1
  scaling.
- **Low-end mode** (Auto, On, Off), and the game's own detail (world detail, car reflections, road reflection, motion
  blur) one by one; **Reflections as on the console** renews the cars' reflection 30 times a second, as on the console,
  for less.
- Made to run on Mali GPUs as well as Adreno, with phones of 4 GB of RAM in mind: the game's shaders rewritten for a
  phone's GPU with the same picture, less video memory (about 260 MB less) and memory, the game's code and the app's
  compiled with a profile of how it is played (now also from runs on a moto g06 power, covering the code that draws the
  game), the Xbox 360's tiled drawing read once, simpler models sooner for far scenery and police
  cars at low 3D resolutions, the rear-view mirror no longer drawn (look back with its button). A moto g06 power runs
  about 40 a second in a race and 49 in the city.
- On Snapdragon phones the copies of the picture between the game's passes (the scene, the floor reflection, the
  bloom and the final picture) take a fifth less of the GPU, with the same picture: in a race at 60 on a Galaxy S25
  Ultra held at 222 MHz, 4 to 8 % less GPU work for each of the game's frames.
- On phones with two big cores and the rest small (a moto g06 power), the part that turns the game's drawing into
  GPU work now goes first on its big core when the game's own drawing thread wants it too: in the same races in turns,
  it took about 1.8 ms less per frame and the game ran 0.6 frames a second faster (the dips, about the same).
- At 30 frames a second, a frame the phone finishes a little late now goes on screen one refresh later (50 ms)
  instead of two (66.7 ms), and the game keeps its speed: on a moto g06 power, in the same races in turns, the
  seconds under 28 frames went from 26 % to 17 % and the game ran about 0.8 frames a second faster.
- The stutter when a race starts (at GO, when the game brings in its textures) is shorter: the guard on the memory
  they go into now opens in stretches instead of page by page. On a moto g06 power the GO frame went from 270-360 ms
  to 200-210 ms, with the same picture; while racing nothing changes.
- Around a race's start (from the end of the opening shot to about 13 s after the GO) the phone no longer redraws,
  every frame, a clear that would leave the picture exactly as it is: one drawing pass less a frame there. On a moto g06
  power the picture is the same, checked byte for byte in the same frames (400 checks, all identical).
- On Mali phones the GPU moves less memory each racing frame (about 16 MB less, a third of what its passes load and
  store): the cars' reflection is cleared only over its own square, and the picture's step up to full size is drawn
  inside the HUD's pass. On a moto g06 power those passes take about 0.7 ms less of GPU a frame, with the same picture
  (the step up checked byte for byte in the same frames: 2,382 checks, all identical); the frame rate, about the same.
- Colour styles, contrast, saturation, gamma, temperature, hue and tint, three colour presets of your own, and a **PS1
  mode**.
- **Field of view** (Graphics, Picture): the driving cameras' field of view from 75 % to 130 % (100 % is the game's);
  cut-scenes, the garage, the menus and the HUD don't change.
- **Shadows**, **Bloom** and **Particles** on or off at once (Graphics, The game's detail), and **Car reflections: Off** for
  the smallest phones. Low-end mode adds **Toaster** and **Brick** (the lowest of everything; Brick also takes the
  textures down to a quarter of their size). With Bloom off, no still and bright copy of the race's start stays on the
  screen during the race any more.
- At 30 on a 60 Hz screen every frame now lasts exactly two refreshes. **Steady frame rate** (an even 60 or an even 30;
  at 120 with Generated, an even 30 with three made pictures between each two) and **Frame generation** at 30 (a
  picture made between each two: 60 shown) and at 60 (one made in each refresh the game's next picture doesn't reach,
  at most one between two), both off by default (Graphics, Presentation).
- Frame generation at 60 now fills every refresh the game misses: while it makes pictures, the game's go two refreshes
  later (about 33 ms more delay than without it), so the one made for a missed refresh is always ready in time. On a
  Galaxy S25 Ultra held back by its battery profile, a race shows 59-60 a second instead of 50-56.
- At 90/120 the screen now runs at that rate only while in-between pictures are shown (generated ones with the
  race's HUD up, redrawn ones always): menus, the pause, loads, movies and our settings show 60 a second, and there
  the screen goes to 60 Hz, which saves battery and heat. Back in the race, the in-between pictures start again within
  a second (after a change of the screen's rate they used to wait 10 s).
- When the phone can't keep up, each picture now stays on screen as long as the game time it brings, so the race no
  longer goes at half and double speed in turns around your car (the car that seemed to shake). Closing our settings
  brings the delay from the game to the screen back to normal (it grew with each visit).
- **GPU driver** (Graphics, GPU driver): a driver of your own, imported as the emulators' packages are (Turnip and the
  like). If it doesn't start, the app goes back to the system's by itself.
- Every tab has **Reset this page**, and each section **Reset this section**.

### Controls

- Touch controls made for racing: a wheel, arrows, a slider or tilt to steer; gas and brake as wide buttons (or the gas
  as a lever); nitro, handbrake, your crew and the speedbreaker as a switch (one tap on, the next off; lit only while
  the game has it on). Slide your thumb between buttons; drag on the screen to look around.
- They change by themselves between the menus and a race; in the menus **Back** always goes back. Controller-style
  controls as an option.
- **Edit controls:** move, resize, fade or hide every control and the game's own HUD (minimap, tachometer, bars, pursuit
  icons...), per screen shape, in profiles you can export and import. The editor's toolbar moves too: drag it by its
  title line so it never covers a control (**Bar up** / **Bar down** put it back). The HUD keeps your places after
  restarting a race too, and the rear-view mirror's empty frame no longer comes back at the top.
- The game's HUD is found in every race mode (circuit, sprint, checkpoint, drift, canyon, the city), so frame generation
  works in all of them; the canyon's points bar moves with laps and time, its gap to the rival is **Position**.
- Controllers: mapping, dead zones and vibration; the touch controls hide while one is used. **Face buttons** by position
  or by label, **Map a controller** step by step for one the phone doesn't know, and the keyboard's keys with a keyboard
  connected.
- A **gear** next to PAUSE opens the settings (hold it to edit the controls); with a controller it stays, alone.
  **Customize the game's HUD** goes straight to the HUD editor (Touch and Graphics). The FPS counter moves in the editor
  and shows the phone's temperature and thermal state.
- The game's rumble on the phone too (Touch, **Game rumble on the phone**, with its strength); a long press on an empty
  spot hides every touch control and another shows them; your own pictures on the touch buttons (Touch, **Button
  images**).
- Sliding a finger over our menus no longer lights anything up: only a tap acts.

### Mods and cheats

- A tab of its own (Settings, **Mods & cheats**), as in our Monster Hunter ports: file mods over the disc, in load order
  (**Add a mod (.zip)** or a folder); the game's own cheats (infinite nitrous, speedbreaker and crew charge, the 360's
  unlocks, Castrol cash); Xenia's `.patch.toml` patch files; texture packs and dumping the game's textures. Nothing of
  it is written into your save.

### Your save and the app

- **Your save** (System): **Import save** from a `.zip` or a folder (exported here, another phone's, or Xenia's
  `content` folder) and **Export save** to a `.zip` or a folder in Xenia's format; a copy of what you had is kept before
  anything is replaced. **Save folder**: your save in a folder you choose (to sync it), with a warning when another phone
  has it open. Only this asks for access to all files.
- **The app** (System): a **Home screen shortcut** with your own picture and name, **Restart**, **Exit game** and **Back to
  the game**. Options that apply when the game restarts are marked, and SAVE asks whether to restart now.
- Sound, **Sound in screen recordings**: the game's sound in a screen recording on phones whose fast audio path skips it.

### And more

- The settings and the editor pause the game; nothing is saved until **Save**. **Cancel** in the editor asks first when
  something changed (save, discard or keep editing).
- If the game closes because of an error, a screen says so and shares the log; the next start is in a safe mode.
- **Share the log** (Settings, System), **Verify the game's files**, **Clear the shader cache**.
- The log you share has what it takes to look into a problem without asking you: the phone and its chip, the game's
  code, every setting and each change you made, the heat and the battery, how the last runs ended, and the session
  before (where a closed game usually is). Nothing of yours and nothing of the game; under 10 MB.
- **Check for updates:** at most once a day the app asks GitHub for the latest release and tells you at the next start.
  It sends nothing else and never downloads anything by itself; Settings, System turns it off.
- Every official APK is signed with the same key (its fingerprint is in the README's **Official downloads**); a copy
  signed by someone else says so once when it starts.
- On Samsung phones, installed with `adb install -r -i com.nfsc.native`, Game Booster shows its panel and profiles.
- **The credits** at every start, for 8 seconds (a tap closes them): the version, the author and the official
  download; again from Settings, **Credits**, **Show the credits**.
- English and Spanish.

### Known issues

- Generated in-between pictures: where the motion can't be followed (something thin passing very fast, a light strip
  coming into view, a sign rushing past) the made picture shows a brief double outline instead, for one in-between
  picture (8 ms); they add one refresh of delay (about 8 ms). If it bothers you: In-between pictures, **Redrawn**.
- Making generated pictures costs GPU, so the game's own pictures drop a little. On a Galaxy S25 Ultra with the game in
  Game Booster's battery-saving profile (from about 12 s after the start Samsung limits its CPU and GPU, even with the
  phone cool), a race at 120 with Generated shows about 90 a second, 45 of them its own: the game can't keep 60 of its
  own there. For an even 60 in that profile, choose 60 with **Frame generation**.
- Frame generation at 60 adds about 33 ms of delay while it makes pictures. On an Anbernic RG406V its GPU has no room
  for it at 60 (gaps are left); 30 with frame generation gives an even 60 there.
- Frame generation at 30 needs room on the GPU: on a moto g06 power the game falls to about 23 a second with it (about
  47 shown, uneven). Leave it off there (it comes off by default).
- At 30, a moto g06 power still dips now and then when it's hot (charging, or many races in a row).
- A moto g06 power keeps the screen at 60 Hz for games, whatever the app asks: with 90 or 120 chosen the game runs as
  at 60 (no in-between pictures), and the menu says so, with the screen's real rate.
- On a moto g06 power some wide views over the city (thousands of objects at once) still drop to about 25 a second.
- Building the code takes 30 to 40 minutes on a 4 GB phone, and needs about 1 GB free besides the game.
- A GPU driver of your own may close the game, draw wrongly or not start (then the app goes back to the system's).
- On a phone with little memory, Android may close the game while the file picker is open (importing or exporting a
  save, a mod or a driver): open it again and repeat it.
- A save exported to a folder doesn't keep the files' dates (a `.zip` does).

---

## Español

## 1.0.0.2

- **Las películas y las cinemáticas se ven hasta el final.** Desde unos 20 segundos de la sesión, las películas del
  juego (las cinemáticas de la historia, los videos del equipo y de los jefes, los tutoriales, la película del título)
  podían quedarse en una imagen mientras el sonido seguía, y un tutorial podía mostrar el garaje donde va su video. Un
  atajo pensado para las carreras dejaba afuera la imagen de la película. Ahora nunca se toma mientras hay una película.
  Se notaba más con el desenfoque de movimiento del juego apagado (el modo de gama baja lo apaga).
- **Las películas siguen a su sonido en los teléfonos más lentos.** El decodificador de la película se tomaba por un hilo
  que carga los archivos del juego y se pasaba a los núcleos lentos: en un moto g06 una película de 11 segundos duraba
  18. Ahora va en los núcleos rápidos.
- **PowerVR (y otros drivers de Vulkan 1.1): el cierre cuando el juego empieza a dibujar.** La 1.0.0.1 se cerraba ahí a
  los 3 segundos, en la primera imagen del juego: el driver leía los lugares de color que una imagen no usa como si
  estuvieran. Los render passes con los que dibuja ahora los dejan afuera, y el registro cuenta paso a paso cómo se
  arman los pipelines de las primeras imágenes. (No tenemos un teléfono con PowerVR para probarlo: cuéntanos cómo
  anda, con el registro.)
- Los drivers de Mali viejos (Vulkan 1.1) usan los ajustes de los nuevos (los shaders de a uno, entre otros).
- Lo que marcaba la capa de validación de Vulkan en nuestros teléfonos, arreglado: entre eso, los dibujos sin recorte
  pedían "depth clamping" también donde la GPU no lo ofrece (moto g06).

## 1.0.0.1

- **Los teléfonos cuyo driver de la GPU es Vulkan 1.1 sin dynamic rendering ahora muestran el juego.** En ellos el
  juego andaba con su sonido, pero la pantalla quedaba negra. Ahora ahí dibuja con render passes clásicos: la misma
  imagen y la misma velocidad que en los teléfonos que lo tienen.
- **Si los gráficos igual no pueden arrancar,** un cartel lo dice en vez de la pantalla negra, con **Compartir
  registro** ahí mismo (desde Android 14 la carpeta del registro no se puede abrir con un explorador de archivos).

## 1.0.0

La primera versión de NFS Carbon para Android: tu propia copia de Need for Speed: Carbon (la Collector's Edition de Xbox
360, de EE. UU.), nativa en Android, sobre el runtime de SpeedBreaker: Carbon.

### Instalación

- **Tu disco, en tu teléfono, sin PC:** elige tu imagen de disco (`.iso`) en la app. Revisa que haya lugar, revisa cada
  archivo contra la lista propia de la Collector's Edition e instala el juego (uno o dos minutos), y después crea el
  código del juego a partir de él en el teléfono: traduce el código de tu disco con XenonRecomp (va en la app) y lo
  compila con Zig, que descarga una vez (unos 78 MB, revisado por su SHA-256). 12 minutos en un Galaxy S25 Ultra, 13 en
  una Anbernic RG406V, de 30 a 40 en un moto g06 power (4 GB). El código que crea un teléfono es igual, byte a byte, al
  nuestro.
- Sigue en segundo plano con la pantalla apagada, con una notificación y **Cancelar**; va más despacio con el teléfono
  caliente y espera si se calienta demasiado o la batería está muy baja; en un teléfono de 4 GB larga solo los
  compiladores que entran en la memoria. Un armado o una importación que se corta sigue desde donde quedó (**Seguir
  armando**, **Seguir importando**).
- Una actualización de la app actualiza el código del juego sola al abrirse: por lo general un enlace de unos segundos.
- La app no trae nada del juego y nunca descarga ni envía nada de él.

### Imagen y rendimiento

- El juego llena toda tu pantalla (20:9, 19,5:9, 16:9, 4:3), con su HUD ubicado para cada forma.
- **FPS objetivo:** Auto (60, o 30 si el teléfono se calienta), 30, 60, y 90 o 120 en las pantallas que los tienen, con
  una imagen entre cada dos de los 60 pasos del juego; 90 y 120 nunca bajan solos a 60.
- **Cuadros intermedios** a 120: **Generados** (de fábrica) arma cada uno con los dos que lo rodean, siguiendo el
  movimiento, por 1-1,5 ms de GPU en vez de casi una imagen entera. **Recalculados** es más nítido.
- Generados duplica los cuadros del juego: uno generado por cada uno propio, siempre. La generación de cuadros a 30 hace
  lo mismo (se ven 60), y a 60 rellena cada refresco que el juego pierde. Recalculados: uno por paso, siempre. Nada
  cambia la cantidad solo, así los FPS no oscilan. Con Generados la escena nunca se dibuja dos veces: donde no se puede
  generar (menús, pausa, películas) se ven los cuadros del juego. Si el teléfono se calienta, baja los FPS o los gráficos.
- A 120 con Generados, cada cuadro armado va justo entre dos del juego y nada los retiene: en un Galaxy S25 Ultra
  frenado por su perfil de batería el juego pasó de 42 a 47 cuadros por segundo, y un cuadro llega a la pantalla en
  unos 16 ms (eran 40 a 49).
- Al cerrar nuestro menú los cuadros siguen como antes, sin un rato de tirones ni más retraso (a 30 con generación de
  cuadros tironeaba 15-30 s).
- **Resolución 3D en carrera** del 25 % al 100 %, con el HUD y los textos nítidos; escalado bicúbico, lineal, de píxeles
  nítidos o FSR 1.
- **Modo gama baja** (Auto, Sí, No), y el detalle propio del juego (detalle del mundo, reflejos de los autos, reflejo
  del piso, desenfoque de movimiento) uno por uno; **Reflejos como la consola** renueva el reflejo de los autos 30 veces
  por segundo, como en la consola, por menos.
- Hecho para andar en GPU Mali además de Adreno, pensando en teléfonos de 4 GB de RAM: los shaders del juego reescritos
  para la GPU de un teléfono con la misma imagen, menos memoria de video (unos 260 MB menos) y de la otra, el código del
  juego y el de la app compilados con un perfil de cómo se juega (ahora también con corridas en un moto g06 power, que
  cubren el código que dibuja el juego), el dibujo en franjas de la Xbox 360 leído una sola vez, modelos más
  simples antes para el escenario lejano y los patrulleros a resoluciones 3D bajas, el retrovisor que ya no se dibuja
  (para mirar atrás está su botón). Un moto g06 power anda a unos 40 por segundo en carrera y 49 en la ciudad.
- En los teléfonos Snapdragon las copias de la imagen entre las pasadas del juego (la escena, el reflejo del piso, el
  resplandor y la imagen final) le cuestan a la GPU un quinto menos, con la misma imagen: en carrera a 60 en un Galaxy
  S25 Ultra clavado en 222 MHz, entre un 4 y un 8 % menos de trabajo de GPU por cada cuadro del juego.
- En los teléfonos con dos núcleos grandes y el resto chicos (un moto g06 power), la parte que convierte el dibujo del
  juego en trabajo para la GPU ahora va primero en su núcleo grande cuando el hilo que dibuja del juego también lo
  quiere: en las mismas carreras por turnos, tardó unos 1,8 ms menos por cuadro y el juego anduvo 0,6 cuadros por
  segundo más rápido (los bajones, casi iguales).
- A 30 cuadros por segundo, un cuadro que el teléfono termina un poco tarde ahora sale un refresco después (50 ms)
  y no dos (66,7 ms), y el juego mantiene su velocidad: en un moto g06 power, en las mismas carreras por turnos, los
  segundos bajo 28 cuadros pasaron del 26 % al 17 % y el juego anduvo unos 0,8 cuadros por segundo más rápido.
- El tirón al largar una carrera (en el GO, cuando el juego trae sus texturas) es más corto: la protección de la
  memoria donde van ahora se abre por tramos y no página por página. En un moto g06 power el cuadro del GO pasó de
  270-360 ms a 200-210 ms, con la misma imagen; en carrera no cambia nada.
- Alrededor de la largada (desde el final de la toma de apertura hasta unos 13 s después del GO) el teléfono ya no
  vuelve a dibujar, en cada cuadro, un borrado que dejaría la imagen exactamente igual: una pasada de dibujo menos por
  cuadro ahí. En un moto g06 power la imagen es la misma, comprobada byte por byte en los mismos cuadros (400
  comprobaciones, todas iguales).
- En los teléfonos con Mali la GPU mueve menos memoria en cada cuadro de carrera (unos 16 MB menos, un tercio de lo que
  cargan y guardan sus pasadas): el reflejo de los autos se borra solo en su propio cuadrado, y el paso de la imagen a
  tamaño completo se dibuja dentro de la pasada del HUD. En un moto g06 power esas pasadas tardan unos 0,7 ms menos de
  GPU por cuadro, con la misma imagen (el paso a tamaño completo comprobado byte por byte en los mismos cuadros: 2.382
  comprobaciones, todas iguales); los cuadros por segundo, casi iguales.
- Estilos de color, contraste, saturación, gamma, temperatura, tono y tinte, tres preajustes de color propios, y un
  **modo PS1**.
- **Campo de visión** (Gráficos, Imagen): el campo de visión de las cámaras de manejo del 75 % al 130 % (100 % es el del
  juego); las películas, el garaje, los menús y el HUD no cambian.
- **Sombras**, **Resplandor (bloom)** y **Partículas** se prenden o apagan al instante (Gráficos, Detalle del juego), y
  **Reflejos de los autos: Apagados** para los teléfonos más chicos. El modo gama baja suma **Tostadora** y **Ladrillo**
  (lo más bajo de todo; Ladrillo además baja las texturas a un cuarto de su tamaño). Con el Resplandor apagado ya no
  queda en pantalla, durante la carrera, una copia quieta y brillante de la largada.
- A 30 en una pantalla de 60 Hz cada cuadro dura ahora exactamente dos refrescos. **Ritmo parejo** (60 o 30 parejos;
  a 120 con Generados, 30 parejos con tres imágenes armadas entre cada dos) y **Generación de cuadros** a 30 (una imagen
  armada entre cada dos: se ven 60) y a 60 (una armada en cada refresco al que no llega el siguiente del juego, como
  mucho una entre dos), las dos apagadas de fábrica (Gráficos, Presentación).
- La generación de cuadros a 60 ahora rellena cada refresco que el juego pierde: mientras arma imágenes, las del juego
  salen dos refrescos después (unos 33 ms más de retraso que sin ella), así la armada para el refresco perdido llega
  siempre a tiempo. En un Galaxy S25 Ultra frenado por su perfil de batería, en carrera se ven 59-60 por segundo en vez
  de 50-56.
- A 90/120 la pantalla va ahora a esa frecuencia solo mientras hay cuadros intermedios (los generados con el HUD de la
  carrera arriba, los recalculados siempre): en menús, pausa, cargas, películas y nuestros ajustes se ven 60 por
  segundo, y ahí la pantalla pasa a 60 Hz, que gasta menos batería y calienta menos. Al volver a la carrera los cuadros
  intermedios vuelven en menos de un segundo (después de un cambio de frecuencia tardaban 10 s).
- Cuando el teléfono no llega, cada imagen queda ahora en pantalla tanto como el tiempo de juego que trae: la carrera
  ya no va a media y a doble velocidad alternadas alrededor del auto (el auto que parecía convulsionar). Al cerrar
  nuestros ajustes, el retraso del juego a la pantalla vuelve a lo normal (crecía con cada vuelta).
- **Driver de la GPU** (Gráficos, Driver de la GPU): un driver propio, importado como los paquetes de los emuladores
  (Turnip y parecidos). Si no arranca, la app vuelve sola al del sistema.
- Cada pestaña tiene **Restablecer esta página**, y cada sección **Restablecer esta sección**.

### Controles

- Controles táctiles pensados para correr: volante, flechas, deslizador o inclinación para doblar; acelerador y freno
  como botones anchos (o el acelerador como palanca); nitro, freno de mano, tu equipo y el speedbreaker como interruptor
  (un toque lo enciende, el siguiente lo apaga; se ilumina solo mientras el juego lo tiene encendido). Desliza el pulgar
  entre botones; arrastra en la pantalla para mirar alrededor.
- Cambian solos entre los menús y la carrera; en los menús **Volver** siempre vuelve atrás. Controles estilo mando como
  opción.
- **Editar controles:** mueve, agranda, aclara u oculta cada control y el HUD del propio juego (minimapa, tacómetro,
  barras, íconos de persecución...), para cada forma de pantalla, en perfiles que puedes exportar e importar. La barra
  del editor también se mueve: arrástrala por su título para que no tape ningún control (**Barra arriba** / **Barra
  abajo** la devuelven). El HUD mantiene tus lugares también al reiniciar una carrera, y el marco vacío del retrovisor
  ya no vuelve a aparecer arriba.
- El HUD del juego se reconoce en todos los modos (circuito, sprint, checkpoint, drift, cañón, la ciudad), así que la
  generación de cuadros funciona en todos; en el cañón la barra de puntos va con vueltas y tiempo, y la distancia al
  rival es **Posición**.
- Mandos: mapeo, zonas muertas y vibración; los controles táctiles se esconden mientras usas uno. **Botones frontales**
  por posición o por etiqueta, **Mapear un mando** paso a paso para uno que el teléfono no conoce, y las teclas del
  teclado con un teclado conectado.
- Una **tuerca** al lado de PAUSA abre los ajustes (mantenerla abre el editor de controles); con un mando queda ella
  sola. **Personalizar el HUD del juego** va directo al editor del HUD (Táctil y Gráficos). El contador de FPS se mueve
  en el editor y muestra la temperatura y el estado térmico del teléfono.
- La vibración del juego también en el teléfono (Táctil, **Vibración del juego en el teléfono**, con su fuerza); una
  pulsación larga en un lugar vacío oculta todos los controles táctiles y otra los muestra; imágenes propias en los
  botones táctiles (Táctil, **Imágenes de los botones**).
- Deslizar el dedo por nuestros menús ya no ilumina nada: solo un toque actúa.

### Mods y trucos

- Una pestaña propia (Ajustes, **Mods y trucos**), como en nuestros ports de Monster Hunter: mods de archivos sobre el
  disco, en orden de carga (**Agregar un mod (.zip)** o una carpeta); los trucos del propio juego (nitro, speedbreaker y
  carga del equipo infinitos, los desbloqueos de la 360, dinero de Castrol); archivos de parches `.patch.toml` de Xenia;
  packs de texturas y el volcado de las texturas del juego. Nada de eso se graba en tu partida.

### Tu partida y la app

- **Tu partida** (Sistema): **Importar partida** desde un `.zip` o una carpeta (exportada acá, la de otro teléfono o la
  carpeta `content` de Xenia) y **Exportar partida** a un `.zip` o una carpeta con el formato de Xenia; antes de
  reemplazar nada queda una copia de la que tenías. **Carpeta de partidas**: tu partida en una carpeta que elijas (para
  sincronizarla), con un aviso si otro teléfono la tiene abierta. Solo esto pide acceso a todos los archivos.
- **La app** (Sistema): **Acceso directo en el inicio** con tu propia imagen y nombre, **Reiniciar**, **Salir del juego** y
  **Volver al juego**. Las opciones que se aplican al reiniciar el juego tienen su marca, y GUARDAR pregunta si reiniciar
  ahora.
- Sonido, **Sonido en grabaciones de pantalla**: el sonido del juego en una grabación de pantalla en los teléfonos donde
  el camino rápido del audio la saltea.

### Y más

- Los ajustes y el editor pausan el juego; nada se guarda hasta **Guardar**. **Cancelar** en el editor pregunta antes si
  algo cambió (guardar, descartar o seguir editando).
- Si el juego se cierra por un error, una pantalla lo dice y comparte el registro; el siguiente arranque es en un modo
  seguro.
- **Compartir registro** (Ajustes, Sistema), **Verificar archivos del juego**, **Borrar caché de shaders**.
- El registro que compartes trae lo necesario para revisar un problema sin preguntarte: el teléfono y su chip, el
  código del juego, cada ajuste y cada cambio que hiciste, el calor y la batería, cómo terminaron las últimas veces y la
  sesión anterior (donde suele estar un cierre). Nada tuyo ni del juego; menos de 10 MB.
- **Buscar actualizaciones:** una vez por día como mucho la app le pregunta a GitHub por la última release y te avisa en
  el próximo arranque. No envía nada más y nunca descarga nada sola; se apaga en Ajustes, Sistema.
- Cada APK oficial está firmada con la misma clave (su huella está en **Descargas oficiales** del README); una copia
  firmada por otra persona lo dice una vez al arrancar.
- En los Samsung, instalada con `adb install -r -i com.nfsc.native`, Game Booster muestra su panel y sus perfiles.
- **Los créditos** en cada arranque, 8 segundos (un toque los cierra): la versión, el autor y la descarga oficial; de
  nuevo desde Ajustes, **Créditos**, **Mostrar los créditos**.
- En inglés y en español.

### Problemas conocidos

- Cuadros intermedios generados: donde no se puede seguir el movimiento (algo fino que pasa muy rápido, una cinta de luz
  que aparece, un cartel que pasa al lado) la imagen armada muestra un doble contorno breve, durante un intermedio (8 ms);
  suman un refresco de retraso (unos 8 ms). Si te molesta: Cuadros intermedios, **Recalculados**.
- Armar cuadros generados cuesta GPU, así que los cuadros propios del juego bajan algo. En un Galaxy S25 Ultra con el
  juego en el perfil de ahorro de energía de Game Booster (desde unos 12 s después de abrirlo Samsung le limita la CPU y
  la GPU, aunque el teléfono esté frío), en carrera a 120 con Generados se ven unos 90 por segundo, 45 de ellos propios:
  ahí el juego no llega a 60 propios. Para 60 parejos con ese perfil, elige 60 con **Generación de cuadros**.
- La generación de cuadros a 60 suma unos 33 ms de retraso mientras arma imágenes. En una Anbernic RG406V la GPU no
  tiene lugar para ella a 60 (quedan huecos); a 30 con generación de cuadros ahí se ven 60 parejos.
- La generación de cuadros a 30 necesita lugar en la GPU: en un moto g06 power el juego baja a unos 23 por segundo con
  ella (unos 47 mostrados, desparejos). Ahí déjala apagada (viene apagada de fábrica).
- A 30, un moto g06 power todavía tiene algún bajón cuando está caliente (cargando, o muchas carreras seguidas).
- Un moto g06 power deja la pantalla en 60 Hz para los juegos, pida lo que pida la app: con 90 o 120 el juego va como
  con 60 (sin cuadros intermedios), y el menú te lo avisa con la frecuencia real de la pantalla.
- En un moto g06 power algunas vistas abiertas sobre la ciudad (miles de objetos a la vez) todavía bajan a unos 25 por
  segundo.
- Crear el código tarda de 30 a 40 minutos en un teléfono de 4 GB, y pide cerca de 1 GB libre además del juego.
- Un driver de la GPU propio puede cerrar el juego, dibujar mal o no arrancar (entonces la app vuelve sola al del
  sistema).
- En un teléfono con poca memoria, Android puede cerrar el juego mientras está abierto el selector de archivos (al
  importar o exportar una partida, un mod o un driver): ábrelo de nuevo y repítelo.
- Una partida exportada a una carpeta no conserva las fechas de los archivos (un `.zip` sí).

# NFS Carbon para Android

Juega tu propia copia de Need for Speed: Carbon en Android, de forma nativa y con controles táctiles pensados para
teléfonos. No es un emulador: el código del juego se recompila a código nativo para tu teléfono, a partir de tu propio
disco, en tu teléfono, y corre sobre el runtime de
[SpeedBreaker: Carbon](https://github.com/SpeedBreakerProject/speedbreaker-carbon), con los gráficos dibujados con Vulkan.

**Este proyecto no incluye código del juego, archivos del juego, imágenes de disco ni keys. Necesitas tu propia copia del
juego.**

[Read this guide in English](README.md)

Habla con otros jugadores y pide ayuda en el [Discord](https://discord.gg/sk5xEjEMwF) de la comunidad.

## Qué ofrece

### Imagen y rendimiento

- **Toda la forma de tu pantalla:** el juego llena pantallas 20:9, 19,5:9, 16:9 y 4:3, con el HUD donde corresponde en
  cada una.
- **FPS objetivo:** Auto (60, o 30 si el teléfono se calienta), 30, 60, y 90 o 120 en las pantallas que los tienen: por
  encima de 60 el juego sigue con sus 60 pasos por segundo (la misma física y los mismos tiempos) y va una imagen entre
  cada dos. Los FPS que eliges nunca bajan solos: ni por calor, ni por carga, ni al abrir o cerrar los ajustes. Solo Auto
  se adapta.
- **Cuadros intermedios** a 120: **Generados** (de fábrica) arma cada uno con las dos imágenes que lo rodean, siguiendo el
  movimiento, por una parte chica de lo que cuesta dibujarlo: uno por cada cuadro propio del juego, siempre, así los FPS
  van parejos y no oscilan. **Recalculados** vuelve a dibujar la escena entera a mitad de camino, uno por paso: más
  nítido, pero cada uno cuesta casi una imagen entera. Mira [qué esperar](#cuadros-intermedios-generados-qué-esperar).
- **Cuando el teléfono no llega**, cada imagen queda en pantalla tanto como el tiempo de juego que trae, así la carrera no
  va a media y a doble velocidad alternadas (un auto que parece temblar). Al cerrar los ajustes, el retraso del juego a
  la pantalla vuelve a lo normal.
- **La pantalla sigue lo que se muestra:** a 90 o 120 la pantalla va a esa frecuencia solo mientras hay cuadros
  intermedios; en los menús, la pausa, las cargas y las películas pasa a 60 Hz, que gasta menos batería y calienta menos,
  y al volver a la carrera los cuadros intermedios vuelven en menos de un segundo.
- **Resolución 3D en carrera:** la escena 3D de la carrera del 25 % al 100 % de la resolución interna, mientras el HUD y
  los textos siguen nítidos. **Filtro de escalado:** bicúbico, lineal, píxeles nítidos o FSR 1.
- **Modo gama baja** (Auto, Sí, No): menos resolución y efectos en los teléfonos más débiles; Auto lo enciende solo donde
  hace falta.
- El **modo gama baja** tiene además **Tostadora** y **Ladrillo**, lo más bajo de todo para los teléfonos más chicos
  (Ladrillo baja las texturas a un cuarto de su tamaño).
- **El detalle del juego:** detalle del mundo, reflejos de los autos (hasta Apagados), reflejo del piso, desenfoque de
  movimiento, sombras, resplandor y partículas, cada uno por su lado, la mayoría al instante.
- **Campo de visión:** el de las cámaras de manejo, del 75 % al 130 % (100 % es el del juego).
- **Ritmo parejo** (60 o 30 parejos) y **Generación de cuadros** a 30 (se ven 60) y a 60 (rellena cada refresco que el
  juego pierde: 60 parejos aunque el teléfono frene al juego, con unos 33 ms más de retraso mientras genera), los dos
  apagados de fábrica.
- **Color:** estilos listos (Vivo, Cine, Noche neón, Cálido, Blanco y negro), o contraste, saturación, gamma,
  temperatura, tono y tinte a mano, con tres preajustes propios. **Modo PS1**, por diversión: una grilla de baja
  resolución, color de 15 bits, tramado, líneas de barrido y vértices que tiemblan.
- **Driver de la GPU:** un driver propio (Turnip y parecidos, como vienen los paquetes de los emuladores); si no arranca,
  la app vuelve sola al del sistema.

### Controles táctiles

- Pensados para un juego de carreras, no un mando dibujado en la pantalla: dirección a la izquierda (volante, flechas,
  deslizador o inclinando el teléfono), acelerador y freno a la derecha, con nitro, freno de mano, speedbreaker y tu
  equipo.
- **Deslizar entre botones:** el botón donde apoyaste el dedo queda apretado mientras no lo levantes; si lo deslizas a
  otro, ese también se aprieta, hasta que el dedo sale de encima. Acelerador y nitro, o acelerador y freno, con un solo
  pulgar.
- **Speedbreaker** es un interruptor: un toque lo enciende y el siguiente lo apaga. El botón se ilumina solo mientras el
  juego lo tiene encendido (no arranca por debajo de 30 mph, chocando o con la barra vacía).
- **Mirar alrededor** arrastrando en una parte libre de la pantalla; al soltar, la cámara vuelve.
- Los controles cambian solos entre los menús y la carrera. En los menús: toca para elegir, desliza para moverte, dos
  dedos de costado para cambiar de pestaña; **Volver** siempre vuelve atrás. **Controles estilo mando** pone en cambio
  una cruceta y A/B/X/Y en la pantalla.
- **Editar controles** (Ajustes, **Táctil**): mueve, agranda, aclara u oculta cada control, y también el HUD del propio
  juego (el minimapa, el tacómetro, las barras de nitro y speedbreaker, las vueltas, los íconos de persecución...),
  dibujado nítido donde lo dejes. La distribución se guarda para cada forma de pantalla, en perfiles que puedes exportar e
  importar.
- Una **tuerca** al lado de PAUSA abre los ajustes; mantenerla abre el editor de controles. Una pulsación larga en un
  lugar vacío oculta todos los controles táctiles, y otra los muestra. La vibración del juego también en el teléfono, e
  imágenes propias en los botones.

### Mandos

- Un mando anda apenas se conecta, y los controles táctiles se esconden hasta que vuelvas a tocar la pantalla (la tuerca
  queda).
- **Mapeo** de cada botón, zonas muertas de sticks y gatillos, y vibración; botones frontales por posición o por
  etiqueta; **Mapear un mando** paso a paso para uno que el teléfono no conoce; las teclas del teclado.

### Mods y trucos

- Mods de archivos sobre el disco, en orden de carga; los trucos del propio juego (nitro, speedbreaker y carga del
  equipo infinitos, los desbloqueos de la 360, dinero de Castrol); parches `.patch.toml` de Xenia; packs de texturas y el
  volcado de las texturas del juego.

### Tu partida

- **Importar** una partida desde un `.zip` o una carpeta (exportada acá, la de otro teléfono o la de Xenia) y
  **Exportarla** con el formato de Xenia; antes queda una copia de la que tenías. Una **Carpeta de partidas** que elijas,
  para sincronizarla.

### Y más

- Toda pantalla nuestra (los ajustes, el editor de controles) pausa el juego, y nada se guarda hasta que tocas
  **Guardar**.
- Si el juego se cierra por un error, una pantalla dice qué pasó y te deja compartir el registro; el siguiente arranque
  es en un modo seguro, y el que sigue, normal.
- **Buscar actualizaciones:** la app te avisa cuando sale una versión nueva (mira [Descargas oficiales](#descargas-oficiales)).

## ¿Qué tan bien anda?

Medido con el contador en pantalla durante el desarrollo, a la resolución propia de cada teléfono, con los ajustes que
trae de fábrica:

| Dispositivo | Chip | GPU | RAM | Cuadros por segundo |
|---|---|---|---|---|
| Galaxy S25 Ultra | Snapdragon 8 Elite | Adreno 830 | 12 GB | a 120 con cuadros intermedios generados, con el perfil de ahorro de energía de Game Booster (Samsung le limita la CPU y la GPU): unos 90 mostrados en carrera (45 de ellos propios del juego); a 60 con generación de cuadros, 60 parejos |
| Anbernic RG406V | Unisoc T820 | Mali-G57 | 8 GB | unos 40 en carrera, unos 44 en la ciudad; a 30 con generación de cuadros, 60 parejos, algo menos durante unos segundos en los tramos pesados |
| moto g06 power | MediaTek Helio G85 | Mali-G52 MC2 | 4 GB | con el modo gama baja (Auto lo enciende): unos 40 en carrera y 49 en la ciudad, el 1 % más lento en unos 29; a 30, 30 parejos, con algún bajón cuando está caliente; el sistema deja su pantalla en 60 Hz para los juegos |

**Si tu teléfono se calienta, baja el FPS objetivo** a 30, o enciende el modo gama baja. Si frena al juego (en un
Samsung, el perfil de ahorro de energía de Game Booster), 60 con **Generación de cuadros** da 60 parejos.

### Cuadros intermedios generados: qué esperar

- Se hacen solo mientras está a la vista el HUD del juego (una carrera, la ciudad). En los menús, la pausa, las películas
  y la cámara de espera se ven los cuadros del juego, sin intermedios: la escena nunca se dibuja dos veces. El HUD, los
  controles táctiles y nuestros menús se dibujan encima de cada imagen: nunca se deforman.
- Uno por cada cuadro propio del juego, siempre. Armarlos cuesta GPU, así que los cuadros propios bajan algo: un Galaxy
  S25 Ultra con el perfil de ahorro de energía de Game Booster muestra unos 90 en carrera, 45 de ellos propios del juego.
- Suman un refresco de retraso (unos 8 ms a 120 Hz).
- Donde no se puede seguir el movimiento (algo fino que pasa muy rápido, una cinta de luz que aparece, un cartel que pasa
  al lado) la imagen armada muestra un doble contorno breve, durante un intermedio (8 ms). Si te molesta: Ajustes,
  **Gráficos**, **Presentación**, **Cuadros intermedios**, **Recalculados**.
- Solo a 120 Hz; a 90 se ven los cuadros del juego (Recalculados arma intermedios también a 90).
- **La generación de cuadros a 30** necesita lugar en la GPU: en un teléfono con la GPU ya llena (un moto g06 power) el
  juego baja de 30 con ella. Ahí, déjala apagada (viene apagada).

## Qué necesitas

- **Un dispositivo Android:** Android 9 o más nuevo, de 64 bits, con Vulkan 1.1. Probado con GPU Adreno y Mali, con 4 GB
  de RAM o más. Un teléfono con Android de 32 bits (muchos Android Go) no puede instalar la app: Android dice algo de
  "ABI".
- **Espacio libre:** unos 15 GB para instalarlo: tu imagen de disco (7,8 GB), el juego instalado (5,7 GB) y cerca de 1 GB
  para crear el código del juego (la app lo revisa antes de empezar). Quedan unos 6 GB: el juego, su código y los
  archivos del creador (unos 330 MB, para que una actualización solo tenga que volver a enlazar el código). Con el juego
  instalado puedes borrar la imagen de disco.
- **Tu propia copia del juego:** Need for Speed: Carbon, la **Collector's Edition de Xbox 360, de EE. UU.**, como imagen
  de disco (`.iso`) de tu propio disco. Las otras ediciones (la común, otras regiones) y la versión de PC todavía no
  están soportadas.

Este proyecto no explica cómo hacer una imagen de disco de tu juego, y no da archivos del juego, keys ni links a ellos.

## Instalación

Se hace una vez. En resumen:

1. Copia tu imagen de disco (`.iso`) al teléfono.
2. Instala la APK.
3. Abre la app y elige tu imagen de disco: la app la revisa, instala el juego y crea el código del juego en el teléfono.
4. A correr.

¿Algo salió mal? La mayoría de los problemas están en [Si algo sale mal](#si-algo-sale-mal), con qué hacer.

### Paso 1: Copia tu imagen de disco al teléfono

Copia tu `.iso` al teléfono, por ejemplo a `Download`, con un cable USB. Sirve cualquier nombre de archivo. Usa una
imagen de tu propio disco: las imágenes de otros lados muchas veces están modificadas, incompletas o son de otra edición,
y entonces la app se detiene con un error que lo dice.

### Paso 2: Instala la APK

Descarga la APK desde [Releases](../../releases/latest) en tu teléfono y ábrela. Android puede pedirte que permitas
instalar apps desde tu navegador. En un Samsung, mira también [Samsung: Game Booster](#samsung-game-booster).

### Paso 3: Instala el juego y crea su código

La app no trae código del juego, así que crea el tuyo a partir de tu propio disco, una vez, en el teléfono, sin PC. No se
envía nada tuyo a ningún lado.

1. Abre **NFS Carbon**. La primera pantalla, **Importá tu juego**, dice qué hacer.
2. Toca **Importar juego (.iso)** y elige tu `.iso`. La app revisa que haya lugar, copia el juego a su carpeta y revisa
   sus 78 archivos contra la lista propia de la Collector's Edition (uno o dos minutos). Una imagen de disco de otra
   edición, o una dañada o modificada, se rechaza con un mensaje que dice cuál. (**Importar carpeta** toma un disco que
   ya extrajiste.) En Android 13 y más nuevos pide mostrar notificaciones: permítelo, para ver el avance.
3. Cuando termina la importación, la app crea el código del juego sola (**Armar el código** lo arranca si no empezó). La
   primera vez descarga su compilador, Zig 0.13.0 (unos 78 MB, de PyPI, revisado por su SHA-256 antes de usarlo); nunca
   se descarga ni se envía nada del juego. Traduce el código de tu disco con XenonRecomp (va en la app) y lo compila con
   las mismas opciones y el mismo perfil que nuestros armados. Tardó **12 minutos** en un Galaxy S25 Ultra, **13** en una
   Anbernic RG406V y **de 30 a 40** en un moto g06 power (4 GB de RAM). Sigue con la pantalla apagada o en otra app, con
   su avance en una notificación (**Cancelar** lo detiene); caliente va más despacio, y espera si el teléfono se calienta
   demasiado o la batería está muy baja. Si se corta, **Seguir armando** sigue desde donde quedó (**Empezar de cero**
   empieza de nuevo). El teléfono se calienta: déjalo cargando, fuera de la funda si puedes.
4. Cuando dice que está listo, **Jugar** arranca el juego. Con el juego instalado puedes borrar el `.iso`.

**El código del juego se hace a partir de tu disco: guárdalo para ti y no lo compartas.**

Tus partidas y ajustes se guardan aparte, en `Android/data/com.nfsc.native/files/data`.

## Actualizar a una versión nueva

Descarga la APK nueva desde [Releases](../../releases/latest) y ábrela: se instala encima de la app que tienes. Tus
partidas, ajustes, controles y el juego instalado se quedan. Cuando una versión trae un runtime nuevo, la app actualiza
el código del juego sola al abrirse: por lo general solo lo vuelve a enlazar (unos segundos), con lo que compiló la
primera vez; una versión que cambia cómo se compila el código lo vuelve a crear, y tarda lo mismo que la primera vez.
Qué cambió en cada versión está en [CHANGELOG-android.md](CHANGELOG-android.md).

## Pasarte a la app oficial

¿Conseguiste la app en otra página? Esa copia la firmó otra persona. Android solo instala una actualización firmada igual
que la app que tienes, así que la APK oficial no se instala encima: Android dice "App no instalada" o "el paquete entra en
conflicto con un paquete existente". Haz esto una vez:

1. Guarda tus partidas: con un administrador de archivos o una PC, copia la carpeta
   `Android/data/com.nfsc.native/files/data` a otro lado, por ejemplo a `Download`.
2. Desinstala la copia que tienes.
3. Instala la APK desde [Releases](../../releases/latest) y vuelve a instalar el juego (Instalación, paso 3).
4. Cierra la app, copia la carpeta `data` del paso 1 de vuelta a `Android/data/com.nfsc.native/files`, reemplazando la que
   hay, y abre la app.

La APK oficial está solo en las [Releases](../../releases/latest) de esta página: mira [Descargas oficiales](#descargas-oficiales).

## Ajustes

Toca **Atrás** en el teléfono (con un mando: **Back** y **Start** juntos) para abrir los ajustes, encima del juego, que
espera en pausa; la tuerca de la pantalla también los abre. Tienen ocho secciones, en la columna de la izquierda:
**Gráficos**, **Rendimiento**, **Táctil**, **Mando**, **Sonido**, **Mods y trucos**, **Sistema** y **Créditos**. El **?**
a la derecha de una fila dice qué hace. Los cambios se ven al
instante, pero se guardan solo al tocar **Guardar**; **Cerrar** con cambios pregunta si guardarlos. Algunas opciones
dicen que se aplican en el próximo arranque.

- **FPS objetivo** y **Cuadros intermedios** (Gráficos, Presentación): como se dice [arriba](#imagen-y-rendimiento). 90 y
  120 aparecen solo en las pantallas que los tienen.
- **Resolución 3D en carrera** (Gráficos, Imagen): 100 % es la resolución interna del juego; menos es más liviano para el
  teléfono.
- **Modo gama baja** (Rendimiento): Auto, Sí o No.
- **Rendimiento sostenido** (Rendimiento): frecuencias estables que el teléfono puede mantener sin calentarse, algo menos
  en su pico.
- **Editar controles** (Táctil): el editor de los controles táctiles y del HUD del juego.
- **Verificar archivos del juego** (Sistema): revisa el juego instalado contra la lista del disco y dice qué falta o está
  dañado.
- **Compartir registro** (Sistema): mira [Si algo sale mal](#si-algo-sale-mal).
- **Buscar actualizaciones** (Sistema): mira [Descargas oficiales](#descargas-oficiales).
- **Borrar caché de shaders** (Sistema, Avanzado): para una imagen que muestra algo mal después de una actualización del
  driver de la GPU.
- **Importar partida**, **Exportar partida** y **Carpeta de partidas** (Sistema, Tu partida); **Reiniciar** y **Salir del
  juego** (Sistema, La app). Solo **Carpeta de partidas** pide acceso a todos los archivos.
- **Restablecer esta página** al final de cada pestaña, y **Restablecer esta sección** en cada sección.

## Samsung: Game Booster

El panel de rendimiento de Samsung solo aparece en las apps que reconoce como juegos, y una APK instalada a mano no
cuenta. Para tenerlo, instala la APK una vez desde una PC con [adb](https://developer.android.com/tools/adb):

```
adb install -r -i com.nfsc.native NFS-Carbon-<versión>.apk
```

Usa el nombre de la APK que descargaste. Es opcional: el juego anda igual sin eso.

Game Booster también guarda un perfil de rendimiento para cada juego. Con el juego en su perfil de ahorro de energía,
Samsung limita la CPU y la GPU desde unos 12 s después de abrirlo, aunque el teléfono esté frío, y una carrera a 120 da
unos 45 cuadros propios por segundo: para 60 parejos ahí, elige 60 con **Generación de cuadros** (Gráficos,
Presentación).

## Si algo sale mal

| Problema | Qué hacer |
|---|---|
| "App no instalada", o "el paquete entra en conflicto con un paquete existente" | Tienes una copia de la app de otra página, firmada por otra persona. Sigue [Pasarte a la app oficial](#pasarte-a-la-app-oficial) |
| El instalador habla de "ABI", o dice que la app no es compatible | Este teléfono tiene un Android de 32 bits (por ejemplo Android Go). La app necesita uno de 64 bits, así que no se puede instalar en este teléfono |
| La app dice que la imagen de disco no es la Collector's Edition de EE. UU. | Por ahora solo esa edición está soportada. Haz la imagen de tu propio disco de esa edición |
| La app dice que un archivo del disco falta, está dañado o cambiado | La imagen está incompleta o modificada. Hazla de nuevo de tu propio disco, como dice el [paso 1](#paso-1-copia-tu-imagen-de-disco-al-teléfono) |
| No alcanza el espacio | Libera espacio (mira [Qué necesitas](#qué-necesitas)) y vuelve a elegir la imagen |
| El armado dice que el teléfono se quedó sin memoria | Cierra las demás apps y toca **Seguir armando**: sigue con menos compiladores a la vez |
| El armado quedó a medias (se cerró la app, se reinició el teléfono) | Abre la app y toca **Seguir armando** |
| Anda lento o el teléfono se calienta | Baja el **FPS objetivo** a 30 o la **Resolución 3D en carrera**, o enciende el **Modo gama baja** |
| Con la **Generación de cuadros** a 30 el juego anda por debajo de 30 | La GPU del teléfono no tiene lugar para ella: apágala (Gráficos, Presentación) |
| En un Samsung, 50 a 55 por segundo que se sienten desparejos | El juego puede estar en el perfil de ahorro de energía de Game Booster (mira [Samsung: Game Booster](#samsung-game-booster)): elige 60 con **Generación de cuadros** para 60 parejos |
| Con 90 o 120 el juego va como con 60 | El teléfono deja la pantalla en 60 Hz para los juegos (un moto g06 power lo hace). El menú muestra la frecuencia real de la pantalla |
| El juego se cierra solo | Cierra otras apps: suele ser falta de memoria. Después comparte el registro |
| Una imagen que muestra algo mal después de una actualización del driver de la GPU | Ajustes, **Sistema**, **Borrar caché de shaders** |

Si sigue fallando, pregunta en el [Discord](https://discord.gg/sk5xEjEMwF) o abre un [issue](../../issues) con el modelo
de tu dispositivo, la versión de la app y el registro. **Los reportes de errores sin registro no se pueden revisar.** Si
el juego se cierra por un error, una pantalla te deja compartirlo; si no, está en los ajustes, **Sistema**, **Compartir
registro** (en la pantalla de importar, **Compartir registro**). Si el juego se cerró solo, ábrelo de nuevo y comparte el
registro desde ahí: va incluida la sesión que se cerró. El registro no lleva nada del juego ni datos tuyos. No adjuntes
archivos del juego.

## Compilar la app

Para desarrolladores; los jugadores solo necesitan la APK de Releases. En Windows (Git Bash), Linux o macOS, con el SDK
de Android (plataforma 35) y el NDK 27.0.12077973, CMake 3.25 o más nuevo, Ninja, Python 3.10 o más nuevo y un JDK 17:

```
sh scripts/setup_tools.sh                                    # XenonRecomp, con los parches de SpeedBreaker, en tools/
sh scripts/android/build_deps.sh                             # SDL3, Vulkan-Headers, glslang y FFmpeg (XMA), una vez
PGO=carbon.profdata sh scripts/android/build_builder_kit.sh  # los programas del creador del teléfono y su kit
sh scripts/android/build_apk.sh                              # el lanzador, después Gradle: build/android/NFS-Carbon-<versión>.apk
```

`carbon.profdata` es el perfil con el que se compila el código de la release, en una PC y en los teléfonos (contadores de
nuestras propias corridas, sin código del juego); cada release lo trae entre sus archivos. El kit del creador es el
runtime compilado con él, las piezas del NDK para enlazar y las cabeceras que incluye el código recompilado del juego, y
nada del juego: el runtime se configura con un sustituto en lugar del código recompilado.
`scripts/android/build_game_lib.sh` compila el runtime con el código del juego (`libspeedbreaker.so`) en una PC, a partir
del código del juego que recompilaste de tu propio disco (README de SpeedBreaker: Carbon, Building from source); con
`-DSB_PGO=<el perfil> -DSB_RECOMP_ZIG=<el programa zig de Zig 0.13.0>` tiene el mismo código que crea un teléfono. Los
jugadores no lo necesitan. `scripts/android/env.sh` dice dónde se busca cada herramienta.

La versión se pone en un solo lugar, `android/version.properties`. Firma con tu propia clave: un `keystore.properties`
(`storeFile`, `storePassword`, `keyAlias`, `keyPassword`) dado como la propiedad de Gradle `nfscSigning` o puesto en
`android/`; sin él sale una APK firmada con la clave de depuración de Android. `android/` es la app (con el creador del
teléfono, `BuilderService`), `runtime/port/` la capa del port de Android sobre el runtime (sus opciones, controles
táctiles y editor), `scripts/android_builder/` las herramientas y el kit del creador, y el resto es SpeedBreaker: Carbon
(mira su [README](https://github.com/SpeedBreakerProject/speedbreaker-carbon)).

## Legal

Este proyecto no está afiliado, respaldado ni patrocinado por la Gran E ni la Gran M. Need for Speed es una marca de la
Gran E. Xbox 360 es una marca de la Gran M. El juego se nombra solo para decir qué juego corre esta app.

Este repositorio y sus releases no contienen código del juego, datos del juego, imágenes de disco ni keys. Úsalo solo con
una copia del juego que te pertenezca. Los pedidos de archivos del juego, keys o código del juego ya hecho se cerrarán.

Titulares de derechos: abran un issue para ponerse en contacto.

## Créditos

- La recompilación del juego, el runtime y el instalador del disco vienen de
  [SpeedBreaker: Carbon](https://github.com/SpeedBreakerProject/speedbreaker-carbon), de project(u), sobre el motor de
  [SpeedBreaker](https://github.com/SpeedBreakerProject/speedbreaker) (GPL-3.0-or-later).
- Se apoyan en [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) y
  [Unleashed Recompiled](https://github.com/hedge-dev/UnleashedRecomp), de hedge-dev, y en la investigación del proyecto
  [Xenia](https://github.com/xenia-project/xenia).
- Del mismo autor: [MHGU para Android y PC](https://github.com/khorne-hub/gu-native) y
  [MH4U para Android y PC](https://github.com/khorne-hub/4u-native), recompilados para Android de la misma forma.
- Para armar el código del juego en el teléfono, la app usa XenonRecomp (arriba, MIT, va en la app) y la
  primera vez descarga [Zig](https://ziglang.org) 0.13.0 (MIT; con LLVM, Apache 2.0 con excepciones de LLVM); Zig no va en
  la APK, y los **Créditos** de la app nombran sus licencias.
- Las librerías que usa este proyecto, con sus licencias, están en [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Sus
  licencias también están en la app: Ajustes, **Créditos**, **Licencias**.

## Descargas oficiales

NFS Carbon para Android es gratis. Las únicas descargas oficiales son los links que da khorne-hub, empezando por las
[Releases](https://github.com/khorne-hub/carbon-native/releases) de este repositorio. Si la bajaste de otro lado, pagaste
por ella, o tu copia vino con publicidad, no es la oficial. En la app, Ajustes, **Créditos**, **GitHub** abre esta
página en tu navegador, y **Discord** el [Discord](https://discord.gg/sk5xEjEMwF) de la comunidad.

Cada APK oficial está firmada con la misma clave. La huella SHA-256 de su certificado es:

```
EC:77:9A:03:72:50:34:5E:03:A3:6F:33:EA:EA:FC:D0:70:AE:A4:B7:D9:4B:BF:E9:F2:B1:E0:61:1E:0D:89:A5
```

Para revisar una APK: `apksigner verify --print-certs NFS-Carbon-<versión>.apk` (build-tools del SDK de Android). Una
copia firmada con otra clave tampoco se puede instalar encima de la app oficial, y la app lo dice una vez al arrancar.

La app también te avisa cuando sale una versión nueva. Una vez por día como mucho le pregunta a GitHub por la última
release de este repositorio (no se envía nada más, ni siquiera el modelo del teléfono), y en el próximo arranque ofrece
abrir la página de la release. Nunca descarga ni instala nada sola. Ajustes, **Sistema**, **Buscar actualizaciones** lo
apaga.

## Licencia

NFS Carbon para Android es software libre bajo la [Licencia Pública General de GNU, versión 3](COPYING) o (a tu
elección) cualquier versión posterior, como el runtime de SpeedBreaker: Carbon sobre el que está hecho. Las partes de
terceros conservan sus propias licencias ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md), [NOTICE](NOTICE)).

El código de khorne-hub lleva [términos adicionales](ADDITIONAL-TERMS), que la sección 7 de la GPL permite. Quien
comparta la app, cambiada o no, tiene que:

- conservar los créditos del autor: la página **Créditos** de la app, y las secciones **Créditos** y **Licencia** de este
  archivo;
- marcar una versión cambiada como cambiada, y no presentarla como la oficial;
- dar, con la app, su licencia y su código fuente completo, como pide la GPL.

// nfsc-android: the builder's words, Spanish and English. GPL-3.0-or-later (see COPYING).
package com.nfsc.port;

import java.util.Locale;

/**
 * The builder's words (the page's builder panel, BuilderService's notification): the stages, the state of a run and
 * what each failure means for the player. As the MH ports' BuilderText, for what Carbon's build needs.
 */
final class BuilderText {
    private BuilderText() {}

    static String stage(String s) {
        switch (s) {
            case "tools": return Look.L("Preparar las herramientas", "Get the tools ready");
            case "translate": return Look.L("Traducir el código de tu disco", "Translate your disc's code");
            case "compile": return Look.L("Compilar", "Compile");
            case "link": return Look.L("Armar e instalar", "Link and install");
            default: return s;
        }
    }

    /** The overall percentage: the stages weigh what they take on a phone (compiling is nearly all of it); -1 unknown. */
    static int percent(BuilderService.Job j) {
        double[] from = {0, 3, 6, 98}, span = {3, 3, 92, 2};
        int i = java.util.Arrays.asList(BuilderService.STAGES).indexOf(j.stage);
        if (i < 0)
            return -1;
        double part = j.total > 0 ? Math.min(1, (double) j.done / j.total) : 0;
        if (j.stage.equals("compile") && j.bytesTotal > 0)  // (by the size of what is compiled: the files differ 80 times)
            part = Math.min(1, (double) j.bytesDone / j.bytesTotal);
        if (j.status.equals("done"))
            return 100;
        return (int) Math.floor(from[i] + span[i] * part);
    }

    /** One line for the notification and the page: what is going on now. */
    static String status(BuilderService.Job j) {
        if (j.status.equals("paused-hot")) {
            String battery = Float.isNaN(j.batteryC) ? ""
                    : String.format(Locale.ROOT, Look.L(" (batería a %.0f °C)", " (battery at %.0f °C)"), j.batteryC);
            return Look.L("En pausa: el teléfono está muy caliente" + battery + ". Sigue solo cuando se enfríe.",
                    "Paused: the phone is too hot" + battery + ". It goes on by itself when it cools down.");
        }
        if (j.status.equals("warm"))
            return Look.L("Más despacio: el teléfono está caliente. ", "Slower: the phone is warm. ") + now(j);
        if (j.status.equals("paused-battery"))
            return Look.L("En pausa: queda poca batería. Conectá el cargador.", "Paused: the battery is low. Plug in the charger.");
        return now(j);
    }

    private static String now(BuilderService.Job j) {
        String s = stage(j.stage);
        if (j.stage.equals("tools")) {
            if (j.detail.startsWith("download:"))
                return Look.L("Descargando el compilador (Zig " + BuilderTools.ZIG_VERSION + "): ", "Downloading the compiler (Zig "
                        + BuilderTools.ZIG_VERSION + "): ") + (j.done >> 20) + " / " + (j.total >> 20) + " MB";
            if (j.detail.equals("unpack:zig"))
                return Look.L("Preparando el compilador", "Setting up the compiler");
            if (j.detail.equals("unpack:kit"))
                return Look.L("Preparando el kit de la app", "Setting up the app's kit");
            if (j.detail.equals("xex"))
                return Look.L("Revisando tu default.xex", "Checking your default.xex");
            return s;
        }
        if (j.stage.equals("translate") && j.total > 0)
            return s + ": " + j.done + " %";
        if (j.stage.equals("compile") && j.total > 0)
            return s + ": " + j.done + " / " + j.total + Look.L(" archivos", " files")
                    + (j.jobs > 0 ? Look.L(" · " + j.jobs + " a la vez", " · " + j.jobs + " at a time") : "");
        return s;
    }

    static String minutes(long ms) {
        long m = Math.max(0, ms / 60000), s = Math.max(0, ms / 1000 % 60);
        if (m >= 60)
            return String.format(Locale.ROOT, "%d h %02d min", m / 60, m % 60);
        return m > 0 ? String.format(Locale.ROOT, "%d min %02d s", m, s) : s + " s";
    }

    /** A failure in words the player can act on; the tools' own message follows it in the log. */
    static String failure(String stage, String text) {
        switch (stage) {
            case "space":
                return Look.L("No hay lugar suficiente en el teléfono. Liberá espacio (hace falta alrededor de 1 GB mientras se arma) y volvé a intentar: sigue desde donde quedó.",
                        "There isn't enough free space on the phone. Free some (it needs about 1 GB while it builds) and try again: it goes on from where it stopped.");
            case "download":
                return Look.L("No se pudo descargar el compilador. Revisá la conexión a internet y volvé a intentar: la descarga sigue desde donde quedó.",
                        "The compiler couldn't be downloaded. Check the internet connection and try again: the download goes on from where it stopped.");
            case "kit":
                return Look.L("Esta versión de la app no trae lo que hace falta para armar el código. Instalá la app de nuevo desde la página oficial.",
                        "This version of the app doesn't carry what building the code needs. Install the app again from the official page.");
            case "xex":
                return Look.L("Los archivos del juego no son los que hacen falta (Need for Speed: Carbon Collector's Edition, USA). Importá tu juego (.iso) de nuevo.",
                        "The game's files aren't the ones needed (Need for Speed: Carbon Collector's Edition, USA). Import your game (.iso) again.");
            case "memory":
                return Look.L("El teléfono se quedó sin memoria. Cerrá las demás apps y volvé a intentar: sigue desde donde quedó, de a menos archivos a la vez.",
                        "The phone ran out of memory. Close the other apps and try again: it goes on from where it stopped, fewer files at a time.");
            case "translate": case "compile": case "link":
                return Look.L("La herramienta falló al armar el código. Volvé a intentar (sigue desde donde quedó); si vuelve a fallar, compartí el registro.",
                        "The tool failed while building the code. Try again (it goes on from where it stopped); if it fails again, share the log.");
            case "install":
                return Look.L("No se pudo instalar el código del juego en el teléfono. Revisá el espacio libre y volvé a intentar.",
                        "The game's code couldn't be installed on the phone. Check the free space and try again.");
            default:
                return Look.L("El armado se detuvo. Volvé a intentar: sigue desde donde quedó.", "The build stopped. Try again: it goes on from where it stopped.");
        }
    }
}

// nfsc-android: the launcher (libnfsc_launcher.so). GPL-3.0-or-later (see COPYING).
//
// SDLActivity runs it when the game's library (libspeedbreaker.so: the runtime with the code recompiled from the
// player's own default.xex, built on a PC) isn't on the phone. The page is the activity's (MissingPage.java, in the
// app's neon look): this reports to it what the phone's GPU offers the renderer (Vulkan version, BC textures) and
// whether default.xex is in the game folder, then waits for Back. Without the page (an older activity), it draws its
// own plain page as before. Stays open until Back.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <dlfcn.h>
#include <jni.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <vulkan/vulkan.h>

static char g_gpu[256] = "GPU: ?";

static void ProbeVulkan(void)
{
    void* lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib)
    {
        snprintf(g_gpu, sizeof g_gpu, "GPU: no Vulkan");
        return;
    }
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "nfsc-launcher", 1, NULL, 0, VK_API_VERSION_1_1};
    VkInstanceCreateInfo ci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL};
    VkInstance inst;
    if (!create || create(&ci, NULL, &inst) != VK_SUCCESS)
    {
        snprintf(g_gpu, sizeof g_gpu, "GPU: vkCreateInstance failed");
        return;
    }
    PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceFeatures feats = (PFN_vkGetPhysicalDeviceFeatures)gipa(inst, "vkGetPhysicalDeviceFeatures");
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    uint32_t n = 1;
    VkPhysicalDevice dev;
    if (enumerate(inst, &n, &dev) >= 0 && n > 0)
    {
        VkPhysicalDeviceProperties p;
        VkPhysicalDeviceFeatures f;
        props(dev, &p);
        feats(dev, &f);
        snprintf(g_gpu, sizeof g_gpu, "GPU: %s, Vulkan %u.%u.%u, BC textures: %s", p.deviceName,
            VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion),
            f.textureCompressionBC ? "yes" : "NO");
    }
    destroy(inst, NULL);
    SDL_Log("nfsc launcher: %s", g_gpu);
}

// The activity's page (NfscActivity.launcherInfo): true when it shows the report.
static int ReportToPage(int haveXex)
{
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject activity = (jobject)SDL_GetAndroidActivity();
    int shown = 0;
    if (env && activity)
    {
        jclass cls = (*env)->GetObjectClass(env, activity);
        jmethodID m = cls ? (*env)->GetMethodID(env, cls, "launcherInfo", "(Ljava/lang/String;Z)Z") : NULL;
        if (m)
        {
            jstring gpu = (*env)->NewStringUTF(env, g_gpu);
            shown = (*env)->CallBooleanMethod(env, activity, m, gpu, (jboolean)(haveXex != 0)) ? 1 : 0;
            (*env)->DeleteLocalRef(env, gpu);
        }
        if ((*env)->ExceptionCheck(env))
        {
            (*env)->ExceptionClear(env);
            shown = 0;
        }
        if (cls)
            (*env)->DeleteLocalRef(env, cls);
        (*env)->DeleteLocalRef(env, activity);
    }
    return shown;
}

static int Exists(const char* dir, const char* name)
{
    char path[1024];
    struct stat st;
    snprintf(path, sizeof path, "%s/%s", dir ? dir : ".", name);
    return stat(path, &st) == 0;
}

int main(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
    {
        SDL_Log("SDL_Init: %s", SDL_GetError());
        return 1;
    }
    ProbeVulkan();
    {
        const char* dir = SDL_getenv("NFSMW_GAME_DIR");
        const int have = Exists(dir, "default.xex");
        if (ReportToPage(have))
        {
            SDL_Log("nfsc launcher: no libspeedbreaker.so; the activity's page shows it (default.xex %s)", have ? "present" : "missing");
            SDL_Event e;
            for (int running = 1; running && SDL_WaitEvent(&e);)
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_TERMINATING)
                    running = 0;
            SDL_Quit();
            return 0;
        }
    }
    SDL_Window* window;
    SDL_Renderer* renderer;
    if (!SDL_CreateWindowAndRenderer("NFS Carbon", 0, 0, SDL_WINDOW_FULLSCREEN, &window, &renderer))
    {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "NFS Carbon", "Falta el juego (y no se pudo abrir la ventana).", NULL);
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderVSync(renderer, 1);
    const char* gameDir = SDL_getenv("NFSMW_GAME_DIR");
    int haveXex = Exists(gameDir, "default.xex");
    SDL_Log("nfsc launcher: no libspeedbreaker.so; game folder %s, default.xex %s", gameDir ? gameDir : "?",
        haveXex ? "present" : "missing");
    const char* lines[] = {
        "SpeedBreaker: Carbon - Android",
        "",
        "FALTA EL JUEGO",
        "",
        "Falta el codigo del juego (libspeedbreaker.so). Se genera en la PC",
        "a partir del default.xex de TU disco (USA Collector's Edition) y se",
        "copia a:  Android/data/com.nfsc.native/files/",
        "",
        "Los archivos del disco (los 78, extraidos) van en:",
        "  Android/data/com.nfsc.native/files/game/files/",
        haveXex ? "  (default.xex: encontrado)" : "  (default.xex: no esta)",
        "",
        g_gpu,
        "",
        "Atras: salir",
    };
    const int count = (int)(sizeof lines / sizeof lines[0]);
    int running = 1;
    while (running)
    {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 500))
        {
            do
            {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_TERMINATING)
                    running = 0;
                else if (e.type == SDL_EVENT_KEY_DOWN && (e.key.scancode == SDL_SCANCODE_AC_BACK || e.key.key == SDLK_ESCAPE))
                    running = 0;
            } while (SDL_PollEvent(&e));
        }
        int w = 0, h = 0;
        SDL_GetRenderOutputSize(renderer, &w, &h);
        // The 8x8 debug font, scaled so the longest line fills about 80% of the width.
        size_t longest = 1;
        for (int i = 0; i < count; i++)
            if (strlen(lines[i]) > longest)
                longest = strlen(lines[i]);
        float scale = (w * 0.8f) / (8.0f * (float)longest);
        if (scale * 8.0f * 1.6f * count > h * 0.9f)
            scale = h * 0.9f / (8.0f * 1.6f * count);
        if (scale < 1.0f)
            scale = 1.0f;
        SDL_SetRenderScale(renderer, 1.0f, 1.0f);
        SDL_SetRenderDrawColor(renderer, 10, 12, 18, 255);
        SDL_RenderClear(renderer);
        SDL_SetRenderScale(renderer, scale, scale);
        float x = (w / scale - 8.0f * (float)longest) * 0.5f;
        float y = (h / scale - 8.0f * 1.6f * count) * 0.5f;
        for (int i = 0; i < count; i++)
        {
            if (i == 2)
                SDL_SetRenderDrawColor(renderer, 255, 140, 0, 255);  // Carbon's orange
            else if (i == 0)
                SDL_SetRenderDrawColor(renderer, 120, 170, 255, 255);
            else
                SDL_SetRenderDrawColor(renderer, 220, 220, 220, 255);
            SDL_RenderDebugText(renderer, x, y + i * 8.0f * 1.6f, lines[i]);
        }
        SDL_RenderPresent(renderer);
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}

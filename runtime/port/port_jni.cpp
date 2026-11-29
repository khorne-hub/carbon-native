// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the app's side through JNI (port_jni.h).
#ifdef __ANDROID__
#include "port_jni.h"

#include <SDL3/SDL_system.h>
#include <jni.h>

#include <SDL3/SDL_timer.h>
#include <android/api-level.h>

#include <ctime>
#include <iterator>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

namespace port
{
    std::string InstallFromLauncher(int fd, const std::string& name, const std::function<void(float, const std::string&)>& sink);
}

namespace port::jni
{
    namespace
    {
        std::mutex s_mutex;
        std::map<int, Picked> s_picked;
        Copy s_copy;

        // Calls a method of the activity: `sig` its JNI signature.
        template <typename F>
        void WithActivity(const char* name, const char* sig, F&& call)
        {
            JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
            jobject activity = static_cast<jobject>(SDL_GetAndroidActivity());
            if (!env || !activity)
                return;
            jclass cls = env->GetObjectClass(activity);
            jmethodID m = env->GetMethodID(cls, name, sig);
            if (m)
                call(env, activity, m);
            else
                fprintf(stderr, "[port] the activity has no %s%s\n", name, sig);
            if (env->ExceptionCheck())
            {
                env->ExceptionDescribe();
                env->ExceptionClear();
            }
            env->DeleteLocalRef(cls);
            env->DeleteLocalRef(activity);
        }

        std::string Str(JNIEnv* env, jstring s)
        {
            if (!s)
                return {};
            const char* c = env->GetStringUTFChars(s, nullptr);
            std::string out = c ? c : "";
            if (c)
                env->ReleaseStringUTFChars(s, c);
            return out;
        }
    }

    void Vibrate(int ms)
    {
        WithActivity("vibrate", "(I)V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m, jint(ms)); });
    }

    void ShareText(const std::string& subject, const std::string& text)
    {
        WithActivity("shareText", "(Ljava/lang/String;Ljava/lang/String;)V", [&](JNIEnv* env, jobject a, jmethodID m) {
            jstring s = env->NewStringUTF(subject.c_str()), t = env->NewStringUTF(text.c_str());
            env->CallVoidMethod(a, m, s, t);
            env->DeleteLocalRef(s);
            env->DeleteLocalRef(t);
        });
    }

    void ShareFile(const std::string& path, const std::string& mime)
    {
        WithActivity("shareFile", "(Ljava/lang/String;Ljava/lang/String;)V", [&](JNIEnv* env, jobject a, jmethodID m) {
            jstring p = env->NewStringUTF(path.c_str()), t = env->NewStringUTF(mime.c_str());
            env->CallVoidMethod(a, m, p, t);
            env->DeleteLocalRef(p);
            env->DeleteLocalRef(t);
        });
    }

    void OpenUrl(const std::string& url)
    {
        WithActivity("openUrl", "(Ljava/lang/String;)V", [&](JNIEnv* env, jobject a, jmethodID m) {
            jstring u = env->NewStringUTF(url.c_str());
            env->CallVoidMethod(a, m, u);
            env->DeleteLocalRef(u);
        });
    }

    void OpenImportPage()
    {
        WithActivity("openImportPage", "()V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m); });
    }

    void RestartGame()
    {
        WithActivity("restartGame", "()V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m); });
    }

    void PickFile(Pick kind)
    {
        WithActivity("pickFile", "(I)V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m, jint(kind)); });
    }

    bool TakePicked(Pick kind, Picked& out)
    {
        std::lock_guard lock(s_mutex);
        auto it = s_picked.find(int(kind));
        if (it == s_picked.end())
            return false;
        out = std::move(it->second);
        s_picked.erase(it);
        return true;
    }

    bool TakePickedText(Pick kind, std::string& text)
    {
        Picked p;
        if (!TakePicked(kind, p))
            return false;
        text = std::move(p.text);
        return true;
    }

    Copy FolderCopy()
    {
        std::lock_guard lock(s_mutex);
        return s_copy;
    }

    void CancelFolderCopy()
    {
        WithActivity("cancelCopy", "()V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m); });
    }

    void SetRefreshRate(float hz)
    {
        WithActivity("setRefreshRate", "(F)V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m, jfloat(hz)); });
    }

    float CurrentRefreshRate()
    {
        float hz = 0.0f;
        WithActivity("currentRefreshRate", "()F", [&](JNIEnv* env, jobject a, jmethodID m) { hz = env->CallFloatMethod(a, m); });
        return hz;
    }

    float BatteryTemperature()
    {
        float c = -1.0f;
        WithActivity("batteryTemperature", "()F", [&](JNIEnv* env, jobject a, jmethodID m) { c = env->CallFloatMethod(a, m); });
        return c;
    }

    Battery BatteryState()
    {
        Battery out;
        WithActivity("registerReceiver", "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;",
            [&](JNIEnv* env, jobject a, jmethodID m) {
                jclass filterClass = env->FindClass("android/content/IntentFilter");
                if (!filterClass)
                    return;
                jmethodID make = env->GetMethodID(filterClass, "<init>", "(Ljava/lang/String;)V");
                jstring action = env->NewStringUTF("android.intent.action.BATTERY_CHANGED");
                jobject filter = make ? env->NewObject(filterClass, make, action) : nullptr;
                jobject intent = filter ? env->CallObjectMethod(a, m, nullptr, filter) : nullptr;
                if (intent && !env->ExceptionCheck())
                {
                    jclass intentClass = env->GetObjectClass(intent);
                    jmethodID get = env->GetMethodID(intentClass, "getIntExtra", "(Ljava/lang/String;I)I");
                    auto extra = [&](const char* name) {
                        jstring key = env->NewStringUTF(name);
                        const int v = get ? env->CallIntMethod(intent, get, key, jint(-1)) : -1;
                        env->DeleteLocalRef(key);
                        return v;
                    };
                    const int level = extra("level"), scale = extra("scale"), temp = extra("temperature");
                    out.level = level >= 0 && scale > 0 ? level * 100 / scale : -1;
                    out.plugged = extra("plugged");
                    out.status = extra("status");
                    out.tempC = temp > -1000 && temp != -1 ? float(temp) / 10.0f : -1.0f;
                    env->DeleteLocalRef(intentClass);
                }
                if (env->ExceptionCheck())
                    env->ExceptionClear();
                if (intent)
                    env->DeleteLocalRef(intent);
                if (filter)
                    env->DeleteLocalRef(filter);
                env->DeleteLocalRef(action);
                env->DeleteLocalRef(filterClass);
            });
        return out;
    }

    std::string ExitHistory(int max)
    {
        std::string out;
        if (android_get_device_api_level() < 30)
            return out;
        WithActivity("getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", [&](JNIEnv* env, jobject a, jmethodID m) {
            jstring name = env->NewStringUTF("activity");
            jobject am = env->CallObjectMethod(a, m, name);
            env->DeleteLocalRef(name);
            if (!am || env->ExceptionCheck())
                return;
            jclass amClass = env->GetObjectClass(am);
            jmethodID history = env->GetMethodID(amClass, "getHistoricalProcessExitReasons", "(Ljava/lang/String;II)Ljava/util/List;");
            jobject list = history ? env->CallObjectMethod(am, history, nullptr, jint(0), jint(max)) : nullptr;
            if (list && !env->ExceptionCheck())
            {
                jclass listClass = env->GetObjectClass(list);
                jmethodID size = env->GetMethodID(listClass, "size", "()I"), get = env->GetMethodID(listClass, "get", "(I)Ljava/lang/Object;");
                const int n = size ? env->CallIntMethod(list, size) : 0;
                static const char* reasons[] = { "unknown", "it ended itself", "a signal", "low memory (the system closed it)",
                    "a Java crash", "a native crash", "not responding (ANR)", "it failed to start", "a permission changed",
                    "too many resources", "the user (swiped away or stopped)", "the user stopped it", "something it needs died",
                    "other", "frozen", "the app's state changed", "the app was updated" };
                for (int i = 0; i < n && get; i++)
                {
                    jobject info = env->CallObjectMethod(list, get, jint(i));
                    if (!info)
                        continue;
                    jclass infoClass = env->GetObjectClass(info);
                    auto callInt = [&](const char* f) {
                        jmethodID id = env->GetMethodID(infoClass, f, "()I");
                        return id ? int(env->CallIntMethod(info, id)) : -1;
                    };
                    auto callLong = [&](const char* f) {
                        jmethodID id = env->GetMethodID(infoClass, f, "()J");
                        return id ? int64_t(env->CallLongMethod(info, id)) : int64_t(-1);
                    };
                    const int reason = callInt("getReason"), status = callInt("getStatus"), importance = callInt("getImportance");
                    const int64_t when = callLong("getTimestamp"), pss = callLong("getPss"), rss = callLong("getRss");
                    char stamp[32] = "?";
                    const time_t t = time_t(when / 1000);
                    struct tm local{};
                    if (when > 0 && localtime_r(&t, &local))
                        strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
                    char line[288];
                    char statusText[48];
                    // (A status over 128 ended on signal status - 128: 139 is SIGSEGV, after our crash handler's report.)
                    if (status > 128 && status < 128 + 65)
                        snprintf(statusText, sizeof(statusText), "%d: signal %d", status, status - 128);
                    else
                        snprintf(statusText, sizeof(statusText), "%d", status);
                    snprintf(line, sizeof(line), "%s%s %s (status %s, %s, memory %lld MB PSS / %lld MB RSS)", out.empty() ? "" : "; ", stamp,
                        reason >= 0 && reason < int(std::size(reasons)) ? reasons[reason] : "?", statusText,
                        importance == 100 ? "in front" : importance <= 200 ? "visible" : importance <= 230 ? "perceptible" : "in the background",
                        (long long)(pss / 1024), (long long)(rss / 1024));
                    out += line;
                    env->DeleteLocalRef(infoClass);
                    env->DeleteLocalRef(info);
                }
                env->DeleteLocalRef(listClass);
            }
            if (env->ExceptionCheck())
                env->ExceptionClear();
            if (list)
                env->DeleteLocalRef(list);
            env->DeleteLocalRef(amClass);
            env->DeleteLocalRef(am);
        });
        return out;
    }

    int64_t PresentationDeadlineNs()
    {
        int64_t ns = 0;
        WithActivity("presentationDeadline", "()J", [&](JNIEnv* env, jobject a, jmethodID m) { ns = int64_t(env->CallLongMethod(a, m)); });
        return ns;
    }

    std::string RefreshRates()
    {
        std::string out;
        WithActivity("refreshRates", "()Ljava/lang/String;", [&](JNIEnv* env, jobject a, jmethodID m) {
            jstring s = static_cast<jstring>(env->CallObjectMethod(a, m));
            out = Str(env, s);
            if (s)
                env->DeleteLocalRef(s);
        });
        return out;
    }

    void SetSustained(bool on)
    {
        WithActivity("setSustained", "(Z)V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m, jboolean(on)); });
    }

    void KeepScreenOn(bool on)
    {
        WithActivity("keepScreenOn", "(Z)V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m, jboolean(on)); });
    }

    void ShowSaves(SaveScreen which)
    {
        WithActivity("showSaves", "(I)V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m, jint(which)); });
    }

    std::string SaveFolderShown()
    {
        std::string out;
        WithActivity("saveFolderShown", "()Ljava/lang/String;", [&](JNIEnv* env, jobject a, jmethodID m) {
            jstring s = static_cast<jstring>(env->CallObjectMethod(a, m));
            out = Str(env, s);
            if (s)
                env->DeleteLocalRef(s);
        });
        return out;
    }

    void ShowShortcut()
    {
        WithActivity("showShortcut", "()V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m); });
    }

    void ExitApp()
    {
        WithActivity("exitGame", "()V", [&](JNIEnv* env, jobject a, jmethodID m) { env->CallVoidMethod(a, m); });
    }

    // Android's own classes by JNI from here (android.view.InputDevice, android.graphics.BitmapFactory): nothing of the
    // app's, so an APK from before has all they need. A failure leaves an exception that is cleared: false / empty.
    namespace
    {
        bool Clear(JNIEnv* env)
        {
            if (!env->ExceptionCheck())
                return false;
            env->ExceptionClear();
            return true;
        }
    }

    bool KeyboardConnected()
    {
        // Development (env.txt NFSC_KEYBOARD=1): as if one were connected (adb's key events come from a virtual device).
        static const bool forced = [] { const char* v = std::getenv("NFSC_KEYBOARD"); return v && v[0] == '1'; }();
        if (forced)
            return true;
        static bool connected = false, failed = false;
        static uint64_t next = 0;
        const uint64_t now = SDL_GetTicks();
        if (failed || now < next)
            return connected;
        next = now + 2000;
        JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        if (!env || env->PushLocalFrame(64) < 0)
            return connected;
        bool found = false;
        jclass dc = env->FindClass("android/view/InputDevice");
        jmethodID ids = dc ? env->GetStaticMethodID(dc, "getDeviceIds", "()[I") : nullptr;
        jmethodID get = dc ? env->GetStaticMethodID(dc, "getDevice", "(I)Landroid/view/InputDevice;") : nullptr;
        jmethodID type = dc ? env->GetMethodID(dc, "getKeyboardType", "()I") : nullptr;
        jmethodID virt = dc ? env->GetMethodID(dc, "isVirtual", "()Z") : nullptr;
        jmethodID sources = dc ? env->GetMethodID(dc, "getSources", "()I") : nullptr;
        const bool calls = ids && get && type && virt && sources;
        jintArray list = calls && !Clear(env) ? static_cast<jintArray>(env->CallStaticObjectMethod(dc, ids)) : nullptr;
        if (Clear(env) || !list)
            failed = !calls;
        else
        {
            const jsize n = env->GetArrayLength(list);
            std::vector<jint> v(size_t(std::max<jsize>(n, 0)));
            if (n > 0)
                env->GetIntArrayRegion(list, 0, n, v.data());
            for (jint id : v)
            {
                jobject d = env->CallStaticObjectMethod(dc, get, id);
                if (Clear(env) || !d)
                    continue;
                // A real keyboard with letters (KEYBOARD_TYPE_ALPHABETIC), not the screen's (virtual) nor the volume keys.
                const bool letters = env->CallIntMethod(d, type) == 2 && !env->CallBooleanMethod(d, virt) &&
                    (env->CallIntMethod(d, sources) & 0x101) == 0x101;
                if (!Clear(env) && letters)
                    found = true;
                env->DeleteLocalRef(d);
            }
        }
        Clear(env);
        env->PopLocalFrame(nullptr);
        if (failed)
            fprintf(stderr, "[port] keyboard: Android's InputDevice can't be asked (no Keys page)\n");
        else if (found != connected)
            fprintf(stderr, "[port] keyboard %s\n", found ? "connected: Controller > Keys shows" : "gone");
        connected = found;
        return connected;
    }

    bool DecodeImage(const std::vector<uint8_t>& bytes, int maxSide, Image& out)
    {
        out = {};
        JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
        if (!env || bytes.empty() || bytes.size() > (32u << 20) || env->PushLocalFrame(32) < 0)
            return false;
        bool ok = false;
        do
        {
            jclass bf = env->FindClass("android/graphics/BitmapFactory");
            jclass oc = env->FindClass("android/graphics/BitmapFactory$Options");
            jclass bc = env->FindClass("android/graphics/Bitmap");
            if (Clear(env) || !bf || !oc || !bc)
                break;
            jmethodID decode = env->GetStaticMethodID(bf, "decodeByteArray", "([BIILandroid/graphics/BitmapFactory$Options;)Landroid/graphics/Bitmap;");
            jmethodID oinit = env->GetMethodID(oc, "<init>", "()V");
            jfieldID bounds = env->GetFieldID(oc, "inJustDecodeBounds", "Z");
            jfieldID sample = env->GetFieldID(oc, "inSampleSize", "I");
            jfieldID ow = env->GetFieldID(oc, "outWidth", "I");
            jfieldID oh = env->GetFieldID(oc, "outHeight", "I");
            jmethodID scaled = env->GetStaticMethodID(bc, "createScaledBitmap", "(Landroid/graphics/Bitmap;IIZ)Landroid/graphics/Bitmap;");
            jmethodID width = env->GetMethodID(bc, "getWidth", "()I");
            jmethodID height = env->GetMethodID(bc, "getHeight", "()I");
            jmethodID pixels = env->GetMethodID(bc, "getPixels", "([IIIIIII)V");
            jmethodID recycle = env->GetMethodID(bc, "recycle", "()V");
            if (Clear(env) || !decode || !oinit || !bounds || !sample || !ow || !oh || !scaled || !width || !height || !pixels || !recycle)
                break;
            jbyteArray data = env->NewByteArray(jsize(bytes.size()));
            if (!data || Clear(env))
                break;
            env->SetByteArrayRegion(data, 0, jsize(bytes.size()), reinterpret_cast<const jbyte*>(bytes.data()));
            jobject opts = env->NewObject(oc, oinit);
            if (!opts || Clear(env))
                break;
            // Its size first, then decoded at a power-of-two fraction near the size wanted (a photo of 4000 px isn't
            // held whole), then scaled to it.
            env->SetBooleanField(opts, bounds, JNI_TRUE);
            env->CallStaticObjectMethod(bf, decode, data, 0, jsize(bytes.size()), opts);
            const int w0 = env->GetIntField(opts, ow), h0 = env->GetIntField(opts, oh);
            if (Clear(env) || w0 <= 0 || h0 <= 0)
                break;
            int k = 1;
            while (std::max(w0, h0) / (k * 2) >= maxSide)
                k *= 2;
            env->SetBooleanField(opts, bounds, JNI_FALSE);
            env->SetIntField(opts, sample, k);
            jobject bmp = env->CallStaticObjectMethod(bf, decode, data, 0, jsize(bytes.size()), opts);
            if (Clear(env) || !bmp)
                break;
            int w = env->CallIntMethod(bmp, width), h = env->CallIntMethod(bmp, height);
            if (std::max(w, h) > maxSide)
            {
                const float f = float(maxSide) / float(std::max(w, h));
                const int sw = std::max(1, int(float(w) * f + 0.5f)), sh = std::max(1, int(float(h) * f + 0.5f));
                jobject fit = env->CallStaticObjectMethod(bc, scaled, bmp, sw, sh, JNI_TRUE);
                if (Clear(env) || !fit)
                    break;
                if (!env->IsSameObject(fit, bmp))
                    env->CallVoidMethod(bmp, recycle);
                bmp = fit;
                w = sw;
                h = sh;
            }
            if (Clear(env) || w <= 0 || h <= 0)
                break;
            jintArray px = env->NewIntArray(jsize(w * h));
            if (!px || Clear(env))
                break;
            env->CallVoidMethod(bmp, pixels, px, 0, w, 0, 0, w, h);
            env->CallVoidMethod(bmp, recycle);
            if (Clear(env))
                break;
            std::vector<jint> argb(size_t(w) * size_t(h));
            env->GetIntArrayRegion(px, 0, jsize(argb.size()), argb.data());
            out.width = w;
            out.height = h;
            out.rgba.resize(argb.size() * 4);
            for (size_t i = 0; i < argb.size(); i++)
            {
                const uint32_t c = uint32_t(argb[i]);  // (ARGB, not premultiplied)
                out.rgba[i * 4 + 0] = uint8_t(c >> 16);
                out.rgba[i * 4 + 1] = uint8_t(c >> 8);
                out.rgba[i * 4 + 2] = uint8_t(c);
                out.rgba[i * 4 + 3] = uint8_t(c >> 24);
            }
            ok = true;
        } while (false);
        Clear(env);
        env->PopLocalFrame(nullptr);
        return ok;
    }
}

// From NfscActivity (its UI thread or the copy's thread).
extern "C" JNIEXPORT void JNICALL Java_com_nfsc_port_NfscActivity_nativePicked(JNIEnv* env, jclass, jint kind, jint fd, jstring name,
    jstring path, jstring text, jstring error)
{
    port::jni::Picked p;
    p.fd = fd;
    p.name = port::jni::Str(env, name);
    p.path = port::jni::Str(env, path);
    p.text = port::jni::Str(env, text);
    p.error = port::jni::Str(env, error);
    fprintf(stderr, "[port] picked (%d): %s%s%s\n", int(kind), p.name.c_str(), p.error.empty() ? "" : ": ", p.error.c_str());
    std::lock_guard lock(port::jni::s_mutex);
    port::jni::s_picked[int(kind)] = std::move(p);
}

extern "C" JNIEXPORT void JNICALL Java_com_nfsc_port_NfscActivity_nativeCopyProgress(JNIEnv* env, jclass, jboolean running, jlong done,
    jlong total, jstring file)
{
    std::lock_guard lock(port::jni::s_mutex);
    port::jni::s_copy.running = running;
    port::jni::s_copy.done = uint64_t(done);
    port::jni::s_copy.total = uint64_t(total);
    port::jni::s_copy.file = port::jni::Str(env, file);
}
// The launcher's one-screen import (NfscActivity.nativeInstall, on its own thread, before the runtime starts):
// an image through its descriptor (closed here), or fd < 0 the game folder verified. Progress through the
// activity's static installProgress(float, String); returns "" or the error.
extern "C" JNIEXPORT jstring JNICALL Java_com_nfsc_port_NfscActivity_nativeInstall(JNIEnv* env, jclass cls, jint fd, jstring name)
{
    std::string n;
    if (name)
    {
        const char* c = env->GetStringUTFChars(name, nullptr);
        n = c ? c : "";
        if (c)
            env->ReleaseStringUTFChars(name, c);
    }
    jmethodID m = env->GetStaticMethodID(cls, "installProgress", "(FLjava/lang/String;)V");
    if (!m)
        env->ExceptionClear();
    auto sink = [&](float f, const std::string& line) {
        if (!m)
            return;
        jstring s = env->NewStringUTF(line.c_str());
        env->CallStaticVoidMethod(cls, m, jfloat(f), s);
        if (env->ExceptionCheck())
            env->ExceptionClear();
        env->DeleteLocalRef(s);
    };
    const std::string error = port::InstallFromLauncher(int(fd), n, sink);
    if (fd >= 0)
        close(fd);
    return env->NewStringUTF(error.c_str());
}
#endif

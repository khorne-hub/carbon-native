// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the app's side through JNI (port_jni.h).
#ifdef __ANDROID__
#include "port_jni.h"

#include <SDL3/SDL_system.h>
#include <jni.h>

#include <cstdio>
#include <map>
#include <mutex>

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
#endif

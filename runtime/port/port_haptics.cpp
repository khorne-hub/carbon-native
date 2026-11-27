// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: the game's rumble on the phone (port_haptics.h).
//
// Android's Vibrator by JNI (the activity's getSystemService("vibrator")), looked for once: one-shots of kRumbleMs
// renewed every kRenewMs while the game rumbles, a new strength when it moves enough, cancelled at once at 0. The usage
// is "media" (VibrationAttributes.USAGE_MEDIA on Android 13+, AudioAttributes.USAGE_GAME before), not "touch", as
// MHGU's Haptics.java: turning off the vibration on touch (Samsung's "Touch interactions") doesn't turn this off; the
// battery saver does. A motor without amplitude control (on / off only) gets shorter pulses for a weaker rumble.
#ifdef __ANDROID__
#include "port_haptics.h"
#include "port_settings.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>
#include <jni.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace port::haptics
{
    namespace
    {
        constexpr int kRumbleMs = 120;              // each one-shot's length (amplitude control)
        constexpr uint64_t kRenewMs = 90;           // renewed this often while it lasts (before it runs out: no gap)
        constexpr uint64_t kChangeMs = 20;          // a new strength at most this often
        constexpr int kChangeAmp = 20;              // and only when it moved more than this (amplitude 1..255)
        constexpr uint32_t kFloor = 1311;           // the stronger motor under 2 %: off (a fade's tail)

        int s_ready = 0;  // 0 not looked for, 1 there, -1 not (no vibrator, or the calls failed: never again)
        jobject s_vibrator = nullptr, s_attrs = nullptr;  // global refs
        jclass s_effect = nullptr;
        jmethodID s_oneShot = nullptr, s_vibrate = nullptr, s_cancel = nullptr;
        bool s_amp = false;

        int s_playing = 0;        // the strength playing (amplitude 1..255, or a pulse's ms without control); 0 none
        uint64_t s_sentMs = 0, s_dueMs = 0;
        int s_said = 0;           // rumbles logged (the first few)
        uint64_t s_onMs = 0;      // the one under way: since when, its strongest motor
        uint32_t s_peak = 0;

        bool Clear(JNIEnv* env)
        {
            if (!env->ExceptionCheck())
                return false;
            env->ExceptionClear();
            return true;
        }

        JNIEnv* Env()
        {
            if (s_ready < 0)
                return nullptr;
            JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
            if (!env || s_ready > 0)
                return env;
            jobject act = static_cast<jobject>(SDL_GetAndroidActivity());
            if (!act)
                return nullptr;  // (no activity yet: tried again later)
            s_ready = -1;
            if (env->PushLocalFrame(32) < 0)
            {
                Clear(env);
                env->DeleteLocalRef(act);
                return nullptr;
            }
            const char* why = "no vibrator";
            do
            {
                jclass build = env->FindClass("android/os/Build$VERSION");
                jfieldID sdkField = build ? env->GetStaticFieldID(build, "SDK_INT", "I") : nullptr;
                const int sdk = sdkField ? env->GetStaticIntField(build, sdkField) : 0;
                if (Clear(env) || sdk < 26)
                {
                    why = "Android 8 or later needed";
                    break;
                }
                jmethodID getService = env->GetMethodID(env->GetObjectClass(act), "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
                jobject vib = getService ? env->CallObjectMethod(act, getService, env->NewStringUTF("vibrator")) : nullptr;
                if (Clear(env) || !vib)
                    break;
                jclass vc = env->FindClass("android/os/Vibrator");
                jmethodID has = vc ? env->GetMethodID(vc, "hasVibrator", "()Z") : nullptr;
                jmethodID hasAmp = vc ? env->GetMethodID(vc, "hasAmplitudeControl", "()Z") : nullptr;
                s_cancel = vc ? env->GetMethodID(vc, "cancel", "()V") : nullptr;
                if (Clear(env) || !has || !hasAmp || !s_cancel || !env->CallBooleanMethod(vib, has) || Clear(env))
                    break;
                s_amp = env->CallBooleanMethod(vib, hasAmp) && !Clear(env);
                jclass ec = env->FindClass("android/os/VibrationEffect");
                s_oneShot = ec ? env->GetStaticMethodID(ec, "createOneShot", "(JI)Landroid/os/VibrationEffect;") : nullptr;
                if (Clear(env) || !s_oneShot)
                {
                    why = "no VibrationEffect";
                    break;
                }
                jobject attrs = nullptr;
                if (sdk >= 33)
                {
                    jclass ac = env->FindClass("android/os/VibrationAttributes");
                    jmethodID create = ac ? env->GetStaticMethodID(ac, "createForUsage", "(I)Landroid/os/VibrationAttributes;") : nullptr;
                    attrs = create ? env->CallStaticObjectMethod(ac, create, jint(19)) : nullptr;  // USAGE_MEDIA
                    s_vibrate = env->GetMethodID(vc, "vibrate", "(Landroid/os/VibrationEffect;Landroid/os/VibrationAttributes;)V");
                }
                else
                {
                    jclass bc = env->FindClass("android/media/AudioAttributes$Builder");
                    jmethodID init = bc ? env->GetMethodID(bc, "<init>", "()V") : nullptr;
                    jmethodID usage = bc ? env->GetMethodID(bc, "setUsage", "(I)Landroid/media/AudioAttributes$Builder;") : nullptr;
                    jmethodID content = bc ? env->GetMethodID(bc, "setContentType", "(I)Landroid/media/AudioAttributes$Builder;") : nullptr;
                    jmethodID build2 = bc ? env->GetMethodID(bc, "build", "()Landroid/media/AudioAttributes;") : nullptr;
                    jobject b = init ? env->NewObject(bc, init) : nullptr;
                    if (b && usage && content && build2)
                    {
                        env->CallObjectMethod(b, usage, jint(14));    // USAGE_GAME
                        env->CallObjectMethod(b, content, jint(4));   // CONTENT_TYPE_SONIFICATION
                        attrs = env->CallObjectMethod(b, build2);
                    }
                    s_vibrate = env->GetMethodID(vc, "vibrate", "(Landroid/os/VibrationEffect;Landroid/media/AudioAttributes;)V");
                }
                if (Clear(env) || !attrs || !s_vibrate)
                {
                    why = "the vibrator's calls are missing";
                    break;
                }
                s_vibrator = env->NewGlobalRef(vib);
                s_attrs = env->NewGlobalRef(attrs);
                s_effect = static_cast<jclass>(env->NewGlobalRef(ec));
                s_ready = 1;
                fprintf(stderr, "[haptics] vibrator%s (Android API %d): the game's rumble on the phone at %d %%\n",
                    s_amp ? ", amplitude control" : " (on / off only: weaker is shorter pulses)", sdk, P().phoneRumble);
            } while (false);
            Clear(env);
            env->PopLocalFrame(nullptr);
            env->DeleteLocalRef(act);
            if (s_ready < 0)
                fprintf(stderr, "[haptics] the game's rumble can't reach the phone: %s\n", why);
            return s_ready > 0 ? env : nullptr;
        }

        void OneShot(JNIEnv* env, int ms, int amp)
        {
            jobject e = env->CallStaticObjectMethod(s_effect, s_oneShot, jlong(ms), jint(amp));
            if (!Clear(env) && e)
            {
                env->CallVoidMethod(s_vibrator, s_vibrate, e, s_attrs);
                Clear(env);
            }
            if (e)
                env->DeleteLocalRef(e);
        }

        void Cancel(JNIEnv* env)
        {
            env->CallVoidMethod(s_vibrator, s_cancel);
            Clear(env);
        }

        // The strength for the game's motors (the stronger of the two, 0..65535) at the chosen %: a phone's small motor is
        // hardly felt under ~50 of 255, so a floor and a curve that lifts the weak values. Amplitude control: the
        // amplitude (1..255); on / off only: the pulse's ms out of each kRenewMs (all of it: kRumbleMs).
        int Strength(uint32_t s, int percent)
        {
            const float k = std::clamp(percent, 0, 100) / 100.0f, curve = std::pow(float(s) / 65535.0f, 0.7f);
            if (s_amp)
                return std::clamp(int(std::lround((50.0f + 205.0f * curve) * k)), 1, 255);
            const float duty = std::clamp((0.35f + 0.65f * curve) * k, 0.0f, 1.0f);
            return duty >= 0.85f ? kRumbleMs : std::max(25, int(std::lround(float(kRenewMs) * duty)));
        }
    }

    void Rumble(uint16_t low, uint16_t high, bool allowed)
    {
        const uint32_t s = std::max(low, high);
        const uint64_t now = SDL_GetTicks();
        // The log: the first few rumbles' length and strongest motor (the game's own calls, with or without the phone's).
        if (s >= kFloor && !s_onMs)
            s_onMs = now, s_peak = 0;
        if (s_onMs)
            s_peak = std::max(s_peak, s);
        if (s < kFloor && s_onMs)
        {
            if (s_said < 12)
            {
                s_said++;
                fprintf(stderr, "[haptics] the game rumbled %llu ms, strongest %u of 65535 (phone %s)\n", (unsigned long long)(now - s_onMs),
                    unsigned(s_peak), P().phoneRumble <= 0 ? "off" : s_ready > 0 ? "on" : "without a vibrator");
            }
            s_onMs = 0;
        }
        const bool on = allowed && s >= kFloor && P().phoneRumble > 0;
        if (!on && !s_playing)
            return;  // (nothing playing, nothing wanted: almost always, and no JNI)
        JNIEnv* env = Env();
        if (!env)
            return;
        if (!on)
        {
            Cancel(env);
            s_playing = 0;
            return;
        }
        const int v = Strength(s, P().phoneRumble);
        const bool change = !s_playing || (std::abs(v - s_playing) > (s_amp ? kChangeAmp : 8) && now - s_sentMs >= kChangeMs);
        if (!change && now < s_dueMs)
            return;
        if (s_amp)
            OneShot(env, kRumbleMs, v);
        else
            OneShot(env, v, -1);  // (VibrationEffect.DEFAULT_AMPLITUDE)
        s_playing = v;
        s_sentMs = now;
        s_dueMs = now + kRenewMs;
    }

    void Stop()
    {
        if (s_ready <= 0)
            return;  // (nothing was ever sent)
        if (JNIEnv* env = Env())
            Cancel(env);
        s_playing = 0;
    }

    void Sample()
    {
        if (P().phoneRumble <= 0)
            return;
        JNIEnv* env = Env();
        if (!env)
            return;
        const int v = Strength(40000, P().phoneRumble);
        if (s_amp)
            OneShot(env, 220, v);
        else
            OneShot(env, std::max(40, v * 2), -1);
        s_playing = 0;  // (a pulse of its own: the game's next rumble starts afresh)
    }
}
#endif

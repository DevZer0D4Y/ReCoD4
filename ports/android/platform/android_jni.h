#pragma once
// JNI access for the native platform modules (downloads, video, engine mode).
// All calls go to static methods of the Java class com.devz.cod4android.NativeBridge.
// On the Linux host runner there is no JVM: every helper reports failure.

#if defined(__ANDROID__)
#include <jni.h>
#endif

namespace kisak::android {

#if defined(__ANDROID__)
// Called once from JNI_OnLoad with a global reference to NativeBridge.
void InitJni(JavaVM *vm, jclass bridge);
// JNIEnv for the calling thread, attaching it (and detaching at thread exit) if needed.
JNIEnv *Env();
jclass Bridge();
// Clears and logs a pending Java exception; returns true when one was pending.
bool CheckException(JNIEnv *env, const char *where);
#endif

// Calls a static void NativeBridge method taking one String (signature "(Ljava/lang/String;)V").
bool CallVoidStatic(const char *name, const char *signature, const char *argument);

} // namespace kisak::android

#include "android_jni.h"

#if defined(__ANDROID__)
#include <android/log.h>
#include <pthread.h>

namespace kisak::android {
namespace {
JavaVM *g_vm = nullptr;
jclass g_bridge = nullptr;
pthread_key_t g_detachKey;
pthread_once_t g_keyOnce = PTHREAD_ONCE_INIT;

void DetachThread(void *)
{
    if (g_vm)
        g_vm->DetachCurrentThread();
}

void CreateKey()
{
    pthread_key_create(&g_detachKey, DetachThread);
}
} // namespace

void InitJni(JavaVM *vm, jclass bridge)
{
    g_vm = vm;
    g_bridge = bridge;
    pthread_once(&g_keyOnce, CreateKey);
}

JNIEnv *Env()
{
    if (!g_vm)
        return nullptr;
    JNIEnv *env = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) == JNI_OK)
        return env;
    if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK)
        return nullptr;
    pthread_setspecific(g_detachKey, env); // detach when this native thread exits
    return env;
}

jclass Bridge()
{
    return g_bridge;
}

bool CheckException(JNIEnv *env, const char *where)
{
    if (!env || !env->ExceptionCheck())
        return false;
    __android_log_print(ANDROID_LOG_WARN, "COD4Android", "Java exception in %s", where);
    env->ExceptionDescribe();
    env->ExceptionClear();
    return true;
}

bool CallVoidStatic(const char *name, const char *signature, const char *argument)
{
    JNIEnv *env = Env();
    if (!env || !g_bridge)
        return false;
    jmethodID method = env->GetStaticMethodID(g_bridge, name, signature);
    if (!method)
    {
        CheckException(env, name);
        return false;
    }
    jstring text = env->NewStringUTF(argument ? argument : "");
    env->CallStaticVoidMethod(g_bridge, method, text);
    env->DeleteLocalRef(text);
    return !CheckException(env, name);
}

} // namespace kisak::android

#else

namespace kisak::android {
bool CallVoidStatic(const char *, const char *, const char *)
{
    return false;
}
} // namespace kisak::android

#endif

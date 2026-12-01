// HTTP(S) game-asset downloads for the multiplayer client (ports/ios/platform/apple_download.h).
//
// Android has no public native TLS stack, so the transfer itself runs in Java
// (NativeBridge.download*, HttpURLConnection on a worker thread). Each transfer
// has its own id, so a cancelled request can never finish into, or report a
// failure on, the following one - the same guarantee the iOS implementation gives.
// The Linux host runner uses the curl command-line tool instead.

#include "apple_download.h"
#include "android_jni.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#if !defined(__ANDROID__)
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {
bool g_lastMotd = false;

#if defined(__ANDROID__)
int g_transfer = 0; // engine thread only

jmethodID Method(JNIEnv *env, const char *name, const char *signature)
{
    jmethodID method = env->GetStaticMethodID(kisak::android::Bridge(), name, signature);
    kisak::android::CheckException(env, name);
    return method;
}
#else
struct HostTransfer
{
    std::atomic<int> status{0};
    std::atomic<bool> cancelled{false};
    std::string destination;
};
std::shared_ptr<HostTransfer> g_host;
#endif
} // namespace

extern "C" int KisakDownload_Begin(const char *localName, const char *remoteName, int isMotd)
{
    if (!localName || !*localName || !remoteName || !*remoteName)
        return 0;
    if (strncmp(remoteName, "http://", 7) != 0 && strncmp(remoteName, "https://", 8) != 0)
        return 0;
    KisakDownload_Cancel();
    g_lastMotd = isMotd != 0;
#if defined(__ANDROID__)
    JNIEnv *env = kisak::android::Env();
    if (!env || !kisak::android::Bridge())
        return 0;
    jmethodID begin = Method(env, "downloadBegin", "(Ljava/lang/String;Ljava/lang/String;)I");
    if (!begin)
        return 0;
    jstring local = env->NewStringUTF(localName);
    jstring remote = env->NewStringUTF(remoteName);
    g_transfer = env->CallStaticIntMethod(kisak::android::Bridge(), begin, local, remote);
    env->DeleteLocalRef(local);
    env->DeleteLocalRef(remote);
    if (kisak::android::CheckException(env, "downloadBegin"))
        g_transfer = 0;
    return g_transfer > 0 ? 1 : 0;
#else
    auto transfer = std::make_shared<HostTransfer>();
    transfer->destination = localName;
    const std::string url = remoteName;
    g_host = transfer;
    std::thread([transfer, url] {
        const std::string temporary = transfer->destination + ".download";
        const pid_t child = fork();
        if (child == 0)
        {
            execlp("curl", "curl", "-fsSL", "--max-time", "120", "-A", "CoD4 MP", "-o", temporary.c_str(), url.c_str(), static_cast<char *>(nullptr));
            _exit(127);
        }
        int status = 0;
        if (child < 0 || waitpid(child, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0 || transfer->cancelled)
        {
            remove(temporary.c_str());
            transfer->status = 2;
            return;
        }
        transfer->status = rename(temporary.c_str(), transfer->destination.c_str()) == 0 ? 1 : 2;
    }).detach();
    return 1;
#endif
}

extern "C" int KisakDownload_Poll(void)
{
#if defined(__ANDROID__)
    if (g_transfer <= 0)
        return 2;
    JNIEnv *env = kisak::android::Env();
    jmethodID poll = env ? Method(env, "downloadPoll", "(I)I") : nullptr;
    const int status = poll ? env->CallStaticIntMethod(kisak::android::Bridge(), poll, g_transfer) : 2;
    if (env && kisak::android::CheckException(env, "downloadPoll"))
        return 2;
    if (status)
        g_transfer = 0;
    return status;
#else
    auto transfer = g_host;
    if (!transfer)
        return 2;
    const int status = transfer->status;
    if (status)
        g_host.reset();
    return status;
#endif
}

extern "C" void KisakDownload_Cancel(void)
{
#if defined(__ANDROID__)
    if (g_transfer <= 0)
        return;
    const int transfer = g_transfer;
    g_transfer = 0;
    if (JNIEnv *env = kisak::android::Env())
        if (jmethodID cancel = Method(env, "downloadCancel", "(I)V"))
        {
            env->CallStaticVoidMethod(kisak::android::Bridge(), cancel, transfer);
            kisak::android::CheckException(env, "downloadCancel");
        }
#else
    if (g_host)
        g_host->cancelled = true;
    g_host.reset();
#endif
}

extern "C" int KisakDownload_InProgress(void)
{
#if defined(__ANDROID__)
    return g_transfer > 0 ? 1 : 0;
#else
    return g_host ? 1 : 0;
#endif
}

extern "C" int KisakDownload_IsMotd(void)
{
    return g_lastMotd ? 1 : 0;
}

extern "C" void KisakDownload_Progress(long long *received, long long *expected)
{
    long long got = 0, total = 0;
#if defined(__ANDROID__)
    if (g_transfer > 0)
        if (JNIEnv *env = kisak::android::Env())
            if (jmethodID progress = Method(env, "downloadProgress", "(I)[J"))
            {
                auto values = static_cast<jlongArray>(env->CallStaticObjectMethod(kisak::android::Bridge(), progress, g_transfer));
                if (!kisak::android::CheckException(env, "downloadProgress") && values && env->GetArrayLength(values) >= 2)
                {
                    jlong pair[2];
                    env->GetLongArrayRegion(values, 0, 2, pair);
                    got = pair[0];
                    total = pair[1];
                }
                if (values)
                    env->DeleteLocalRef(values);
            }
#endif
    if (received)
        *received = got;
    if (expected)
        *expected = total;
}

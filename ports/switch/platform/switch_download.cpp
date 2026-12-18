// HTTP(S) game-asset downloads for the multiplayer client on the Switch
// (ports/ios/platform/apple_download.h), with devkitPro's libcurl.
//
// Each transfer runs on its own thread and has its own state object, so a
// cancelled request can never finish into, or report a failure on, the
// following one - the same guarantee the iOS and Android versions give.
//
// The threads are libnx threads, joined once they have finished. std::thread
// is not used here: detaching one fails on the Switch, and the std::system_error
// that throws from the engine thread ended the process (std::terminate) as soon
// as a server offered a download.

#include "apple_download.h"

#include <curl/curl.h>
#include <switch.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {
struct Transfer
{
    std::atomic<int> status{0}; // 0 running, 1 done, 2 failed
    std::atomic<bool> cancelled{false};
    std::atomic<long long> received{0};
    std::atomic<long long> expected{0};
    std::atomic<bool> finished{false}; // the worker thread has returned
    std::string destination;
    std::string url;
};

struct Worker
{
    Thread thread;
    std::shared_ptr<Transfer> transfer;
};

std::mutex g_lock;
std::shared_ptr<Transfer> g_transfer; // engine thread's current transfer
bool g_lastMotd = false;
// Worker threads not yet joined. Heap-allocated and never destroyed: a cancelled
// transfer may still be finishing when the process exits.
std::vector<Worker *> *g_workers = new std::vector<Worker *>;

size_t Write(char *data, size_t size, size_t count, void *user)
{
    return fwrite(data, size, count, static_cast<FILE *>(user)) * size;
}

int Progress(void *user, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t)
{
    auto *transfer = static_cast<Transfer *>(user);
    transfer->received = static_cast<long long>(now);
    transfer->expected = static_cast<long long>(total);
    return transfer->cancelled ? 1 : 0; // non-zero aborts
}

void RunTransfer(const std::shared_ptr<Transfer> &transfer)
{
    static std::once_flag init;
    std::call_once(init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    const std::string temporary = transfer->destination + ".download";
    FILE *file = fopen(temporary.c_str(), "wb");
    if (!file)
    {
        transfer->status = 2;
        return;
    }
    bool ok = false;
    if (CURL *curl = curl_easy_init())
    {
        curl_easy_setopt(curl, CURLOPT_URL, transfer->url.c_str());
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "CoD4 MP");
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
        // Abort transfers that stall (below 1 byte/s for 60 s), not slow ones.
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 60L);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, Write);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, file);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, Progress);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, transfer.get());
        ok = curl_easy_perform(curl) == CURLE_OK;
        curl_easy_cleanup(curl);
    }
    ok = fclose(file) == 0 && ok;
    if (!ok || transfer->cancelled)
    {
        remove(temporary.c_str());
        transfer->status = 2;
        return;
    }
    remove(transfer->destination.c_str());
    transfer->status = rename(temporary.c_str(), transfer->destination.c_str()) == 0 ? 1 : 2;
}

void WorkerEntry(void *argument)
{
    auto *worker = static_cast<Worker *>(argument);
    RunTransfer(worker->transfer);
    worker->transfer->finished = true;
}

// Joins and frees workers whose transfer has finished. Never waits on one that is still running.
void ReapWorkers()
{
    for (auto it = g_workers->begin(); it != g_workers->end();)
    {
        Worker *worker = *it;
        if (!worker->transfer->finished)
        {
            ++it;
            continue;
        }
        threadWaitForExit(&worker->thread);
        threadClose(&worker->thread);
        delete worker;
        it = g_workers->erase(it);
    }
}
} // namespace

extern "C" int KisakDownload_Begin(const char *localName, const char *remoteName, int isMotd)
{
    if (!localName || !*localName || !remoteName || !*remoteName)
        return 0;
    if (strncmp(remoteName, "http://", 7) != 0 && strncmp(remoteName, "https://", 8) != 0)
        return 0;
    KisakDownload_Cancel();
    auto transfer = std::make_shared<Transfer>();
    transfer->destination = localName;
    transfer->url = remoteName;

    std::lock_guard<std::mutex> guard(g_lock);
    ReapWorkers();
    auto *worker = new Worker{};
    worker->transfer = transfer;
    // TLS (mbedTLS) and libcurl want more than libnx's default stack. -2: any application core.
    if (R_FAILED(threadCreate(&worker->thread, WorkerEntry, worker, nullptr, 512 * 1024, 0x2C, -2)))
    {
        fprintf(stderr, "Download: could not create a thread for %s\n", remoteName);
        delete worker;
        return 0;
    }
    if (R_FAILED(threadStart(&worker->thread)))
    {
        fprintf(stderr, "Download: could not start a thread for %s\n", remoteName);
        threadClose(&worker->thread);
        delete worker;
        return 0;
    }
    g_workers->push_back(worker);
    g_transfer = transfer;
    g_lastMotd = isMotd != 0;
    return 1;
}

extern "C" int KisakDownload_Poll(void)
{
    std::lock_guard<std::mutex> guard(g_lock);
    if (!g_transfer)
        return 2;
    const int status = g_transfer->status;
    if (status)
        g_transfer.reset();
    return status;
}

extern "C" void KisakDownload_Cancel(void)
{
    std::lock_guard<std::mutex> guard(g_lock);
    if (g_transfer)
        g_transfer->cancelled = true;
    g_transfer.reset();
}

extern "C" int KisakDownload_InProgress(void)
{
    std::lock_guard<std::mutex> guard(g_lock);
    return g_transfer ? 1 : 0;
}

extern "C" int KisakDownload_IsMotd(void)
{
    std::lock_guard<std::mutex> guard(g_lock);
    return g_lastMotd ? 1 : 0;
}

extern "C" void KisakDownload_Progress(long long *received, long long *expected)
{
    long long got = 0, total = 0;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        if (g_transfer)
        {
            got = g_transfer->received;
            total = g_transfer->expected;
        }
    }
    if (received)
        *received = got;
    if (expected)
        *expected = total;
}

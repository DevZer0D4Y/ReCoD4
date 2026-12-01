// Cinematic playback on the Switch (ports/ios/engine/video_player_apple.h).
//
// The iOS and Android versions hand the converted video/*.mp4 to the system
// player. Switch homebrew has none, so FFmpeg (devkitPro's switch-ffmpeg)
// decodes on a worker thread: video frames go to a short queue the engine
// takes the due frame from, and the soundtrack streams through its own OpenAL
// source. As with Bink through Miles on PC, the engine's sound system never
// sees movie audio. The clock starts with the first decoded frame.

#include "video_player_apple.h"
#include "switch_platform.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <AL/al.h>
#include <AL/alc.h>

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;

constexpr size_t kMaxQueuedFrames = 6;
constexpr int kAudioBuffers = 8;
constexpr double kAudioBufferSeconds = 0.1;

struct Picture
{
    double pts = 0.0;
    int width = 0, height = 0;
    std::vector<uint8_t> data; // Y, then Cb, then Cr, tightly packed
};
} // namespace

struct KisakVideoPlayer
{
    AVFormatContext *format = nullptr;
    AVCodecContext *video = nullptr;
    AVCodecContext *audio = nullptr;
    int videoStream = -1, audioStream = -1;
    SwsContext *scaler = nullptr;
    SwrContext *resampler = nullptr;
    int audioRate = 48000;

    ALuint source = 0;
    ALuint buffers[kAudioBuffers] = {};
    std::vector<ALuint> freeBuffers;
    std::vector<int16_t> pcm; // decoded, not yet queued (decode thread only)
    float volume = 1.0f;

    std::thread thread;
    std::mutex lock;
    std::condition_variable wake;
    std::deque<Picture> queue;
    Picture current;
    bool started = false;  // first frame decoded; clock running
    bool paused = false;
    bool stop = false;
    bool demuxDone = false;
    bool failed = false;
    Clock::time_point start;
    Clock::time_point pausedAt;
    double pausedSeconds = 0.0;
    Clock::time_point opened = Clock::now();
    Clock::time_point lastFrame = Clock::now();

    // Seconds of playback so far (lock held).
    double Elapsed() const
    {
        if (!started)
            return 0.0;
        const auto end = paused ? pausedAt : Clock::now();
        return std::max(0.0, std::chrono::duration<double>(end - start).count() - pausedSeconds);
    }
};

namespace {
std::mutex g_playersLock;
std::vector<KisakVideoPlayer *> g_players;

void StopThread(KisakVideoPlayer *p)
{
    {
        std::lock_guard<std::mutex> guard(p->lock);
        p->stop = true;
    }
    p->wake.notify_all();
    if (p->thread.joinable())
        p->thread.join();
}

bool OpenDecoder(AVFormatContext *format, int index, AVCodecContext **out, int threads)
{
    const AVCodecParameters *parameters = format->streams[index]->codecpar;
    const AVCodec *codec = avcodec_find_decoder(parameters->codec_id);
    if (!codec)
        return false;
    AVCodecContext *context = avcodec_alloc_context3(codec);
    if (!context || avcodec_parameters_to_context(context, parameters) < 0)
    {
        avcodec_free_context(&context);
        return false;
    }
    context->thread_count = threads;
    if (avcodec_open2(context, codec, nullptr) < 0)
    {
        avcodec_free_context(&context);
        return false;
    }
    *out = context;
    return true;
}

// Queues decoded PCM into free OpenAL buffers and keeps the source playing.
void ServiceAudio(KisakVideoPlayer *p, bool paused)
{
    if (!p->source)
        return;
    ALint processed = 0;
    alGetSourcei(p->source, AL_BUFFERS_PROCESSED, &processed);
    while (processed-- > 0)
    {
        ALuint buffer = 0;
        alSourceUnqueueBuffers(p->source, 1, &buffer);
        if (buffer)
            p->freeBuffers.push_back(buffer);
    }
    const size_t chunk = static_cast<size_t>(p->audioRate * kAudioBufferSeconds) * 2;
    while (!p->freeBuffers.empty() && (p->pcm.size() >= chunk || (p->demuxDone && !p->pcm.empty())))
    {
        const size_t count = std::min(chunk, p->pcm.size());
        const ALuint buffer = p->freeBuffers.back();
        p->freeBuffers.pop_back();
        alBufferData(buffer, AL_FORMAT_STEREO16, p->pcm.data(), static_cast<ALsizei>(count * sizeof(int16_t)), p->audioRate);
        alSourceQueueBuffers(p->source, 1, &buffer);
        p->pcm.erase(p->pcm.begin(), p->pcm.begin() + static_cast<std::ptrdiff_t>(count));
    }
    if (!paused && p->started)
    {
        ALint state = AL_STOPPED, queued = 0;
        alGetSourcei(p->source, AL_SOURCE_STATE, &state);
        alGetSourcei(p->source, AL_BUFFERS_QUEUED, &queued);
        if (state != AL_PLAYING && queued > 0)
            alSourcePlay(p->source);
    }
}

void StoreVideoFrame(KisakVideoPlayer *p, AVFrame *frame)
{
    const int width = frame->width & ~1, height = frame->height & ~1;
    if (width <= 0 || height <= 0)
        return;
    Picture picture;
    picture.width = width;
    picture.height = height;
    const int64_t timestamp = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
    picture.pts = timestamp == AV_NOPTS_VALUE ? 0.0 : timestamp * av_q2d(p->format->streams[p->videoStream]->time_base);
    const size_t lumaSize = static_cast<size_t>(width) * height;
    const size_t chromaSize = lumaSize / 4;
    picture.data.resize(lumaSize + 2 * chromaSize);
    uint8_t *planes[3] = {picture.data.data(), picture.data.data() + lumaSize, picture.data.data() + lumaSize + chromaSize};
    if (frame->format == AV_PIX_FMT_YUV420P || frame->format == AV_PIX_FMT_YUVJ420P)
    {
        for (int plane = 0; plane < 3; ++plane)
        {
            const int w = plane ? width / 2 : width, h = plane ? height / 2 : height;
            for (int y = 0; y < h; ++y)
                memcpy(planes[plane] + static_cast<size_t>(y) * w, frame->data[plane] + static_cast<size_t>(y) * frame->linesize[plane], w);
        }
    }
    else
    {
        p->scaler = sws_getCachedContext(p->scaler, frame->width, frame->height, static_cast<AVPixelFormat>(frame->format), width, height,
                                         AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!p->scaler)
            return;
        int strides[4] = {width, width / 2, width / 2, 0};
        uint8_t *targets[4] = {planes[0], planes[1], planes[2], nullptr};
        sws_scale(p->scaler, frame->data, frame->linesize, 0, frame->height, targets, strides);
    }
    std::unique_lock<std::mutex> guard(p->lock);
    p->wake.wait(guard, [p] { return p->stop || p->queue.size() < kMaxQueuedFrames; });
    if (p->stop)
        return;
    if (!p->started)
    {
        p->started = true;
        p->start = Clock::now();
        p->lastFrame = p->start;
    }
    p->queue.push_back(std::move(picture));
}

void StoreAudioFrame(KisakVideoPlayer *p, AVFrame *frame)
{
    if (!p->resampler)
        return;
    const int capacity = swr_get_out_samples(p->resampler, frame->nb_samples);
    if (capacity <= 0)
        return;
    const size_t offset = p->pcm.size();
    p->pcm.resize(offset + static_cast<size_t>(capacity) * 2);
    uint8_t *out = reinterpret_cast<uint8_t *>(p->pcm.data() + offset);
    const int converted = swr_convert(p->resampler, &out, capacity, const_cast<const uint8_t **>(frame->extended_data), frame->nb_samples);
    p->pcm.resize(offset + static_cast<size_t>(std::max(converted, 0)) * 2);
}

void Drain(KisakVideoPlayer *p, AVCodecContext *context, AVFrame *frame, bool isVideo)
{
    while (avcodec_receive_frame(context, frame) == 0)
    {
        if (isVideo)
            StoreVideoFrame(p, frame);
        else
            StoreAudioFrame(p, frame);
        av_frame_unref(frame);
    }
}

void DecodeThread(KisakVideoPlayer *p)
{
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    bool flushed = false;
    for (;;)
    {
        bool paused;
        {
            std::lock_guard<std::mutex> guard(p->lock);
            if (p->stop)
                break;
            paused = p->paused;
        }
        ServiceAudio(p, paused);
        // Decode ahead only as far as the queues allow; keep about a second of audio.
        bool videoFull;
        {
            std::lock_guard<std::mutex> guard(p->lock);
            videoFull = p->queue.size() >= kMaxQueuedFrames;
        }
        const bool audioFull = p->pcm.size() > static_cast<size_t>(p->audioRate) * 2;
        if (paused || flushed || (videoFull && (audioFull || !p->audio)))
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        const int read = av_read_frame(p->format, packet);
        if (read < 0)
        {
            // End of file: flush both decoders, then only audio remains to be played out.
            if (p->video)
            {
                avcodec_send_packet(p->video, nullptr);
                Drain(p, p->video, frame, true);
            }
            if (p->audio)
            {
                avcodec_send_packet(p->audio, nullptr);
                Drain(p, p->audio, frame, false);
            }
            std::lock_guard<std::mutex> guard(p->lock);
            p->demuxDone = true;
            flushed = true;
            continue;
        }
        if (packet->stream_index == p->videoStream && p->video)
        {
            if (avcodec_send_packet(p->video, packet) == 0)
                Drain(p, p->video, frame, true);
        }
        else if (packet->stream_index == p->audioStream && p->audio)
        {
            if (avcodec_send_packet(p->audio, packet) == 0)
                Drain(p, p->audio, frame, false);
        }
        av_packet_unref(packet);
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
}

// After demuxing ends, keep feeding the remaining PCM until the source runs dry.
bool AudioFinished(const KisakVideoPlayer *p)
{
    if (!p->source)
        return true;
    ALint state = AL_STOPPED, queued = 0;
    alGetSourcei(p->source, AL_SOURCE_STATE, &state);
    alGetSourcei(p->source, AL_BUFFERS_QUEUED, &queued);
    return state != AL_PLAYING && queued == 0;
}
} // namespace

extern "C" KisakVideoPlayer *KisakVideo_Open(const char *path, float volume)
{
    if (!path || !*path || access(path, R_OK) != 0)
        return nullptr;
    auto *p = new KisakVideoPlayer();
    p->volume = std::clamp(volume, 0.0f, 1.0f);
    if (avformat_open_input(&p->format, path, nullptr, nullptr) < 0 || avformat_find_stream_info(p->format, nullptr) < 0)
    {
        fprintf(stderr, "Video: cannot open %s\n", path);
        KisakVideo_Close(p);
        return nullptr;
    }
    p->videoStream = av_find_best_stream(p->format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    p->audioStream = av_find_best_stream(p->format, AVMEDIA_TYPE_AUDIO, -1, p->videoStream, nullptr, 0);
    // Two decoding threads: the engine's main and GL threads keep the other cores.
    if (p->videoStream < 0 || !OpenDecoder(p->format, p->videoStream, &p->video, 2))
    {
        fprintf(stderr, "Video: no playable video track in %s\n", path);
        KisakVideo_Close(p);
        return nullptr;
    }
    if (p->audioStream >= 0 && OpenDecoder(p->format, p->audioStream, &p->audio, 1))
    {
        p->audioRate = p->audio->sample_rate > 0 ? p->audio->sample_rate : 48000;
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        if (swr_alloc_set_opts2(&p->resampler, &stereo, AV_SAMPLE_FMT_S16, p->audioRate, &p->audio->ch_layout,
                                p->audio->sample_fmt, p->audio->sample_rate, 0, nullptr) < 0 ||
            swr_init(p->resampler) < 0)
            swr_free(&p->resampler);
        if (p->resampler && alcGetCurrentContext())
        {
            alGetError();
            alGenSources(1, &p->source);
            if (alGetError() != AL_NO_ERROR)
                p->source = 0;
            if (p->source)
            {
                alGenBuffers(kAudioBuffers, p->buffers);
                p->freeBuffers.assign(p->buffers, p->buffers + kAudioBuffers);
                alSourcef(p->source, AL_GAIN, p->volume);
                alSourcei(p->source, AL_SOURCE_RELATIVE, AL_TRUE);
                alSource3f(p->source, AL_POSITION, 0.0f, 0.0f, 0.0f);
            }
        }
    }
    p->thread = std::thread(DecodeThread, p);
    std::lock_guard<std::mutex> guard(g_playersLock);
    g_players.push_back(p);
    return p;
}

extern "C" void KisakSwitch_StopVideos(void)
{
    std::lock_guard<std::mutex> guard(g_playersLock);
    for (KisakVideoPlayer *p : g_players)
        StopThread(p);
}

extern "C" void KisakVideo_Close(KisakVideoPlayer *p)
{
    if (!p)
        return;
    {
        std::lock_guard<std::mutex> guard(g_playersLock);
        g_players.erase(std::remove(g_players.begin(), g_players.end(), p), g_players.end());
        StopThread(p);
    }
    if (p->source)
    {
        alSourceStop(p->source);
        alSourcei(p->source, AL_BUFFER, 0);
        alDeleteSources(1, &p->source);
        alDeleteBuffers(kAudioBuffers, p->buffers);
    }
    sws_freeContext(p->scaler);
    swr_free(&p->resampler);
    avcodec_free_context(&p->video);
    avcodec_free_context(&p->audio);
    if (p->format)
        avformat_close_input(&p->format);
    delete p;
}

// The planes point into p->current, which stays until the next call or Close.
extern "C" int KisakVideo_NextFrame(KisakVideoPlayer *p, KisakVideoFrame *out)
{
    if (!p || !out)
        return 0;
    bool taken = false;
    {
        std::lock_guard<std::mutex> guard(p->lock);
        const double now = p->Elapsed();
        while (!p->queue.empty() && (p->queue.front().pts <= now || !taken))
        {
            // Always show the first queued frame; then skip frames that are already late.
            if (taken && p->queue.front().pts > now)
                break;
            if (!taken && p->queue.front().pts > now && p->current.width)
                break;
            p->current = std::move(p->queue.front());
            p->queue.pop_front();
            taken = true;
        }
        if (taken)
            p->lastFrame = Clock::now();
    }
    if (!taken)
        return 0;
    p->wake.notify_all();
    const Picture &picture = p->current;
    const size_t lumaSize = static_cast<size_t>(picture.width) * picture.height;
    const uint8_t *base = picture.data.data();
    out->planes[0] = base;
    out->planes[1] = base + lumaSize;
    out->planes[2] = base + lumaSize + lumaSize / 4;
    out->strides[0] = static_cast<size_t>(picture.width);
    out->strides[1] = out->strides[2] = static_cast<size_t>(picture.width / 2);
    out->widths[0] = picture.width;
    out->heights[0] = picture.height;
    out->widths[1] = out->widths[2] = picture.width / 2;
    out->heights[1] = out->heights[2] = picture.height / 2;
    return 1;
}

// Errs towards "finished", like the iOS and Android players: a movie that
// never ends would leave a black full-screen quad over the game.
extern "C" int KisakVideo_AtEnd(const KisakVideoPlayer *player)
{
    if (!player)
        return 1;
    auto *p = const_cast<KisakVideoPlayer *>(player);
    const auto now = Clock::now();
    std::lock_guard<std::mutex> guard(p->lock);
    if (p->failed)
        return 1;
    if (!p->started)
        return std::chrono::duration<double>(now - p->opened).count() > 5.0 ? 1 : 0;
    if (p->paused)
        return 0;
    if (p->demuxDone && p->queue.empty() && AudioFinished(p))
        return 1;
    return std::chrono::duration<double>(now - p->lastFrame).count() > 3.0 && p->queue.empty() && p->demuxDone ? 1 : 0;
}

extern "C" uint32_t KisakVideo_TimeMsec(const KisakVideoPlayer *player)
{
    if (!player)
        return 0;
    auto *p = const_cast<KisakVideoPlayer *>(player);
    std::lock_guard<std::mutex> guard(p->lock);
    return static_cast<uint32_t>(p->Elapsed() * 1000.0);
}

extern "C" void KisakVideo_SetPaused(KisakVideoPlayer *p, int paused)
{
    if (!p)
        return;
    std::lock_guard<std::mutex> guard(p->lock);
    const bool wanted = paused != 0;
    if (wanted == p->paused)
        return;
    if (wanted)
    {
        p->pausedAt = Clock::now();
        if (p->source)
            alSourcePause(p->source);
    }
    else
    {
        if (p->started)
            p->pausedSeconds += std::chrono::duration<double>(Clock::now() - p->pausedAt).count();
        if (p->source)
            alSourcePlay(p->source);
    }
    p->paused = wanted;
}

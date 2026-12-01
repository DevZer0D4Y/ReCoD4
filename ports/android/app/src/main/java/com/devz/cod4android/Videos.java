package com.devz.cod4android;

import android.graphics.ImageFormat;
import android.graphics.Rect;
import android.media.AudioAttributes;
import android.media.Image;
import android.media.ImageReader;
import android.media.MediaPlayer;

import java.nio.ByteBuffer;

import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Cinematic playback (ports/android/platform/android_video.cpp). MediaPlayer
 * decodes the converted video/*.mp4 into an ImageReader and plays the
 * soundtrack itself, keeping both in sync, like AVPlayer does on iOS. The engine
 * pulls the newest frame's YUV planes as direct buffers.
 */
final class Videos {
    private Videos() {}

    private static final int PLAYING = 0, COMPLETED = 1, ERROR = 2, PAUSED = 3;

    private static final class Entry {
        final MediaPlayer player;
        ImageReader reader;
        Image current; // the frame the engine is reading; closed when the next one is taken
        volatile int state = PLAYING;
        Entry(MediaPlayer player) { this.player = player; }
    }

    private static final Map<Integer, Entry> players = new ConcurrentHashMap<>();
    private static final AtomicInteger nextId = new AtomicInteger(1);

    static int open(String path, float volume) {
        MediaPlayer player = new MediaPlayer();
        Entry entry = new Entry(player);
        try {
            player.setAudioAttributes(new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_GAME)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE)
                    .build());
            player.setDataSource(path);
            float level = Math.max(0f, Math.min(1f, volume));
            player.setVolume(level, level);
            player.setOnCompletionListener(p -> entry.state = COMPLETED);
            player.setOnErrorListener((p, what, extra) -> {
                System.err.println("Video: MediaPlayer error " + what + "/" + extra + " for " + path);
                entry.state = ERROR;
                return true;
            });
            player.prepare();
            int width = player.getVideoWidth(), height = player.getVideoHeight();
            if (width <= 0 || height <= 0)
                throw new IllegalStateException("no video track");
            entry.reader = ImageReader.newInstance(width, height, ImageFormat.YUV_420_888, 3);
            player.setSurface(entry.reader.getSurface());
            player.start();
        } catch (Exception e) {
            System.err.println("Video: cannot play " + path + ": " + e);
            player.release();
            if (entry.reader != null)
                entry.reader.close();
            return 0;
        }
        int id = nextId.getAndIncrement();
        players.put(id, entry);
        return id;
    }

    /**
     * The newest decoded frame, or null when there is none since the last call.
     * info receives: width, height, then row and pixel stride of Y, Cb and Cr,
     * then crop left, top, width and height.
     */
    static ByteBuffer[] latestFrame(int id, int[] info) {
        Entry entry = players.get(id);
        if (entry == null || entry.reader == null || info.length < 12)
            return null;
        Image image;
        try {
            image = entry.reader.acquireLatestImage();
        } catch (IllegalStateException e) {
            return null;
        }
        if (image == null)
            return null;
        if (entry.current != null)
            entry.current.close();
        entry.current = image;
        Image.Plane[] planes = image.getPlanes();
        if (planes.length < 3)
            return null;
        Rect crop = image.getCropRect();
        info[0] = image.getWidth();
        info[1] = image.getHeight();
        for (int i = 0; i < 3; ++i) {
            info[2 + i * 2] = planes[i].getRowStride();
            info[3 + i * 2] = planes[i].getPixelStride();
        }
        info[8] = crop.left;
        info[9] = crop.top;
        info[10] = crop.width();
        info[11] = crop.height();
        return new ByteBuffer[] {planes[0].getBuffer(), planes[1].getBuffer(), planes[2].getBuffer()};
    }

    static int durationMsec(int id) {
        Entry entry = players.get(id);
        if (entry == null)
            return -1;
        try {
            return entry.player.getDuration();
        } catch (IllegalStateException e) {
            return -1;
        }
    }

    static void close(int id) {
        Entry entry = players.remove(id);
        if (entry == null)
            return;
        try {
            entry.player.stop();
        } catch (IllegalStateException ignored) {
        }
        entry.player.release();
        if (entry.current != null)
            entry.current.close();
        if (entry.reader != null)
            entry.reader.close();
    }

    static int state(int id) {
        Entry entry = players.get(id);
        return entry == null ? ERROR : entry.state;
    }

    static int positionMsec(int id) {
        Entry entry = players.get(id);
        if (entry == null)
            return 0;
        try {
            return entry.player.getCurrentPosition();
        } catch (IllegalStateException e) {
            return 0;
        }
    }

    static void setPaused(int id, boolean paused) {
        Entry entry = players.get(id);
        if (entry == null || entry.state == COMPLETED || entry.state == ERROR)
            return;
        try {
            if (paused) {
                entry.player.pause();
                entry.state = PAUSED;
            } else {
                entry.player.start();
                entry.state = PLAYING;
            }
        } catch (IllegalStateException e) {
            entry.state = ERROR;
        }
    }

    /** Pauses every movie while the activity is in the background. */
    static void pauseAll(boolean paused) {
        for (Map.Entry<Integer, Entry> e : players.entrySet()) {
            Entry entry = e.getValue();
            if (paused && entry.state == PLAYING) {
                try {
                    entry.player.pause();
                } catch (IllegalStateException ignored) {
                }
            } else if (!paused && entry.state == PLAYING) {
                try {
                    entry.player.start();
                } catch (IllegalStateException ignored) {
                }
            }
        }
    }
}

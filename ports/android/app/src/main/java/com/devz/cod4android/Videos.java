package com.devz.cod4android;

import android.media.AudioAttributes;
import android.media.MediaPlayer;
import android.view.Surface;

import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Cinematic playback (ports/android/platform/android_video.cpp). MediaPlayer
 * decodes the converted video/*.mp4, renders frames into the native
 * AImageReader's surface and plays the soundtrack itself, keeping both in sync,
 * like AVPlayer does on iOS.
 */
final class Videos {
    private Videos() {}

    private static final int PLAYING = 0, COMPLETED = 1, ERROR = 2, PAUSED = 3;

    private static final class Entry {
        final MediaPlayer player;
        volatile int state = PLAYING;
        Entry(MediaPlayer player) { this.player = player; }
    }

    private static final Map<Integer, Entry> players = new ConcurrentHashMap<>();
    private static final AtomicInteger nextId = new AtomicInteger(1);

    static int open(String path, Surface surface, float volume) {
        MediaPlayer player = new MediaPlayer();
        Entry entry = new Entry(player);
        try {
            player.setAudioAttributes(new AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_GAME)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE)
                    .build());
            player.setDataSource(path);
            player.setSurface(surface);
            float level = Math.max(0f, Math.min(1f, volume));
            player.setVolume(level, level);
            player.setOnCompletionListener(p -> entry.state = COMPLETED);
            player.setOnErrorListener((p, what, extra) -> {
                System.err.println("Video: MediaPlayer error " + what + "/" + extra + " for " + path);
                entry.state = ERROR;
                return true;
            });
            player.prepare();
            player.start();
        } catch (Exception e) {
            System.err.println("Video: cannot play " + path + ": " + e);
            player.release();
            return 0;
        }
        int id = nextId.getAndIncrement();
        players.put(id, entry);
        return id;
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

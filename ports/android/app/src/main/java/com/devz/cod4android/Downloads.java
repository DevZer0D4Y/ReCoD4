package com.devz.cod4android;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * HTTP(S) transfers for the multiplayer client's mod and custom-map downloads
 * (ports/android/platform/android_download.cpp). Each transfer has its own id,
 * so a cancelled request can never finish into, or fail, the following one.
 * The file appears at its destination only once it is complete; the engine
 * verifies its checksum afterwards.
 */
final class Downloads {
    private Downloads() {}

    private static final class Transfer {
        volatile int status;          // 0 running, 1 done, 2 failed
        volatile long received;
        volatile long expected;
        volatile boolean cancelled;
    }

    private static final Map<Integer, Transfer> transfers = new ConcurrentHashMap<>();
    private static final AtomicInteger nextId = new AtomicInteger(1);

    static int begin(String localPath, String url) {
        final int id = nextId.getAndIncrement();
        final Transfer transfer = new Transfer();
        transfers.put(id, transfer);
        Thread thread = new Thread(() -> run(transfer, localPath, url), "COD4 download");
        thread.setDaemon(true);
        thread.start();
        return id;
    }

    static int poll(int id) {
        Transfer transfer = transfers.get(id);
        if (transfer == null)
            return 2;
        int status = transfer.status;
        if (status != 0)
            transfers.remove(id);
        return status;
    }

    static void cancel(int id) {
        Transfer transfer = transfers.remove(id);
        if (transfer != null)
            transfer.cancelled = true;
    }

    static long[] progress(int id) {
        Transfer transfer = transfers.get(id);
        return transfer == null ? new long[] {0, 0} : new long[] {transfer.received, transfer.expected};
    }

    private static void run(Transfer transfer, String localPath, String address) {
        File destination = new File(localPath);
        File temporary = new File(localPath + ".download");
        HttpURLConnection connection = null;
        try {
            URL url = new URL(address);
            // HttpURLConnection does not follow redirects between http and https.
            for (int redirects = 0; ; ++redirects) {
                connection = (HttpURLConnection) url.openConnection();
                connection.setConnectTimeout(30000);
                connection.setReadTimeout(30000);
                connection.setRequestProperty("User-Agent", "CoD4 MP");
                connection.setInstanceFollowRedirects(false);
                int code = connection.getResponseCode();
                if (code >= 300 && code < 400 && redirects < 5) {
                    String location = connection.getHeaderField("Location");
                    connection.disconnect();
                    if (location == null)
                        throw new java.io.IOException("redirect without location");
                    url = new URL(url, location);
                    continue;
                }
                if (code < 200 || code >= 300)
                    throw new java.io.IOException("HTTP " + code);
                break;
            }
            transfer.expected = Math.max(connection.getContentLengthLong(), 0);
            File parent = destination.getParentFile();
            if (parent != null)
                parent.mkdirs();
            try (InputStream in = connection.getInputStream(); OutputStream out = new FileOutputStream(temporary)) {
                byte[] buffer = new byte[64 * 1024];
                int n;
                while ((n = in.read(buffer)) > 0) {
                    if (transfer.cancelled)
                        throw new java.io.IOException("cancelled");
                    out.write(buffer, 0, n);
                    transfer.received += n;
                }
            }
            if (transfer.cancelled)
                throw new java.io.IOException("cancelled");
            destination.delete();
            if (!temporary.renameTo(destination))
                throw new java.io.IOException("could not save " + destination);
            System.err.println("Download saved; awaiting game checksum verification");
            transfer.status = 1;
        } catch (Exception e) {
            temporary.delete();
            if (!transfer.cancelled)
                System.err.println("Download failed: " + e.getMessage());
            transfer.status = 2;
        } finally {
            if (connection != null)
                connection.disconnect();
        }
    }
}

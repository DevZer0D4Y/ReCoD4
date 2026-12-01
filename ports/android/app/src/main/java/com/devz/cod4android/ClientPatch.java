package com.devz.cod4android;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

/**
 * Fetches only the public CoD4x compatibility patch (never retail game data),
 * from the same pinned revision and with the same checks as the iOS app
 * (ports/ios/app/client_patch.mm). Runs before the multiplayer engine starts.
 */
final class ClientPatch {
    private ClientPatch() {}

    private static final int PATCH_SIZE = 550611;
    private static final String PATCH_SHA256 = "02a834ca1c1278ec9bd2113f402850454f5c39aa787603dc5132cbb114fda01a";
    private static final String PATCH_URL = "https://raw.githubusercontent.com/callofduty4x/CoD4x_Client_pub/"
            + "dbb2eccfd0f6914d580aacae6d6193eb7060891e/assets/cod4x/zone/cod4x_patchv2.ff";
    private static final Set<String> LANGUAGES = new HashSet<>(Arrays.asList(
            "english", "french", "german", "italian", "spanish", "british", "russian", "polish",
            "korean", "taiwanese", "japanese", "chinese", "czech"));

    /** Returns null on success, or a message to show the player. */
    static String prepare(File dataDir) {
        List<File> paths = destinations(dataDir);
        if (paths.isEmpty())
            return "No supported game language folder found in zone/.";
        byte[] valid = null;
        boolean allValid = true;
        for (File path : paths) {
            byte[] data = read(path);
            if (isValid(data))
                valid = data;
            else
                allValid = false;
        }
        if (allValid)
            return null;
        try {
            if (valid == null)
                valid = download();
            return install(valid, paths);
        } catch (IOException e) {
            return "The official CoD4x patch download failed (" + e.getMessage()
                    + "). Check your connection and reopen the app.";
        }
    }

    static boolean isValid(byte[] data) {
        if (data == null || data.length != PATCH_SIZE)
            return false;
        try {
            byte[] digest = MessageDigest.getInstance("SHA-256").digest(data);
            StringBuilder hex = new StringBuilder();
            for (byte b : digest)
                hex.append(String.format(Locale.ROOT, "%02x", b & 0xff));
            return hex.toString().equals(PATCH_SHA256);
        } catch (Exception e) {
            return false;
        }
    }

    private static List<File> destinations(File dataDir) {
        List<File> paths = new ArrayList<>();
        File[] folders = new File(dataDir, "zone").listFiles();
        if (folders == null)
            return paths;
        for (File folder : folders) {
            if (folder.isDirectory() && LANGUAGES.contains(folder.getName().toLowerCase(Locale.ROOT)))
                paths.add(new File(folder, "cod4x_patchv2.ff"));
        }
        return paths;
    }

    private static String install(byte[] data, List<File> paths) throws IOException {
        if (!isValid(data))
            return "CoD4x client patch verification failed.";
        for (File path : paths) {
            byte[] current = read(path);
            if (isValid(current))
                continue;
            if (current != null) {
                // Keep the player's existing file rather than silently replacing it.
                File backup = new File(path.getPath() + ".before-cod4android-client-patch");
                if (!backup.exists() && !path.renameTo(backup))
                    throw new IOException("could not back up " + path.getName());
            }
            File temporary = new File(path.getPath() + ".tmp");
            try (FileOutputStream out = new FileOutputStream(temporary)) {
                out.write(data);
                out.getFD().sync();
            }
            if (!temporary.renameTo(path))
                throw new IOException("could not save " + path.getName());
            if (!isValid(read(path)))
                return "CoD4x client patch could not be saved.";
        }
        return null;
    }

    private static byte[] download() throws IOException {
        HttpURLConnection connection = (HttpURLConnection) new URL(PATCH_URL).openConnection();
        connection.setConnectTimeout(30000);
        connection.setReadTimeout(45000);
        connection.setUseCaches(false);
        try {
            if (connection.getResponseCode() != 200)
                throw new IOException("HTTP " + connection.getResponseCode());
            try (InputStream in = connection.getInputStream()) {
                ByteArrayOutputStream out = new ByteArrayOutputStream(PATCH_SIZE);
                byte[] buffer = new byte[64 * 1024];
                int n;
                while ((n = in.read(buffer)) > 0) {
                    out.write(buffer, 0, n);
                    if (out.size() > PATCH_SIZE * 2)
                        throw new IOException("unexpected size");
                }
                return out.toByteArray();
            }
        } finally {
            connection.disconnect();
        }
    }

    private static byte[] read(File file) {
        if (!file.isFile() || file.length() > PATCH_SIZE * 2L)
            return null;
        try (FileInputStream in = new FileInputStream(file)) {
            byte[] data = new byte[(int) file.length()];
            int offset = 0;
            while (offset < data.length) {
                int n = in.read(data, offset, data.length - offset);
                if (n < 0)
                    return null;
                offset += n;
            }
            return data;
        } catch (IOException e) {
            return null;
        }
    }
}

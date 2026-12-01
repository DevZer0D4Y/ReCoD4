package com.devz.cod4android;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * The player's own PC game files: localization.txt, main/ and zone/ in the app's
 * external files folder (Android/data/com.devz.cod4android/files), the Android
 * equivalent of COD4iOS's Documents folder. They can be copied there over USB,
 * or imported on the device from any folder through the system folder picker.
 */
final class GameData {
    private GameData() {}

    static boolean present(File root) {
        return new File(root, "localization.txt").isFile() && new File(root, "main").isDirectory()
                && new File(root, "zone").isDirectory();
    }

    /** Engine selected for the next launch: "sp" or "mp" (fresh installs start in singleplayer). */
    static String engineMode(File root) {
        File file = new File(root, "engine_mode.txt");
        try (InputStream in = new java.io.FileInputStream(file)) {
            byte[] text = new byte[2];
            if (in.read(text) == 2 && text[0] == 'm' && text[1] == 'p')
                return "mp";
        } catch (IOException ignored) {
        }
        return "sp";
    }

    static void setEngineMode(File root, String mode) {
        File file = new File(root, "engine_mode.txt");
        try (OutputStream out = new FileOutputStream(file)) {
            out.write(("sp".equals(mode) ? "sp" : "mp").getBytes());
        } catch (IOException ignored) {
        }
    }

    interface Progress {
        void update(long copied, long total, String name);
    }

    private static final class Entry {
        final String documentId, name, mime;
        final long size;
        Entry(String documentId, String name, String mime, long size) {
            this.documentId = documentId;
            this.name = name;
            this.mime = mime;
            this.size = size;
        }
        boolean isDirectory() { return DocumentsContract.Document.MIME_TYPE_DIR.equals(mime); }
    }

    private static List<Entry> children(ContentResolver resolver, Uri tree, String documentId) {
        List<Entry> result = new ArrayList<>();
        Uri uri = DocumentsContract.buildChildDocumentsUriUsingTree(tree, documentId);
        String[] columns = {DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_SIZE};
        try (Cursor cursor = resolver.query(uri, columns, null, null, null)) {
            while (cursor != null && cursor.moveToNext())
                result.add(new Entry(cursor.getString(0), cursor.getString(1), cursor.getString(2), cursor.isNull(3) ? 0 : cursor.getLong(3)));
        }
        return result;
    }

    private static Entry find(List<Entry> entries, String name) {
        for (Entry entry : entries)
            if (entry.name != null && entry.name.toLowerCase(Locale.ROOT).equals(name))
                return entry;
        return null;
    }

    private static long totalSize(ContentResolver resolver, Uri tree, Entry entry) {
        if (!entry.isDirectory())
            return entry.size;
        long total = 0;
        for (Entry child : children(resolver, tree, entry.documentId))
            total += totalSize(resolver, tree, child);
        return total;
    }

    /**
     * Copies localization.txt, main/ and zone/ from the picked folder (or a folder
     * directly inside it, e.g. "Call of Duty 4") into root. Returns null on success.
     */
    static String importFrom(ContentResolver resolver, Uri tree, File root, Progress progress) {
        try {
            String rootId = DocumentsContract.getTreeDocumentId(tree);
            List<Entry> top = children(resolver, tree, rootId);
            if (find(top, "main") == null || find(top, "zone") == null) {
                for (Entry candidate : top) {
                    if (!candidate.isDirectory())
                        continue;
                    List<Entry> inner = children(resolver, tree, candidate.documentId);
                    if (find(inner, "main") != null && find(inner, "zone") != null) {
                        top = inner;
                        break;
                    }
                }
            }
            Entry localization = find(top, "localization.txt");
            Entry main = find(top, "main");
            Entry zone = find(top, "zone");
            if (localization == null || main == null || zone == null || !main.isDirectory() || !zone.isDirectory())
                return "That folder does not contain localization.txt, main and zone from a Call of Duty 4 PC installation.";
            // From a COD4iOS Documents folder: the multiplayer server lists (servers this
            // player joined, and the browser's cached Internet servers and Favourites) and,
            // when this device has none yet, the profiles and saves.
            Entry servers = find(top, "cod4x_servers.txt");
            Entry serverCache = find(top, "servercache.dat");
            Entry players = find(top, "players");
            if (players != null && (!players.isDirectory() || new File(root, "players").exists()))
                players = null;
            long total = localization.size + totalSize(resolver, tree, main) + totalSize(resolver, tree, zone)
                    + (servers != null ? servers.size : 0) + (serverCache != null ? serverCache.size : 0)
                    + (players != null ? totalSize(resolver, tree, players) : 0);
            long[] copied = {0};
            copy(resolver, tree, main, new File(root, "main"), copied, total, progress);
            copy(resolver, tree, zone, new File(root, "zone"), copied, total, progress);
            if (servers != null && !servers.isDirectory()) {
                new File(root, "cod4x_servers.txt").delete();
                copy(resolver, tree, servers, new File(root, "cod4x_servers.txt"), copied, total, progress);
            }
            if (serverCache != null && !serverCache.isDirectory()) {
                new File(root, "servercache.dat").delete();
                copy(resolver, tree, serverCache, new File(root, "servercache.dat"), copied, total, progress);
            }
            if (players != null)
                copy(resolver, tree, players, new File(root, "players"), copied, total, progress);
            // Last, so an interrupted import is not mistaken for a complete one.
            copy(resolver, tree, localization, new File(root, "localization.txt"), copied, total, progress);
            return null;
        } catch (Exception e) {
            return "Import failed: " + e.getMessage();
        }
    }

    private static void copy(ContentResolver resolver, Uri tree, Entry entry, File destination, long[] copied, long total,
                             Progress progress) throws IOException {
        if (entry.isDirectory()) {
            if (!destination.isDirectory() && !destination.mkdirs())
                throw new IOException("cannot create " + destination);
            for (Entry child : children(resolver, tree, entry.documentId))
                copy(resolver, tree, child, new File(destination, child.name), copied, total, progress);
            return;
        }
        // Resume-friendly: skip files already copied completely.
        if (destination.isFile() && destination.length() == entry.size && entry.size > 0) {
            copied[0] += entry.size;
            progress.update(copied[0], total, entry.name);
            return;
        }
        Uri uri = DocumentsContract.buildDocumentUriUsingTree(tree, entry.documentId);
        File temporary = new File(destination.getPath() + ".part");
        try (InputStream in = resolver.openInputStream(uri); OutputStream out = new FileOutputStream(temporary)) {
            if (in == null)
                throw new IOException("cannot read " + entry.name);
            byte[] buffer = new byte[1 << 20];
            int n;
            long lastReport = 0;
            while ((n = in.read(buffer)) > 0) {
                out.write(buffer, 0, n);
                copied[0] += n;
                if (copied[0] - lastReport > (8 << 20)) {
                    lastReport = copied[0];
                    progress.update(copied[0], total, entry.name);
                }
            }
        }
        destination.delete();
        if (!temporary.renameTo(destination))
            throw new IOException("cannot save " + destination);
        progress.update(copied[0], total, entry.name);
    }
}

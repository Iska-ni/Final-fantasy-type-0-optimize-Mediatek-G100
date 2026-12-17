package app.type0.shell;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** Read-only ISO9660/PSP probe. Pure Java so it is unit-tested off-device. Reads metadata only. */
public final class IsoProbe {
    private static final int SECTOR = 2048;
    private static final int MAX_DEPTH = 32;
    private static final int MAX_ENTRIES = 300000;
    private static final long MAX_DIR_BYTES = 64L << 20;

    public interface Source {
        long size() throws IOException;

        /** Reads up to len bytes at pos; returns bytes read or -1 at end. */
        int read(long pos, byte[] dst, int off, int len) throws IOException;
    }

    public static final class Result {
        public String volumeId = "";
        public String systemId = "";
        public long sizeBytes;
        public long declaredBytes;
        public boolean truncated;
        public String unsupportedContainer; // "CISO"/"ZISO" or null
        public Map<String, Object> sfo = new LinkedHashMap<>();
        public String umdData;
        public int fileCount;
        public final List<String> files = new ArrayList<>();       // "path<TAB>size"
        public final List<String> executables = new ArrayList<>(); // "path<TAB>size<TAB>magic"
        public final List<String> notes = new ArrayList<>();

        public String discId() {
            Object v = sfo.get("DISC_ID");
            return v == null ? "" : v.toString();
        }

        public String title() {
            Object v = sfo.get("TITLE");
            return v == null ? "" : v.toString();
        }
    }

    private static final class Ent {
        final String path;
        final long lba;
        final long size;
        final boolean dir;

        Ent(String path, long lba, long size, boolean dir) {
            this.path = path;
            this.lba = lba;
            this.size = size;
            this.dir = dir;
        }
    }

    private final Source src;
    private final Map<String, Ent> entries = new LinkedHashMap<>();

    private IsoProbe(Source src) {
        this.src = src;
    }

    public static Result probe(Source src) throws IOException {
        return new IsoProbe(src).run();
    }

    private byte[] readExact(long pos, int len) throws IOException {
        byte[] b = new byte[len];
        int got = 0;
        while (got < len) {
            int n = src.read(pos + got, b, got, len - got);
            if (n <= 0) throw new IOException("Short read at offset " + (pos + got));
            got += n;
        }
        return b;
    }

    private static long u32(byte[] b, int o) {
        return (b[o] & 0xFFL) | ((b[o + 1] & 0xFFL) << 8) | ((b[o + 2] & 0xFFL) << 16) | ((b[o + 3] & 0xFFL) << 24);
    }

    private static String ascii(byte[] b, int off, int len) {
        return new String(b, off, len, StandardCharsets.US_ASCII).trim();
    }

    private Result run() throws IOException {
        Result r = new Result();
        r.sizeBytes = src.size();
        if (r.sizeBytes >= 4) {
            byte[] m = readExact(0, 4);
            String s = new String(m, StandardCharsets.ISO_8859_1);
            if (s.equals("CISO") || s.equals("ZISO")) {
                r.unsupportedContainer = s;
                r.notes.add(s + " compressed image: provide a plain ISO9660 image.");
                return r;
            }
        }
        if (r.sizeBytes < 18L * SECTOR) throw new IOException("Too small to be an ISO9660 image");
        byte[] pvd = readExact(16L * SECTOR, SECTOR);
        if (pvd[0] != 1 || !"CD001".equals(new String(pvd, 1, 5, StandardCharsets.US_ASCII))) {
            throw new IOException("No ISO9660 primary volume descriptor at sector 16");
        }
        r.systemId = ascii(pvd, 8, 32);
        r.volumeId = ascii(pvd, 40, 32);
        r.declaredBytes = u32(pvd, 80) * SECTOR;
        r.truncated = r.sizeBytes < r.declaredBytes;
        scan(u32(pvd, 156 + 2), u32(pvd, 156 + 10), "", 0);

        for (Ent e : entries.values()) {
            if (e.dir) continue;
            r.fileCount++;
            r.files.add(e.path + "\t" + e.size);
            String up = e.path.toUpperCase();
            boolean sysdir = up.startsWith("PSP_GAME/SYSDIR/");
            boolean module = up.endsWith(".PRX") || up.endsWith(".ELF") || up.endsWith("/BOOT.BIN") || up.endsWith("/EBOOT.BIN");
            if ((sysdir || module) && e.size >= 4) {
                byte[] h = readExact(e.lba * SECTOR, 4);
                r.executables.add(e.path + "\t" + e.size + "\t" + magicName(h));
            }
        }
        Ent sfo = entries.get("PSP_GAME/PARAM.SFO");
        if (sfo != null && sfo.size > 0 && sfo.size <= (1 << 20)) {
            r.sfo = parseSfo(readExact(sfo.lba * SECTOR, (int) sfo.size));
        } else {
            r.notes.add("PSP_GAME/PARAM.SFO not found");
        }
        Ent umd = entries.get("UMD_DATA.BIN");
        if (umd != null && umd.size > 0) {
            int n = (int) Math.min(umd.size, 256);
            byte[] u = readExact(umd.lba * SECTOR, n);
            int z = 0;
            while (z < u.length && u[z] != 0) z++;
            r.umdData = new String(u, 0, z, StandardCharsets.US_ASCII);
        }
        return r;
    }

    static String magicName(byte[] h) {
        if (h[0] == '~' && h[1] == 'P' && h[2] == 'S' && h[3] == 'P') return "~PSP (encrypted)";
        if (h[0] == 0 && h[1] == 'P' && h[2] == 'B' && h[3] == 'P') return "PBP";
        if (h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F') return "ELF";
        return String.format("other %02x%02x%02x%02x", h[0], h[1], h[2], h[3]);
    }

    private void scan(long lba, long size, String prefix, int depth) throws IOException {
        if (depth > MAX_DEPTH) throw new IOException("Directory nesting too deep");
        if (size > MAX_DIR_BYTES) throw new IOException("Directory record implausibly large");
        byte[] d = readExact(lba * SECTOR, (int) size);
        int pos = 0;
        while (pos < d.length) {
            int recLen = d[pos] & 0xFF;
            if (recLen == 0) {
                pos = (pos / SECTOR + 1) * SECTOR;
                continue;
            }
            if (pos + recLen > d.length || recLen < 34) break;
            long eLba = u32(d, pos + 2);
            long eSize = u32(d, pos + 10);
            boolean isDir = (d[pos + 25] & 2) != 0;
            int nameLen = d[pos + 32] & 0xFF;
            if (pos + 33 + nameLen > d.length) break;
            int first = d[pos + 33] & 0xFF;
            String name = new String(d, pos + 33, nameLen, StandardCharsets.US_ASCII);
            pos += recLen;
            if (nameLen == 1 && (first == 0 || first == 1)) continue;
            int semi = name.indexOf(';');
            if (semi >= 0) name = name.substring(0, semi);
            String full = prefix.isEmpty() ? name : prefix + "/" + name;
            if (entries.size() >= MAX_ENTRIES) throw new IOException("Too many directory entries");
            entries.put(full.toUpperCase(), new Ent(full, eLba, eSize, isDir));
            if (isDir) scan(eLba, eSize, full, depth + 1);
        }
    }

    public static Map<String, Object> parseSfo(byte[] b) throws IOException {
        if (b.length < 20 || b[0] != 0 || b[1] != 'P' || b[2] != 'S' || b[3] != 'F') {
            throw new IOException("PARAM.SFO has no \\0PSF magic");
        }
        long keyOff = u32(b, 8);
        long dataOff = u32(b, 12);
        long count = u32(b, 16);
        Map<String, Object> out = new LinkedHashMap<>();
        for (int i = 0; i < count && i < 256; i++) {
            int base = 20 + i * 16;
            if (base + 16 > b.length) break;
            int kOff = (b[base] & 0xFF) | ((b[base + 1] & 0xFF) << 8);
            int fmt = (b[base + 2] & 0xFF) | ((b[base + 3] & 0xFF) << 8);
            int len = (int) u32(b, base + 4);
            int dOff = (int) u32(b, base + 12);
            int ks = (int) keyOff + kOff;
            int ke = ks;
            while (ke < b.length && b[ke] != 0) ke++;
            String key = new String(b, ks, ke - ks, StandardCharsets.US_ASCII);
            int ds = (int) dataOff + dOff;
            if (ds < 0 || len < 0 || ds + len > b.length) continue;
            if (fmt == 0x0404) {
                if (len >= 4) out.put(key, u32(b, ds));
            } else {
                int e = ds;
                while (e < ds + len && b[e] != 0) e++;
                out.put(key, new String(b, ds, e - ds, StandardCharsets.UTF_8));
            }
        }
        return out;
    }
}

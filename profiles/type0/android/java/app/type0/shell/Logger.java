package app.type0.shell;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.function.Consumer;

/**
 * Session log plus categorised reports. Lines are kept in memory until a folder is available,
 * then written (and flushed per line) to {root}/logs/session-ID.log. Reports go to
 * {root}/{category}/TIMESTAMP-title.txt where category is crash, render, blackscreen or stuck.
 */
public final class Logger {
    private static final int RING = 600;
    private static final Logger INSTANCE = new Logger();

    public static Logger get() {
        return INSTANCE;
    }

    public final String sessionId = stamp(new Date());
    private final ArrayDeque<String> ring = new ArrayDeque<>();
    private final List<String[]> pendingReports = new ArrayList<>();
    private File root;
    private FileOutputStream out;
    private Consumer<String> tee = s -> { };

    private Logger() { }

    private static String stamp(Date d) {
        return new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(d);
    }

    public synchronized void setTee(Consumer<String> t) {
        tee = t;
    }

    public synchronized File root() {
        return root;
    }

    /** Switches the output folder; the in-memory history is written first so nothing is lost. */
    public synchronized boolean setRoot(File newRoot) {
        try {
            File logs = new File(newRoot, "logs");
            for (String d : new String[] {"logs", "crash", "render", "blackscreen", "stuck"}) {
                File f = new File(newRoot, d);
                if (!f.isDirectory() && !f.mkdirs()) throw new IOException("cannot create " + f);
            }
            FileOutputStream fresh = new FileOutputStream(new File(logs, "session-" + sessionId + ".log"), true);
            if (out != null) {
                try { out.close(); } catch (IOException ignored) { }
            }
            out = fresh;
            root = newRoot;
            for (String l : ring) write(l);
            for (String[] r : pendingReports) writeReport(r[0], r[1], r[2]);
            pendingReports.clear();
            return true;
        } catch (IOException e) {
            line("W", "Logger", "cannot use folder " + newRoot + ": " + e);
            return false;
        }
    }

    private void write(String l) {
        if (out == null) return;
        try {
            out.write((l + "\n").getBytes(StandardCharsets.UTF_8));
            out.flush();
        } catch (IOException ignored) { }
    }

    private void line(String level, String tag, String msg) {
        String l = new SimpleDateFormat("HH:mm:ss.SSS", Locale.ROOT).format(new Date()) + " " + level + "/" + tag + ": " + msg;
        if (ring.size() >= RING) ring.removeFirst();
        ring.addLast(l);
        write(l);
        tee.accept(l);
    }

    public synchronized void i(String tag, String msg) {
        line("I", tag, msg);
    }

    public synchronized void w(String tag, String msg) {
        line("W", tag, msg);
    }

    public synchronized void e(String tag, String msg, Throwable t) {
        line("E", tag, t == null ? msg : msg + "\n" + stack(t));
    }

    public synchronized String recent(int n) {
        List<String> all = new ArrayList<>(ring);
        int from = Math.max(0, all.size() - n);
        return String.join("\n", all.subList(from, all.size()));
    }

    public static String stack(Throwable t) {
        StringWriter sw = new StringWriter();
        t.printStackTrace(new PrintWriter(sw));
        return sw.toString();
    }

    /** Writes a report file under the category folder (or queues it until a folder exists). */
    public synchronized void report(String category, String title, String body) {
        line("E", "REPORT", category + ": " + title);
        String name = stamp(new Date()) + "-" + title.replaceAll("[^A-Za-z0-9._-]", "_") + ".txt";
        String content = body + "\n\n--- last log lines ---\n" + recent(120) + "\n";
        if (root == null) {
            pendingReports.add(new String[] {category, name, content});
        } else {
            writeReport(category, name, content);
        }
    }

    private void writeReport(String category, String name, String content) {
        try (FileOutputStream f = new FileOutputStream(new File(new File(root, category), name))) {
            f.write(content.getBytes(StandardCharsets.UTF_8));
            f.getFD().sync();
        } catch (IOException e) {
            line("W", "Logger", "cannot write report " + name + ": " + e);
        }
    }
}

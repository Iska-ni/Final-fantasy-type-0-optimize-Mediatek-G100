package app.type0.shell;

import android.os.Handler;
import android.os.SystemClock;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Map;
import java.util.function.BooleanSupplier;

/** Polls the render thread and the UI thread once a second and writes reports on trouble. */
final class Watchdog extends Thread {
    private static final long LIMIT_MS = 5000;
    private final Handler ui;
    private final BooleanSupplier surfaceExists;
    private final WatchdogLogic logic = new WatchdogLogic(LIMIT_MS);
    private final Logger log = Logger.get();
    private volatile boolean uiPending;
    private long uiPostedAt;
    private boolean uiReported;
    private volatile boolean stop;

    Watchdog(Handler ui, BooleanSupplier surfaceExists) {
        super("type0-watchdog");
        setDaemon(true);
        this.ui = ui;
        this.surfaceExists = surfaceExists;
    }

    void shutdown() {
        stop = true;
    }

    @Override
    public void run() {
        while (!stop) {
            try {
                Thread.sleep(1000);
                tick();
            } catch (InterruptedException e) {
                return;
            } catch (Throwable t) {
                log.e("Watchdog", "watchdog error", t);
            }
        }
    }

    private void drainNativeLog() {
        String s = NativeBridge.drainLog();
        if (s == null || s.isEmpty()) return;
        for (String l : s.split("\n")) {
            if (!l.isEmpty()) log.i("native", l);
        }
    }

    private void tick() {
        long now = SystemClock.elapsedRealtime();
        if (!uiPending) {
            uiPending = true;
            uiPostedAt = now;
            uiReported = false;
            ui.post(() -> uiPending = false);
        } else if (now - uiPostedAt >= LIMIT_MS && !uiReported) {
            uiReported = true;
            log.report("stuck", "ui-thread",
                    "The UI thread did not run a posted task for " + (now - uiPostedAt) + " ms.\n\n" + threadDump());
        }

        drainNativeLog();
        int state = NativeBridge.state();
        long frames = NativeBridge.frames();
        WatchdogLogic.Verdict v = logic.poll(now, state, frames, surfaceExists.getAsBoolean());
        switch (v) {
            case RENDER_FAILED:
                log.report("render", "vulkan-failure", "Vulkan/render failure.\nError: " + NativeBridge.lastError()
                        + "\nStage: " + NativeBridge.stage() + "\nFrames presented: " + frames
                        + "\n\n" + NativeBridge.deviceReport());
                break;
            case BLACK_SCREEN:
                log.report("blackscreen", "no-frames-presented", "A surface exists and the renderer reports running, but no frame\n"
                        + "was presented for " + LIMIT_MS + " ms (state=" + state + ", frames=" + frames + ").\n"
                        + "Stage: " + NativeBridge.stage() + "\n\n" + NativeBridge.deviceReport());
                break;
            case RENDER_STUCK:
                log.report("stuck", "render-" + (state == WatchdogLogic.STATE_INIT ? "init" : "loop"),
                        "Render side made no progress for " + LIMIT_MS + " ms (state=" + state + ", frames=" + frames + ").\n"
                        + "Stage: " + NativeBridge.stage() + "\n\n" + threadDump());
                break;
            default:
                break;
        }
    }

    static String threadDump() {
        StringBuilder sb = new StringBuilder("--- Java threads ---\n");
        for (Map.Entry<Thread, StackTraceElement[]> e : Thread.getAllStackTraces().entrySet()) {
            sb.append(e.getKey().getName()).append(" [").append(e.getKey().getState()).append("]\n");
            for (StackTraceElement f : e.getValue()) sb.append("    at ").append(f).append('\n');
        }
        sb.append("\n--- Native threads (/proc/self/task: name, state) ---\n");
        File[] tasks = new File("/proc/self/task").listFiles();
        if (tasks != null) {
            for (File t : tasks) {
                try {
                    String comm = new String(Files.readAllBytes(new File(t, "comm").toPath()), StandardCharsets.UTF_8).trim();
                    String stat = new String(Files.readAllBytes(new File(t, "stat").toPath()), StandardCharsets.UTF_8);
                    int close = stat.lastIndexOf(')');
                    String st = close >= 0 && close + 2 < stat.length() ? stat.substring(close + 2, close + 3) : "?";
                    sb.append(t.getName()).append(' ').append(comm).append(" state=").append(st).append('\n');
                } catch (Exception ignored) { }
            }
        }
        return sb.toString();
    }
}

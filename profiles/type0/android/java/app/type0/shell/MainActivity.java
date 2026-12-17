package app.type0.shell;

import android.Manifest;
import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.Settings;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;

/**
 * Type-0 shell: picks the user's ISO (never copied into the APK), probes it, draws with Vulkan,
 * and writes logs/crash/render/blackscreen/stuck reports to /storage/emulated/0/fftype0.
 * It does not run the game: the recompiled game code is not part of this build.
 */
public final class MainActivity extends Activity implements SurfaceHolder.Callback {
    private static final int REQ_ISO = 1;
    private static final int REQ_STORAGE = 2;
    private static final String TAG = "Main";

    private final Logger log = Logger.get();
    private final Handler ui = new Handler(Looper.getMainLooper());
    private TextView status;
    private Button grantButton;
    private SharedPreferences prefs;
    private volatile boolean surfaceExists;
    private volatile IsoProbe.Result iso;
    private volatile String isoError = "";
    private volatile boolean isoBusy;
    private boolean fullAccess;
    private boolean checkedPrevious;
    private Watchdog watchdog;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        log.setTee(l -> android.util.Log.i("type0", l));
        installCrashHandler();
        prefs = getSharedPreferences("type0", MODE_PRIVATE);
        buildUi();
        log.i(TAG, "Type-0 shell starting. " + deviceInfo());
        log.i(TAG, "Native library loaded: " + NativeBridge.loaded + (NativeBridge.loaded ? "" : " (" + NativeBridge.loadError + ")"));
        ensureLogRoot();
        String saved = prefs.getString("iso", null);
        if (saved != null) probeIso(Uri.parse(saved));
        watchdog = new Watchdog(ui, () -> surfaceExists);
        watchdog.start();
        ui.post(statusTick);
    }

    private String deviceInfo() {
        boolean vk = getPackageManager().hasSystemFeature(PackageManager.FEATURE_VULKAN_HARDWARE_VERSION, 0x401000);
        return "device=" + Build.MANUFACTURER + " " + Build.MODEL + " android=" + Build.VERSION.RELEASE + " sdk=" + Build.VERSION.SDK_INT
                + " abi=" + Build.SUPPORTED_ABIS[0] + " hw=" + Build.HARDWARE + " vulkan1.1_feature=" + vk;
    }

    private void installCrashHandler() {
        final Thread.UncaughtExceptionHandler prev = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((t, e) -> {
            try {
                log.report("crash", "java-" + e.getClass().getSimpleName(),
                        "Uncaught exception in thread " + t.getName() + "\n" + Logger.stack(e) + "\n" + deviceInfo()
                                + "\nNative state=" + NativeBridge.state() + " frames=" + NativeBridge.frames()
                                + " stage=" + NativeBridge.stage());
            } catch (Throwable ignored) { }
            if (prev != null) prev.uncaughtException(t, e);
        });
    }

    private void buildUi() {
        FrameLayout root = new FrameLayout(this);
        SurfaceView sv = new SurfaceView(this);
        sv.getHolder().addCallback(this);
        root.addView(sv, new FrameLayout.LayoutParams(-1, -1));

        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setBackgroundColor(Color.argb(170, 0, 0, 0));
        panel.setPadding(24, 16, 24, 16);
        status = new TextView(this);
        status.setTextColor(Color.WHITE);
        status.setTextSize(12);
        panel.addView(status);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.addView(button("Select ISO", v -> pickIso()));
        row.addView(button("Start game", v -> startGame()));
        grantButton = button("Grant storage access", v -> grantStorage());
        row.addView(grantButton);
        panel.addView(row);
        LinearLayout row2 = new LinearLayout(this);
        row2.setOrientation(LinearLayout.HORIZONTAL);
        row2.addView(button("Test Java crash", v -> ui.post(() -> { throw new RuntimeException("Test Java crash requested by user"); })));
        row2.addView(button("Test native crash", v -> NativeBridge.crashNow()));
        panel.addView(row2);

        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(-2, -2, Gravity.TOP | Gravity.START);
        root.addView(panel, lp);
        setContentView(root);
    }

    private Button button(String text, View.OnClickListener l) {
        Button bt = new Button(this);
        bt.setText(text);
        bt.setTextSize(11);
        bt.setAllCaps(false);
        bt.setOnClickListener(l);
        return bt;
    }

    // ---- storage / log folder -------------------------------------------------------------

    private void ensureLogRoot() {
        boolean full;
        if (Build.VERSION.SDK_INT >= 30) {
            full = Environment.isExternalStorageManager();
        } else {
            full = checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
        }
        fullAccess = full;
        if (grantButton != null) grantButton.setVisibility(full ? View.GONE : View.VISIBLE);
        File want = full ? new File(Environment.getExternalStorageDirectory(), "fftype0") : null;
        File cur = log.root();
        if (want != null && (cur == null || !cur.getAbsolutePath().equals(want.getAbsolutePath()))) {
            if (log.setRoot(want)) {
                log.i(TAG, "Logging to " + want);
            } else {
                log.w(TAG, "Could not use " + want + "; staying on the app-private folder");
            }
        }
        if (log.root() == null) {
            File base = getExternalFilesDir(null);
            if (base == null) base = getFilesDir();
            File fb = new File(base, "fftype0");
            if (log.setRoot(fb)) {
                log.w(TAG, "Storage access not granted yet. Logging to " + fb + " until it is.");
            } else {
                log.w(TAG, "No writable log folder yet; keeping logs in memory.");
            }
        }
        if (log.root() != null) {
            NativeBridge.init(new File(new File(log.root(), "crash"), "native-crash-" + log.sessionId + ".txt").getPath(), log.sessionId);
            if (!checkedPrevious) {
                checkedPrevious = true;
                checkPreviousSession();
            }
        }
    }

    private void checkPreviousSession() {
        File[] fs = new File(log.root(), "logs").listFiles(
                (d, n) -> n.startsWith("session-") && n.endsWith(".log") && !n.contains(log.sessionId));
        if (fs == null || fs.length == 0) return;
        File newest = fs[0];
        for (File f : fs) if (f.lastModified() > newest.lastModified()) newest = f;
        try (RandomAccessFile r = new RandomAccessFile(newest, "r")) {
            long n = Math.min(r.length(), 4096);
            byte[] tail = new byte[(int) n];
            r.seek(r.length() - n);
            r.readFully(tail);
            if (!new String(tail, StandardCharsets.UTF_8).contains("SESSION CLEAN EXIT")) {
                log.w(TAG, "Previous session " + newest.getName() + " did not end cleanly (crash, kill or swipe-away). See crash/ and stuck/.");
            }
        } catch (IOException ignored) { }
    }

    private void grantStorage() {
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName())));
            } catch (ActivityNotFoundException e) {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
        } else {
            requestPermissions(new String[] {Manifest.permission.WRITE_EXTERNAL_STORAGE}, REQ_STORAGE);
        }
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] perms, int[] res) {
        ensureLogRoot();
    }

    @Override
    protected void onResume() {
        super.onResume();
        ensureLogRoot();
    }

    // ---- ISO ------------------------------------------------------------------------------

    private void pickIso() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        startActivityForResult(i, REQ_ISO);
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        if (req != REQ_ISO || res != RESULT_OK || data == null || data.getData() == null) return;
        Uri u = data.getData();
        try {
            getContentResolver().takePersistableUriPermission(u, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (RuntimeException e) {
            log.w(TAG, "Could not persist read permission for " + u + ": " + e);
        }
        prefs.edit().putString("iso", u.toString()).apply();
        probeIso(u);
    }

    private void probeIso(Uri uri) {
        isoBusy = true;
        isoError = "";
        iso = null;
        new Thread(() -> {
            try (ParcelFileDescriptor pfd = getContentResolver().openFileDescriptor(uri, "r");
                 FileInputStream in = new FileInputStream(pfd.getFileDescriptor())) {
                final FileChannel ch = in.getChannel();
                long st = pfd.getStatSize();
                final long size = st > 0 ? st : ch.size();
                IsoProbe.Result r = IsoProbe.probe(new IsoProbe.Source() {
                    @Override public long size() { return size; }
                    @Override public int read(long pos, byte[] d, int off, int len) throws IOException {
                        return ch.read(ByteBuffer.wrap(d, off, len), pos);
                    }
                });
                iso = r;
                logIso(r);
            } catch (Throwable t) {
                isoError = t.toString();
                log.e(TAG, "ISO probe failed for " + uri, t);
            } finally {
                isoBusy = false;
            }
        }, "iso-probe").start();
    }

    private void logIso(IsoProbe.Result r) {
        StringBuilder sb = new StringBuilder();
        sb.append("size=").append(r.sizeBytes).append(" declared=").append(r.declaredBytes)
                .append(r.truncated ? " (TRUNCATED image)" : "").append('\n');
        sb.append("volume_id=").append(r.volumeId).append(" system_id=").append(r.systemId).append('\n');
        sb.append("PARAM.SFO=").append(r.sfo).append('\n');
        sb.append("UMD_DATA.BIN=").append(r.umdData).append('\n');
        sb.append("files=").append(r.fileCount).append('\n');
        if (r.unsupportedContainer != null) sb.append("UNSUPPORTED container: ").append(r.unsupportedContainer).append('\n');
        for (String n : r.notes) sb.append("note: ").append(n).append('\n');
        sb.append("executable candidates (path, size, magic):\n");
        for (String e : r.executables) sb.append("  ").append(e).append('\n');
        log.i("iso", sb.toString());
        File root = log.root();
        if (root == null) return;
        try (FileOutputStream f = new FileOutputStream(new File(root, "iso-info.txt"))) {
            f.write(sb.toString().getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            log.w("iso", "cannot write iso-info.txt: " + e);
        }
        try (FileOutputStream f = new FileOutputStream(new File(root, "iso-files.txt"))) {
            f.write((String.join("\n", r.files) + "\n").getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            log.w("iso", "cannot write iso-files.txt: " + e);
        }
    }

    // ---- game -----------------------------------------------------------------------------

    private void startGame() {
        if (iso == null || iso.unsupportedContainer != null) {
            log.w(TAG, "Start requested but no usable ISO is selected.");
            return;
        }
        try {
            System.loadLibrary("type0game");
            log.w(TAG, "libtype0game.so is present, but this shell defines no entry point for it yet.");
        } catch (UnsatisfiedLinkError e) {
            log.w(TAG, "Start requested: the recompiled game code (libtype0game.so) is not part of this build, so the game cannot run. ISO is selected and probed only.");
        }
    }

    // ---- surface / status -----------------------------------------------------------------

    @Override public void surfaceCreated(SurfaceHolder h) {
        surfaceExists = true;
        log.i(TAG, "surfaceCreated");
        NativeBridge.surfaceCreated(h.getSurface());
    }

    @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) {
        log.i(TAG, "surfaceChanged " + w + "x" + hh + " format=" + f);
    }

    @Override public void surfaceDestroyed(SurfaceHolder h) {
        log.i(TAG, "surfaceDestroyed");
        surfaceExists = false;
        NativeBridge.surfaceDestroyed();
    }

    private final Runnable statusTick = new Runnable() {
        @Override public void run() {
            StringBuilder sb = new StringBuilder("Type-0 shell (no game code in this build)\n");
            File root = log.root();
            sb.append("Logs: ").append(root == null ? "memory only" : root.getPath()).append(fullAccess ? "" : "  [app-private: grant storage access]").append('\n');
            sb.append("Render: ").append(new String[] {"idle", "init", "running", "FAILED"}[Math.max(0, Math.min(3, NativeBridge.state()))])
                    .append("  frames=").append(NativeBridge.frames()).append('\n');
            IsoProbe.Result r = iso;
            if (isoBusy) sb.append("ISO: reading...\n");
            else if (!isoError.isEmpty()) sb.append("ISO error: ").append(isoError).append('\n');
            else if (r == null) sb.append("ISO: none selected\n");
            else if (r.unsupportedContainer != null) sb.append("ISO: ").append(r.unsupportedContainer).append(" is not supported; use a plain ISO\n");
            else sb.append("ISO: DISC_ID=").append(r.discId()).append(" title=").append(r.title()).append(" files=").append(r.fileCount).append('\n');
            status.setText(sb.toString());
            ui.postDelayed(this, 1000);
        }
    };

    @Override
    protected void onDestroy() {
        if (watchdog != null) watchdog.shutdown();
        ui.removeCallbacks(statusTick);
        if (isFinishing()) log.i(TAG, "SESSION CLEAN EXIT");
        super.onDestroy();
    }
}

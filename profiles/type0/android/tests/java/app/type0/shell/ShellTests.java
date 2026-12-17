package app.type0.shell;

import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.file.Files;
import java.nio.file.Path;

/** Plain-Java checks (no JUnit dependency). Run via tests/run_java_tests.sh. */
public final class ShellTests {
    static int failures;

    static void check(boolean ok, String what) {
        System.out.println((ok ? "ok   " : "FAIL ") + what);
        if (!ok) failures++;
    }

    static IsoProbe.Source file(Path p) throws IOException {
        RandomAccessFile f = new RandomAccessFile(p.toFile(), "r");
        return new IsoProbe.Source() {
            public long size() throws IOException { return f.length(); }
            public int read(long pos, byte[] d, int o, int l) throws IOException { f.seek(pos); return f.read(d, o, l); }
        };
    }

    public static void main(String[] args) throws Exception {
        Path iso = Path.of(args[0]);
        IsoProbe.Result r = IsoProbe.probe(file(iso));
        check("TESTVOL".equals(r.volumeId), "volume id");
        check("TEST00000".equals(r.discId()), "DISC_ID from PARAM.SFO");
        check("Synthetic".equals(r.title()), "TITLE from PARAM.SFO");
        check("TEST-00000|0000000000|0001|G".equals(r.umdData), "UMD_DATA.BIN");
        check(r.fileCount == 3, "file count is 3 (got " + r.fileCount + ")");
        check(r.executables.size() == 1 && r.executables.get(0).contains("~PSP"), "encrypted boot module flagged: " + r.executables);

        Path cso = Files.createTempFile("x", ".cso");
        Files.write(cso, new byte[] {'C', 'I', 'S', 'O', 0, 0, 0, 0});
        check("CISO".equals(IsoProbe.probe(file(cso)).unsupportedContainer), "CISO rejected with a reason");
        Path bad = Files.createTempFile("x", ".iso");
        Files.write(bad, new byte[40 * 2048]);
        try { IsoProbe.probe(file(bad)); check(false, "non-ISO rejected"); } catch (IOException e) { check(true, "non-ISO rejected"); }

        WatchdogLogic w = new WatchdogLogic(5000);
        check(w.poll(0, WatchdogLogic.STATE_INIT, 0, true) == WatchdogLogic.Verdict.OK, "init starts OK");
        check(w.poll(6000, WatchdogLogic.STATE_INIT, 0, true) == WatchdogLogic.Verdict.RENDER_STUCK, "stuck in init after limit");
        check(w.poll(7000, WatchdogLogic.STATE_INIT, 0, true) == WatchdogLogic.Verdict.OK, "stuck reported once");
        w = new WatchdogLogic(5000);
        w.poll(0, WatchdogLogic.STATE_RUNNING, 0, true);
        check(w.poll(4000, WatchdogLogic.STATE_RUNNING, 0, true) == WatchdogLogic.Verdict.OK, "no black before limit");
        check(w.poll(5000, WatchdogLogic.STATE_RUNNING, 0, true) == WatchdogLogic.Verdict.BLACK_SCREEN, "black screen: running, zero frames");
        check(w.poll(9000, WatchdogLogic.STATE_RUNNING, 0, true) == WatchdogLogic.Verdict.OK, "black reported once");
        w = new WatchdogLogic(5000);
        w.poll(0, WatchdogLogic.STATE_RUNNING, 10, true);
        check(w.poll(2000, WatchdogLogic.STATE_RUNNING, 50, true) == WatchdogLogic.Verdict.OK, "advancing frames OK");
        check(w.poll(7000, WatchdogLogic.STATE_RUNNING, 50, true) == WatchdogLogic.Verdict.RENDER_STUCK, "frames frozen => stuck");
        check(w.poll(8000, WatchdogLogic.STATE_RUNNING, 80, true) == WatchdogLogic.Verdict.OK, "recovers when frames advance");
        check(w.poll(14000, WatchdogLogic.STATE_RUNNING, 80, true) == WatchdogLogic.Verdict.RENDER_STUCK, "stuck can be reported again after recovery");
        w = new WatchdogLogic(5000);
        check(w.poll(0, WatchdogLogic.STATE_FAILED, 0, true) == WatchdogLogic.Verdict.RENDER_FAILED, "failure reported");
        check(w.poll(1000, WatchdogLogic.STATE_FAILED, 0, true) == WatchdogLogic.Verdict.OK, "failure reported once");
        w = new WatchdogLogic(5000);
        check(w.poll(0, WatchdogLogic.STATE_RUNNING, 0, false) == WatchdogLogic.Verdict.OK
                && w.poll(9000, WatchdogLogic.STATE_RUNNING, 0, false) == WatchdogLogic.Verdict.OK, "no surface => no verdict");

        Path dir = Files.createTempDirectory("t0log");
        Logger lg = Logger.get();
        lg.i("test", "before folder");
        lg.report("crash", "early report", "queued body");
        check(lg.setRoot(dir.toFile()), "logger folder set");
        lg.i("test", "after folder");
        String log = Files.readString(dir.resolve("logs/session-" + lg.sessionId + ".log"));
        check(log.contains("before folder") && log.contains("after folder"), "buffered lines flushed to file");
        check(Files.list(dir.resolve("crash")).count() == 1, "queued report written to crash/");
        lg.report("stuck", "t", "x");
        check(Files.list(dir.resolve("stuck")).count() == 1, "stuck report written");
        check(Files.isDirectory(dir.resolve("render")) && Files.isDirectory(dir.resolve("blackscreen")), "render/ and blackscreen/ exist");

        if (failures > 0) {
            System.out.println(failures + " FAILED");
            System.exit(1);
        }
        System.out.println("all passed");
    }
}

package app.type0.shell;

/**
 * Decides when the render side is failed, black or stuck. Pure logic (time is passed in), so it
 * is unit-tested off-device. Each condition is reported once until it clears.
 */
public final class WatchdogLogic {
    public enum Verdict { OK, RENDER_FAILED, BLACK_SCREEN, RENDER_STUCK }

    public static final int STATE_IDLE = 0;
    public static final int STATE_INIT = 1;
    public static final int STATE_RUNNING = 2;
    public static final int STATE_FAILED = 3;

    private final long limitMs;
    private long stateSinceMs = -1;
    private int lastState = -1;
    private long lastFrames = -1;
    private long lastAdvanceMs = -1;
    private boolean reportedFail;
    private boolean reportedBlack;
    private boolean reportedStuck;

    public WatchdogLogic(long limitMs) {
        this.limitMs = limitMs;
    }

    public Verdict poll(long nowMs, int state, long frames, boolean surfaceExists) {
        if (!surfaceExists && state != STATE_FAILED) {
            reset();
            lastState = state;
            return Verdict.OK;
        }
        if (state != lastState) {
            lastState = state;
            stateSinceMs = nowMs;
            lastFrames = frames;
            lastAdvanceMs = nowMs;
            if (state != STATE_FAILED) reportedFail = false;
            if (state == STATE_INIT) {
                reportedBlack = false;
                reportedStuck = false;
            }
        }
        if (state == STATE_FAILED) {
            if (!reportedFail) {
                reportedFail = true;
                return Verdict.RENDER_FAILED;
            }
            return Verdict.OK;
        }
        if (state == STATE_INIT && nowMs - stateSinceMs >= limitMs && !reportedStuck) {
            reportedStuck = true;
            return Verdict.RENDER_STUCK;
        }
        if (state == STATE_RUNNING) {
            if (frames != lastFrames) {
                lastFrames = frames;
                lastAdvanceMs = nowMs;
                reportedStuck = false;
            }
            if (frames == 0 && nowMs - stateSinceMs >= limitMs && !reportedBlack) {
                reportedBlack = true;
                return Verdict.BLACK_SCREEN;
            }
            if (frames > 0 && nowMs - lastAdvanceMs >= limitMs && !reportedStuck) {
                reportedStuck = true;
                return Verdict.RENDER_STUCK;
            }
        }
        return Verdict.OK;
    }

    private void reset() {
        stateSinceMs = -1;
        lastFrames = -1;
        lastAdvanceMs = -1;
        reportedFail = false;
        reportedBlack = false;
        reportedStuck = false;
    }
}

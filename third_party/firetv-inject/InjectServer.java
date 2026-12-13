/*
 * Tiny on-device key injector for Fire TV / Android.
 *
 * Runs as the ADB shell user via app_process:
 *   CLASSPATH=/data/local/tmp/inject.jar \
 *     app_process /data/local/tmp InjectServer [port]
 *
 * Technique borrowed from scrcpy (https://github.com/Genymobile/scrcpy):
 * a shell-uid app_process process disables hidden-API enforcement via
 * VMRuntime.setHiddenApiExemptions("L") and injects KeyEvents straight into
 * InputManager.injectInputEvent() — ~10-30 ms per key instead of ~1 s for a
 * fresh `input keyevent` process. Protocol is line-based TCP instead of
 * scrcpy's binary control channel, so it needs no adb forward.
 *
 * Commands (one per line, \n-terminated):
 *   KEY <keycode>    press+release Android keycode (e.g. KEY 20 = DPAD_DOWN)
 *   DOWN <keycode>   key-down only
 *   UP <keycode>     key-up only
 *   STATE            answers "awake"/"asleep" (IPowerManager.isInteractive)
 * Each accepted KEY/DOWN/UP line is answered "ok\n"; unknown lines get
 * "err\n". STATE reports wakefulness so clients need no adb round-trip.
 */
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.lang.reflect.Constructor;
import java.lang.reflect.Method;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;

public final class InjectServer {

    // android.view.KeyEvent actions
    private static final int ACTION_DOWN = 0;
    private static final int ACTION_UP = 1;
    // InputManager.INJECT_INPUT_EVENT_MODE_ASYNC
    private static final int INJECT_ASYNC = 0;

    public static void main(String[] args) throws Exception {
        exemptHiddenApis();

        Class<?> imCls = Class.forName("android.hardware.input.InputManager");
        Object im = imCls.getDeclaredMethod("getInstance").invoke(null);
        Class<?> inputEvent = Class.forName("android.view.InputEvent");
        Method inject = imCls.getDeclaredMethod("injectInputEvent",
                inputEvent, int.class);

        Class<?> keyEventCls = Class.forName("android.view.KeyEvent");
        // KeyEvent(long downTime, long eventTime, int action, int code, int repeat)
        Constructor<?> keyCtor = keyEventCls.getDeclaredConstructor(
                long.class, long.class, int.class, int.class, int.class);

        Class<?> clock = Class.forName("android.os.SystemClock");
        Method uptime = clock.getDeclaredMethod("uptimeMillis");

        int port = args.length > 0 ? Integer.parseInt(args[0]) : 16999;
        ServerSocket server = new ServerSocket(port);
        System.out.println("inject-server listening on " + port);
        while (true) {
            Socket s = server.accept();
            new Thread(new Handler(s, im, inject, keyCtor, uptime),
                    "inject-client").start();
        }
    }

    // scrcpy/Workarounds trick: exempt all hidden APIs so the reflection
    // calls above are not blocked on Android 9+
    private static void exemptHiddenApis() {
        try {
            Class<?> rt = Class.forName("dalvik.system.VMRuntime");
            Object runtime = rt.getDeclaredMethod("getRuntime").invoke(null);
            rt.getDeclaredMethod("setHiddenApiExemptions", String[].class)
                    .invoke(runtime, (Object) new String[]{"L"});
        } catch (Throwable ignored) {
            // best effort — injection may still work unexempted
        }
    }

    private static final class Handler implements Runnable {
        private final Socket socket;
        private final Object im;
        private final Method inject;
        private final Constructor<?> keyCtor;
        private final Method uptime;

        Handler(Socket socket, Object im, Method inject,
                Constructor<?> keyCtor, Method uptime) {
            this.socket = socket;
            this.im = im;
            this.inject = inject;
            this.keyCtor = keyCtor;
            this.uptime = uptime;
        }

        @Override
        public void run() {
            try (Socket s = socket;
                 BufferedReader in = new BufferedReader(
                         new InputStreamReader(s.getInputStream(),
                                 StandardCharsets.UTF_8))) {
                OutputStream out = s.getOutputStream();
                String line;
                while ((line = in.readLine()) != null) {
                    try {
                        out.write((handle(line.trim()) + "\n")
                                .getBytes(StandardCharsets.UTF_8));
                        out.flush();
                    } catch (Exception e) {
                        out.write("err\n".getBytes(StandardCharsets.UTF_8));
                        out.flush();
                    }
                }
            } catch (Exception ignored) {
                // client went away
            }
        }

        private String handle(String line) throws Exception {
            if (line.isEmpty()) {
                return "ok";
            }
            if (line.equalsIgnoreCase("STATE")) {
                return powerState();
            }
            int sp = line.indexOf(' ');
            if (sp < 0) {
                return "err";
            }
            String cmd = line.substring(0, sp).toUpperCase();
            int code;
            try {
                code = Integer.parseInt(line.substring(sp + 1).trim());
            } catch (NumberFormatException e) {
                return "err";
            }
            switch (cmd) {
                case "KEY":
                    press(code, ACTION_DOWN);
                    return press(code, ACTION_UP) ? "ok" : "err";
                case "DOWN":
                    return press(code, ACTION_DOWN) ? "ok" : "err";
                case "UP":
                    return press(code, ACTION_UP) ? "ok" : "err";
                default:
                    return "err";
            }
        }

        // IPowerManager.isInteractive() via the power binder — no Context
        // needed, so no ActivityThread/Looper setup like scrcpy's.
        private String powerState() {
            try {
                Class<?> smCls = Class.forName("android.os.ServiceManager");
                Object binder = smCls
                        .getDeclaredMethod("getService", String.class)
                        .invoke(null, "power");
                Class<?> ibinderCls = Class.forName("android.os.IBinder");
                Class<?> stubCls = Class
                        .forName("android.os.IPowerManager$Stub");
                Object pm = stubCls
                        .getDeclaredMethod("asInterface", ibinderCls)
                        .invoke(null, binder);
                boolean interactive = (Boolean) Class
                        .forName("android.os.IPowerManager")
                        .getDeclaredMethod("isInteractive")
                        .invoke(pm);
                return interactive ? "awake" : "asleep";
            } catch (Throwable t) {
                // Fallback: dumpsys works for the shell uid too.
                try {
                    Process p = Runtime.getRuntime()
                            .exec(new String[]{"sh", "-c",
                                    "dumpsys power | grep mWakefulness="});
                    String out = new String(p.getInputStream().readAllBytes(),
                            StandardCharsets.UTF_8);
                    return out.contains("mWakefulness=Awake")
                            ? "awake" : "asleep";
                } catch (Throwable t2) {
                    return "err";
                }
            }
        }

        private boolean press(int code, int action) throws Exception {
            long now = (Long) uptime.invoke(null);
            Object ev = keyCtor.newInstance(now, now, action, code, 0);
            return (Boolean) inject.invoke(im, ev, INJECT_ASYNC);
        }
    }
}

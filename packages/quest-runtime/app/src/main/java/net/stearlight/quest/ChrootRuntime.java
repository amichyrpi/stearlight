package net.stearlight.quest;

import java.io.File;
import java.util.concurrent.TimeUnit;

/** A root-manager request and its lifetime pipe for the private Linux session. */
final class ChrootRuntime {
    private static final String[] SU_PATHS = {
        "/system/bin/su", "/system/xbin/su", "/product/bin/su", "/vendor/bin/su", "/sbin/su"
    };

    static ProcessBuilder launcher(File files, String nativeDirectory, int appPid) {
        File helper = new File(nativeDirectory, "libquest_chroot.so");
        if (!helper.canExecute()) return null;
        for (String path : SU_PATHS) {
            if (new File(path).canExecute()) {
                String command = "exec " + quote(helper.getAbsolutePath()) + " " + appPid
                    + " " + quote(files.getAbsolutePath());
                ProcessBuilder builder = new ProcessBuilder(path, "-c", command);
                builder.environment().remove("LD_PRELOAD");
                builder.environment().remove("LD_LIBRARY_PATH");
                return builder;
            }
        }
        return null;
    }

    static boolean waitForStart(Process process, File marker, long seconds) throws InterruptedException {
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(seconds);
        while (process.isAlive() && System.nanoTime() < deadline) {
            if (marker.isFile()) return true;
            process.waitFor(100, TimeUnit.MILLISECONDS);
        }
        return marker.isFile();
    }

    private static String quote(String value) {
        return "'" + value.replace("'", "'\\''") + "'";
    }

    private ChrootRuntime() {}
}

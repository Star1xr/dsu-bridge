package com.star1xr.dsubridge;

import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.TimeUnit;

public class RemoteBridgeService extends IRemoteBridge.Stub {
    private static final String BIN_PATH = "/data/local/tmp/dsu_bridge";
    private static final String TMP_PATH = "/data/local/tmp/dsu_bridge.tmp";
    private static final String LOG_PATH = "/data/local/tmp/dsu-bridge.log";
    private static final String PID_PATH = "/data/local/tmp/dsu-bridge.pid";
    private static final String DEVICE_NAME = "dsu_bridge";

    private Process process;
    private int pid = -1;

    public RemoteBridgeService() {
    }

    @Override
    public synchronized String ping() {
        StringBuilder out = new StringBuilder();
        String status = readFile("/proc/self/status");
        if (status != null) {
            for (String line : status.split("\\n")) {
                if (line.startsWith("Uid:") || line.startsWith("Groups:")) {
                    out.append(line).append('\n');
                }
            }
        }
        String context = readFile("/proc/self/attr/current");
        out.append("selinux=").append(context == null ? "unknown" : context.trim()).append('\n');
        out.append("uinput=").append(probeUinput()).append('\n');
        File bin = new File(BIN_PATH);
        if (bin.isFile()) {
            out.append("binary=").append(bin.length()).append(" bytes, ")
                    .append(bin.canExecute() ? "executable" : "not executable");
        } else {
            out.append("binary=not staged");
        }
        return out.toString();
    }

    @Override
    public synchronized String stage(byte[] binary) {
        if (binary == null || binary.length == 0) {
            return "error: empty binary";
        }
        File tmp = new File(TMP_PATH);
        File dst = new File(BIN_PATH);
        try {
            try (FileOutputStream out = new FileOutputStream(tmp, false)) {
                out.write(binary);
                out.getFD().sync();
            }
            Os.chmod(TMP_PATH, 0755);
            if (!tmp.renameTo(dst)) {
                return "error: rename " + TMP_PATH + " failed";
            }
            return "ok " + dst.length() + " bytes";
        } catch (ErrnoException | IOException e) {
            tmp.delete();
            return "error: stage failed: " + e.getMessage();
        }
    }

    @Override
    public synchronized String start(String[] args) {
        stopInternal();
        File bin = new File(BIN_PATH);
        if (!bin.isFile()) {
            return "error: bridge binary is not staged";
        }
        if (!bin.canExecute()) {
            return "error: bridge binary is not executable";
        }

        new File(PID_PATH).delete();

        List<String> command = new ArrayList<>();
        command.add("/system/bin/sh");
        command.add("-c");
        command.add("echo $$ > " + PID_PATH + "; exec " + BIN_PATH + " \"$@\"");
        command.add(DEVICE_NAME);
        if (args != null) {
            for (String arg : args) {
                if (arg != null) {
                    command.add(arg);
                }
            }
        }

        File log = new File(LOG_PATH);
        try (FileOutputStream ignored = new FileOutputStream(log, false)) {
            // Truncate the log before starting a new bridge instance.
        } catch (IOException e) {
            return "error: cannot open log: " + e.getMessage();
        }

        try {
            ProcessBuilder builder = new ProcessBuilder(command);
            builder.directory(new File("/data/local/tmp"));
            builder.redirectErrorStream(true);
            builder.redirectOutput(ProcessBuilder.Redirect.appendTo(log));
            Process started = builder.start();
            if (started.waitFor(700, TimeUnit.MILLISECONDS)) {
                int code = started.exitValue();
                return "error: bridge exited during startup (code " + code + ")\n" + tailLog(4096);
            }
            process = started;
            pid = waitForPidFile(700);
            return "started pid=" + pid;
        } catch (IOException e) {
            return "error: launch failed: " + e.getMessage();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return "error: interrupted while starting bridge";
        }
    }

    @Override
    public synchronized String stop() {
        return stopInternal();
    }

    @Override
    public synchronized boolean isRunning() {
        if (process != null) {
            if (process.isAlive()) {
                return true;
            }
            process = null;
            pid = -1;
        }
        int filePid = readPidFile();
        return isBridgePid(filePid);
    }

    @Override
    public synchronized String readLog(int maxBytes) {
        return tailLog(maxBytes);
    }

    @Override
    public void destroy() {
        stop();
        System.exit(0);
    }

    private String stopInternal() {
        boolean stopped = false;
        int targetPid = pid;
        Process target = process;
        process = null;
        pid = -1;

        if (target != null) {
            if (target.isAlive()) {
                stopped = true;
                target.destroy();
                try {
                    if (!target.waitFor(3, TimeUnit.SECONDS)) {
                        target.destroyForcibly();
                        target.waitFor(2, TimeUnit.SECONDS);
                    }
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    target.destroyForcibly();
                }
                if (targetPid > 0 && isBridgePid(targetPid)) {
                    sendSignal(targetPid, true);
                }
            }
        } else {
            int filePid = readPidFile();
            if (isBridgePid(filePid)) {
                targetPid = filePid;
                stopped = true;
                sendSignal(filePid, false);
                if (!waitForExit(filePid, 3000)) {
                    sendSignal(filePid, true);
                    waitForExit(filePid, 2000);
                }
            }
        }

        new File(PID_PATH).delete();
        return stopped ? "stopped pid=" + targetPid : "not running";
    }

    private static boolean waitForExit(int targetPid, long timeoutMs) {
        long deadline = System.currentTimeMillis() + timeoutMs;
        while (System.currentTimeMillis() < deadline) {
            if (!isBridgePid(targetPid)) {
                return true;
            }
            try {
                Thread.sleep(100);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                return false;
            }
        }
        return !isBridgePid(targetPid);
    }

    private static void sendSignal(int targetPid, boolean force) {
        if (targetPid <= 0) {
            return;
        }
        try {
            Process signal = new ProcessBuilder(
                    "/system/bin/kill", force ? "-9" : "-15", Integer.toString(targetPid))
                    .redirectErrorStream(true)
                    .redirectOutput(new File("/dev/null"))
                    .start();
            signal.waitFor(1, TimeUnit.SECONDS);
        } catch (Exception ignored) {
        }
    }

    private static boolean isBridgePid(int probePid) {
        if (probePid <= 0) {
            return false;
        }
        File proc = new File("/proc/" + probePid);
        if (!proc.isDirectory()) {
            return false;
        }
        String cmdline = readFile("/proc/" + probePid + "/cmdline");
        if (cmdline == null) {
            return true;
        }
        String readable = cmdline.replace('\0', ' ').trim();
        return !readable.isEmpty() && readable.contains(DEVICE_NAME);
    }

    private static String probeUinput() {
        try {
            FileDescriptor fd = Os.open(
                    "/dev/uinput", OsConstants.O_RDWR | OsConstants.O_CLOEXEC, 0);
            Os.close(fd);
            return "open ok";
        } catch (ErrnoException e) {
            return "open failed: " + e.getMessage();
        }
    }

    private static int readPidFile() {
        String value = readFile(PID_PATH);
        if (value == null) {
            return -1;
        }
        value = value.replace("\0", "").trim();
        if (value.isEmpty()) {
            return -1;
        }
        try {
            return Integer.parseInt(value);
        } catch (NumberFormatException e) {
            return -1;
        }
    }

    private static int waitForPidFile(long timeoutMs) {
        long deadline = System.currentTimeMillis() + timeoutMs;
        while (true) {
            int value = readPidFile();
            if (value > 0) {
                return value;
            }
            if (System.currentTimeMillis() >= deadline) {
                return -1;
            }
            try {
                Thread.sleep(25);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                return -1;
            }
        }
    }

    private static String readFile(String path) {
        File file = new File(path);
        if (!file.isFile()) {
            return null;
        }
        try (FileInputStream in = new FileInputStream(file)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buffer = new byte[4096];
            int read;
            while ((read = in.read(buffer)) != -1) {
                out.write(buffer, 0, read);
            }
            return out.toString("UTF-8");
        } catch (IOException e) {
            return null;
        }
    }

    private static String tailLog(int maxBytes) {
        File log = new File(LOG_PATH);
        if (!log.isFile()) {
            return "";
        }
        int limit = maxBytes <= 0 ? 32768 : Math.max(1024, Math.min(maxBytes, 1024 * 1024));
        long length = log.length();
        long start = Math.max(0, length - limit);
        int wanted = (int) Math.min(limit, length);
        if (wanted <= 0) {
            return "";
        }
        try (RandomAccessFile raf = new RandomAccessFile(log, "r")) {
            raf.seek(start);
            byte[] buffer = new byte[wanted];
            int read = raf.read(buffer);
            if (read <= 0) {
                return "";
            }
            return new String(buffer, 0, read, StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "";
        }
    }
}

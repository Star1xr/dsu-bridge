package com.star1xr.dsubridge;

import android.content.ComponentName;
import android.content.Context;
import android.content.ServiceConnection;
import android.content.pm.PackageManager;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

import rikka.shizuku.Shizuku;

public final class BridgeConnection {
    public static final int PERMISSION_REQUEST_CODE = 100;

    public interface Listener {
        void onStateChanged();
    }

    public interface StringCallback {
        void onResult(String result);
    }

    private interface RemoteTask {
        String run(IRemoteBridge service) throws Exception;
    }

    private static volatile BridgeConnection instance;

    private final Context appContext;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService executor = Executors.newSingleThreadExecutor();
    private final CopyOnWriteArrayList<Listener> listeners = new CopyOnWriteArrayList<>();
    private final ComponentName serviceComponent;

    private IRemoteBridge remote;
    private Shizuku.UserServiceArgs serviceArgs;
    private boolean binding;
    private String lastError = "";

    private final Shizuku.OnBinderReceivedListener binderReceivedListener = () -> {
        lastError = "";
        if (hasPermission()) {
            bindService();
        }
        notifyListeners();
    };

    private final Shizuku.OnBinderDeadListener binderDeadListener = () -> {
        synchronized (BridgeConnection.this) {
            remote = null;
            binding = false;
            lastError = "Shizuku binder died";
        }
        notifyListeners();
    };

    private final Shizuku.OnRequestPermissionResultListener permissionListener =
            (requestCode, grantResult) -> {
                if (requestCode != PERMISSION_REQUEST_CODE) {
                    return;
                }
                if (grantResult == PackageManager.PERMISSION_GRANTED) {
                    lastError = "";
                    bindService();
                } else {
                    lastError = "Shizuku permission denied";
                }
                notifyListeners();
            };

    private final ServiceConnection serviceConnection = new ServiceConnection() {
        @Override
        public void onServiceConnected(ComponentName name, IBinder binder) {
            synchronized (BridgeConnection.this) {
                remote = IRemoteBridge.Stub.asInterface(binder);
                binding = false;
                lastError = "";
            }
            notifyListeners();
        }

        @Override
        public void onServiceDisconnected(ComponentName name) {
            synchronized (BridgeConnection.this) {
                remote = null;
                binding = false;
            }
            notifyListeners();
        }

        @Override
        public void onBindingDied(ComponentName name) {
            synchronized (BridgeConnection.this) {
                remote = null;
                binding = false;
                lastError = "Shizuku user service binding died";
            }
            notifyListeners();
        }

        @Override
        public void onNullBinding(ComponentName name) {
            synchronized (BridgeConnection.this) {
                remote = null;
                binding = false;
                lastError = "Shizuku returned a null user service binding";
            }
            notifyListeners();
        }
    };

    private BridgeConnection(Context context) {
        appContext = context.getApplicationContext();
        serviceComponent = new ComponentName(
                appContext.getPackageName(), RemoteBridgeService.class.getName());

        Shizuku.addBinderReceivedListenerSticky(binderReceivedListener);
        Shizuku.addBinderDeadListener(binderDeadListener);
        Shizuku.addRequestPermissionResultListener(permissionListener);

        if (hasPermission()) {
            bindService();
        }
    }

    public static BridgeConnection get(Context context) {
        BridgeConnection current = instance;
        if (current == null) {
            synchronized (BridgeConnection.class) {
                current = instance;
                if (current == null) {
                    current = new BridgeConnection(context);
                    instance = current;
                }
            }
        }
        return current;
    }

    public void addListener(Listener listener) {
        listeners.addIfAbsent(listener);
    }

    public void removeListener(Listener listener) {
        listeners.remove(listener);
    }

    public boolean isBinderAvailable() {
        try {
            return Shizuku.pingBinder();
        } catch (Throwable t) {
            return false;
        }
    }

    public boolean hasPermission() {
        try {
            return Shizuku.pingBinder()
                    && Shizuku.checkSelfPermission() == PackageManager.PERMISSION_GRANTED;
        } catch (Throwable t) {
            return false;
        }
    }

    public synchronized boolean isServiceReady() {
        return remote != null;
    }

    public synchronized boolean isBinding() {
        return binding;
    }

    public void requestPermission() {
        if (!isBinderAvailable()) {
            lastError = "Start the Shizuku service first";
            notifyListeners();
            return;
        }
        try {
            Shizuku.requestPermission(PERMISSION_REQUEST_CODE);
        } catch (Throwable t) {
            lastError = "Permission request failed: " + t.getMessage();
            notifyListeners();
        }
    }

    public void start(Context context, String[] args, StringCallback callback) {
        final Context assetContext = context.getApplicationContext();
        execute(callback, service -> {
            service.stop();
            byte[] binary = readAsset(assetContext, "dsu_bridge");
            String staged = service.stage(binary);
            if (staged == null || !staged.startsWith("ok")) {
                return "error: staging failed: " + staged;
            }
            return service.start(args);
        });
    }

    public void stop(StringCallback callback) {
        execute(callback, IRemoteBridge::stop);
    }

    public void isRunning(StringCallback callback) {
        execute(callback, service -> service.isRunning() ? "true" : "false");
    }

    public void ping(StringCallback callback) {
        execute(callback, IRemoteBridge::ping);
    }

    public void readLog(int maxBytes, StringCallback callback) {
        execute(callback, service -> service.readLog(maxBytes));
    }

    public String describeNotReady() {
        if (!isBinderAvailable()) {
            return "Shizuku service is not running. Open Shizuku and start it first.";
        }
        if (!hasPermission()) {
            return "Shizuku permission is not granted. Tap Grant Shizuku Permission.";
        }
        synchronized (this) {
            if (binding) {
                return "Connecting to Shizuku user service...";
            }
            if (lastError != null && !lastError.isEmpty()) {
                return lastError;
            }
        }
        return "Shizuku user service is not connected.";
    }

    private void bindService() {
        synchronized (this) {
            if (binding || remote != null) {
                return;
            }
            if (!isBinderAvailable() || !hasPermission()) {
                return;
            }
            binding = true;
            try {
                if (serviceArgs == null) {
                    serviceArgs = new Shizuku.UserServiceArgs(serviceComponent)
                            .daemon(false)
                            .processNameSuffix("service")
                            .debuggable(BuildConfig.DEBUG)
                            .version(BuildConfig.VERSION_CODE);
                }
                Shizuku.bindUserService(serviceArgs, serviceConnection);
            } catch (Throwable t) {
                binding = false;
                lastError = "Shizuku bind failed: " + t.getMessage();
                notifyListeners();
            }
        }
    }

    private void execute(StringCallback callback, RemoteTask task) {
        executor.execute(() -> {
            String result;
            try {
                IRemoteBridge service = currentRemote();
                if (service == null) {
                    result = "error: " + describeNotReady();
                } else {
                    result = task.run(service);
                }
            } catch (Throwable t) {
                result = "error: " + t.getMessage();
            }
            final String finalResult = result == null ? "" : result;
            if (callback != null) {
                mainHandler.post(() -> callback.onResult(finalResult));
            }
        });
    }

    private synchronized IRemoteBridge currentRemote() {
        return remote;
    }

    private void notifyListeners() {
        mainHandler.post(() -> {
            for (Listener listener : listeners) {
                listener.onStateChanged();
            }
        });
    }

    private static byte[] readAsset(Context context, String name) throws IOException {
        try (InputStream in = context.getAssets().open(name)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buffer = new byte[8192];
            int read;
            while ((read = in.read(buffer)) != -1) {
                out.write(buffer, 0, read);
            }
            return out.toByteArray();
        }
    }
}

package com.star1xr.dsubridge;

import android.Manifest;
import android.app.Activity;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.util.TypedValue;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;

public final class MainActivity extends Activity {
    private static final int NOTIFICATION_PERMISSION_CODE = 101;
    private static final int LOG_LIMIT_BYTES = 24000;
    private static final long REFRESH_INTERVAL_MS = 1000;

    private BridgeConnection connection;
    private SharedPreferences prefs;

    private TextView statusView;
    private EditText ipInput;
    private EditText portInput;
    private CheckBox motionCheck;
    private CheckBox dumpCheck;
    private Button startButton;
    private Button stopButton;
    private ScrollView logScroll;
    private TextView logView;

    private final Handler handler = new Handler(Looper.getMainLooper());
    private boolean active;
    private boolean running;
    private boolean busy;

    private final BridgeConnection.Listener stateListener = this::updateStatus;

    private final Runnable refreshRunnable = new Runnable() {
        @Override
        public void run() {
            if (!active) {
                return;
            }
            refresh();
            handler.postDelayed(this, REFRESH_INTERVAL_MS);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        connection = BridgeConnection.get(this);
        prefs = getSharedPreferences("bridge", MODE_PRIVATE);
        setContentView(buildUi());
        loadPrefs();
        requestNotificationPermission();
        updateStatus();
    }

    @Override
    protected void onStart() {
        super.onStart();
        active = true;
        connection.addListener(stateListener);
        updateStatus();
        handler.removeCallbacks(refreshRunnable);
        handler.post(refreshRunnable);
    }

    @Override
    protected void onStop() {
        active = false;
        handler.removeCallbacks(refreshRunnable);
        connection.removeListener(stateListener);
        super.onStop();
    }

    private View buildUi() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int pad = dp(12);
        root.setPadding(pad, pad, pad, pad);

        statusView = new TextView(this);
        statusView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        statusView.setPadding(0, 0, 0, dp(8));
        root.addView(statusView, matchWrap());

        Button grantButton = new Button(this);
        grantButton.setText("Grant Shizuku Permission");
        grantButton.setOnClickListener(view -> onGrantClicked());
        root.addView(grantButton, matchWrap());

        LinearLayout buttonRow = new LinearLayout(this);
        buttonRow.setOrientation(LinearLayout.HORIZONTAL);
        startButton = new Button(this);
        startButton.setText("Start Bridge");
        startButton.setOnClickListener(view -> onStartClicked());
        stopButton = new Button(this);
        stopButton.setText("Stop Bridge");
        stopButton.setOnClickListener(view -> onStopClicked());
        buttonRow.addView(startButton, weighted(1f));
        buttonRow.addView(stopButton, weighted(1f));
        root.addView(buttonRow, matchWrap());

        LinearLayout netRow = new LinearLayout(this);
        netRow.setOrientation(LinearLayout.HORIZONTAL);
        ipInput = new EditText(this);
        ipInput.setHint("iPhone IP (optional)");
        ipInput.setSingleLine(true);
        ipInput.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        portInput = new EditText(this);
        portInput.setHint("26760");
        portInput.setSingleLine(true);
        portInput.setInputType(InputType.TYPE_CLASS_NUMBER);
        netRow.addView(ipInput, weighted(1f));
        netRow.addView(portInput, new LinearLayout.LayoutParams(
                dp(90), ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(netRow, matchWrap());

        LinearLayout optionRow = new LinearLayout(this);
        optionRow.setOrientation(LinearLayout.HORIZONTAL);
        motionCheck = new CheckBox(this);
        motionCheck.setText("Motion sensor");
        motionCheck.setChecked(true);
        dumpCheck = new CheckBox(this);
        dumpCheck.setText("Packet dump");
        optionRow.addView(motionCheck);
        optionRow.addView(dumpCheck);
        root.addView(optionRow, matchWrap());

        logScroll = new ScrollView(this);
        logScroll.setPadding(dp(8), dp(8), dp(8), dp(8));
        logScroll.setBackgroundColor(0xFFF0F0F0);
        logView = new TextView(this);
        logView.setTypeface(Typeface.MONOSPACE);
        logView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        logView.setTextColor(0xFF111111);
        logView.setText("No log yet.");
        logScroll.addView(logView, new ScrollView.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams logParams = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f);
        logParams.topMargin = dp(8);
        root.addView(logScroll, logParams);

        return root;
    }

    private void loadPrefs() {
        ipInput.setText(prefs.getString("ip", ""));
        portInput.setText(prefs.getString("port", "26760"));
        motionCheck.setChecked(prefs.getBoolean("motion", true));
        dumpCheck.setChecked(prefs.getBoolean("dump", false));
    }

    private void savePrefs() {
        prefs.edit()
                .putString("ip", ipInput.getText().toString().trim())
                .putString("port", portInput.getText().toString().trim())
                .putBoolean("motion", motionCheck.isChecked())
                .putBoolean("dump", dumpCheck.isChecked())
                .apply();
    }

    private void requestNotificationPermission() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                        != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(
                    new String[]{Manifest.permission.POST_NOTIFICATIONS},
                    NOTIFICATION_PERMISSION_CODE);
        }
    }

    private void onGrantClicked() {
        if (!connection.isBinderAvailable()) {
            statusView.setText("Shizuku service is not running. Open Shizuku and start it first.");
            return;
        }
        if (connection.hasPermission()) {
            statusView.setText("Shizuku permission is already granted.");
            return;
        }
        connection.requestPermission();
        statusView.setText("Waiting for Shizuku permission...");
    }

    private void onStartClicked() {
        String ip = ipInput.getText().toString().trim();
        String portText = portInput.getText().toString().trim();
        int port;
        try {
            port = Integer.parseInt(portText.isEmpty() ? "26760" : portText);
        } catch (NumberFormatException e) {
            port = -1;
        }
        if (port < 1 || port > 65535) {
            statusView.setText("Port must be a number from 1 to 65535.");
            return;
        }
        if (!ip.isEmpty() && !isValidIpv4(ip)) {
            statusView.setText("iPhone IP must look like 192.168.1.101, or be left blank.");
            return;
        }

        List<String> args = new ArrayList<>();
        args.add("--listen-port");
        args.add(Integer.toString(port));
        if (!ip.isEmpty()) {
            args.add("--target");
            args.add(ip);
            args.add("--target-port");
            args.add(Integer.toString(port));
        }
        if (!motionCheck.isChecked()) {
            args.add("--no-motion");
        }
        if (dumpCheck.isChecked()) {
            args.add("--dump");
        }

        savePrefs();
        busy = true;
        updateStatus();
        statusView.setText("Starting bridge...");
        connection.start(this, args.toArray(new String[0]), result -> {
            busy = false;
            if (result.startsWith("error:")) {
                running = false;
                statusView.setText(result);
                return;
            }
            running = true;
            BridgeService.start(this);
            updateStatus();
            refresh();
        });
    }

    private void onStopClicked() {
        busy = true;
        updateStatus();
        connection.stop(result -> {
            busy = false;
            running = false;
            BridgeService.stop(this);
            if (result.startsWith("error:")) {
                statusView.setText(result);
            } else {
                updateStatus();
            }
            refresh();
        });
    }

    private void refresh() {
        if (!connection.isServiceReady()) {
            running = false;
        }
        updateStatus();
        if (!connection.isServiceReady()) {
            return;
        }
        connection.isRunning(result -> {
            if (result.startsWith("error:")) {
                return;
            }
            running = "true".equals(result.trim());
            updateStatus();
        });
        connection.readLog(LOG_LIMIT_BYTES, result -> {
            if (result.startsWith("error:")) {
                return;
            }
            showLog(result);
        });
    }

    private void showLog(String text) {
        if (logView == null || text.equals(logView.getText().toString())) {
            return;
        }
        boolean nearBottom = isLogNearBottom();
        logView.setText(text);
        if (nearBottom) {
            logScroll.post(() -> logScroll.fullScroll(View.FOCUS_DOWN));
        }
    }

    private boolean isLogNearBottom() {
        if (logScroll == null || logView == null) {
            return true;
        }
        int maxScroll = logView.getHeight() - logScroll.getHeight();
        if (maxScroll <= 0) {
            return true;
        }
        return logScroll.getScrollY() >= maxScroll - dp(48);
    }

    private void updateStatus() {
        if (statusView == null || connection == null) {
            return;
        }
        boolean binder = connection.isBinderAvailable();
        boolean permission = binder && connection.hasPermission();
        boolean ready = connection.isServiceReady();

        String text;
        if (!binder) {
            text = "Shizuku service is not running. Open Shizuku and start it first.";
        } else if (!permission) {
            text = "Shizuku permission is not granted. Tap \"Grant Shizuku Permission\".";
        } else if (busy) {
            text = "Working...";
        } else if (!ready) {
            text = connection.describeNotReady();
        } else if (running) {
            text = motionCheck != null && motionCheck.isChecked()
                    ? "Running. Virtual gamepad + motion sensor active."
                    : "Running. Virtual gamepad active.";
        } else {
            text = "Ready. Tap \"Start Bridge\".";
        }
        statusView.setText(text);
        if (startButton != null) {
            startButton.setEnabled(!busy);
        }
        if (stopButton != null) {
            stopButton.setEnabled(!busy && ready);
        }
    }

    private static boolean isValidIpv4(String value) {
        String[] parts = value.split("\\.", -1);
        if (parts.length != 4) {
            return false;
        }
        for (String part : parts) {
            if (part.isEmpty() || part.length() > 3) {
                return false;
            }
            int octet;
            try {
                octet = Integer.parseInt(part);
            } catch (NumberFormatException e) {
                return false;
            }
            if (octet < 0 || octet > 255) {
                return false;
            }
        }
        return true;
    }

    private int dp(int value) {
        return Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, value, getResources().getDisplayMetrics()));
    }

    private static LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
    }

    private LinearLayout.LayoutParams weighted(float weight) {
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, weight);
        params.setMargins(dp(2), 0, dp(2), 0);
        return params;
    }
}

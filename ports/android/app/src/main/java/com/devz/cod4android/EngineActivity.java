package com.devz.cod4android;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.hardware.input.InputManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.view.Choreographer;
import android.view.Display;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.inputmethod.InputMethodManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.lang.ref.WeakReference;
import java.util.Locale;

/**
 * The game activity: the Android counterpart of KISEngineViewController
 * (ports/ios/app/engine_app.mm). It checks for the player's game files, loads
 * the selected engine library, prepares the CoD4x patch for multiplayer, then
 * starts the engine on its surface and feeds it touch, gamepad and keyboard input
 * every display frame.
 */
public final class EngineActivity extends Activity implements SurfaceHolder.Callback, Choreographer.FrameCallback,
        InputManager.InputDeviceListener {
    private static final int REQUEST_IMPORT = 1;

    // Kisak::controller::Button bits.
    private static final int SOUTH = 0, EAST = 1, WEST = 2, NORTH = 3, L1 = 4, R1 = 5, L2 = 6, R2 = 7, L3 = 8, R3 = 9,
            MENU = 10, OPTIONS = 11, UP = 12, DOWN = 13, LEFT = 14, RIGHT = 15;

    // Process-wide engine state: the engine thread outlives activity instances.
    private static boolean libraryLoaded;
    private static boolean engineStarted;
    private static String loadedMode;
    private static WeakReference<EngineActivity> currentActivity = new WeakReference<>(null);

    private File dataDir;
    private EngineSurfaceView surfaceView;
    private TouchOverlayView overlay;
    private LinearLayout statusPanel;
    private TextView statusText;
    private Button importButton;
    private final Handler ui = new Handler(Looper.getMainLooper());

    private boolean surfaceReady;
    private int surfaceWidth, surfaceHeight;
    private boolean patchReady, preparingPatch, importing;
    private boolean resumed;
    private float renderScale = -1.0f; // <0: chosen from the device profile
    private String commandLine = "";
    private boolean showAllServers;
    private String textureQuality = "";
    private DeviceProfile profile;
    private boolean fixedSizeRequested;
    private int renderWidth, renderHeight;
    private int cutoutLeft, cutoutTop, cutoutRight, cutoutBottom;

    // Gamepad
    private InputManager inputManager;
    private int padDeviceId = -1;
    private final float[] padAxes = new float[6];
    private int padKeyButtons, padHatButtons;

    // Keyboard sync (iOS polls every 0.2 s)
    private boolean engineEditing, keyboardShown;
    private long lastKeyboardSync;

    static EngineActivity current() {
        return currentActivity.get();
    }

    // ------------------------------------------------------------------ lifecycle

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        currentActivity = new WeakReference<>(this);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON | WindowManager.LayoutParams.FLAG_FULLSCREEN);
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams attributes = getWindow().getAttributes();
            attributes.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(attributes);
        }
        requestHighestRefreshRate();

        File external = getExternalFilesDir(null);
        dataDir = external != null ? external : getFilesDir();
        dataDir.mkdirs();
        readSettings();

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        surfaceView = new EngineSurfaceView(this);
        surfaceView.getHolder().addCallback(this);
        surfaceView.setKeyboardToggle(this::toggleKeyboard);
        root.addView(surfaceView, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        overlay = new TouchOverlayView(this);
        root.addView(overlay, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        statusPanel = new LinearLayout(this);
        statusPanel.setOrientation(LinearLayout.VERTICAL);
        statusPanel.setGravity(Gravity.CENTER);
        statusPanel.setBackgroundColor(Color.BLACK);
        int padding = (int) (32 * getResources().getDisplayMetrics().density);
        statusPanel.setPadding(padding, padding, padding, padding);
        statusText = new TextView(this);
        statusText.setTextColor(Color.WHITE);
        statusText.setTextSize(15);
        statusText.setGravity(Gravity.CENTER);
        statusPanel.addView(statusText);
        importButton = new Button(this);
        importButton.setText("Import game folder…");
        importButton.setOnClickListener(v -> chooseImportFolder());
        importButton.setVisibility(View.GONE);
        LinearLayout.LayoutParams buttonLayout = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        buttonLayout.topMargin = padding / 2;
        statusPanel.addView(importButton, buttonLayout);
        root.addView(statusPanel, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        root.setOnApplyWindowInsetsListener((view, insets) -> {
            applyCutout(insets);
            return insets;
        });
        setContentView(root);
        hideSystemBars();

        inputManager = (InputManager) getSystemService(Context.INPUT_SERVICE);
        inputManager.registerInputDeviceListener(this, ui);
        refreshGamepad();

        prepare();
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
        hideSystemBars();
        if (engineStarted)
            NativeBridge.nativeSetActive(true);
        Videos.pauseAll(false);
        Choreographer.getInstance().postFrameCallback(this);
    }

    @Override
    protected void onPause() {
        resumed = false;
        Choreographer.getInstance().removeFrameCallback(this);
        if (engineStarted)
            NativeBridge.nativeSetActive(false);
        Videos.pauseAll(true);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        inputManager.unregisterInputDeviceListener(this);
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus)
            hideSystemBars();
    }

    // ------------------------------------------------------------------ startup

    private void readSettings() {
        // Optional android_settings.txt next to the game files:
        //   render_scale=0.75     render below native resolution for more speed (0.25-1.0;
        //                         default: native, or 720p on older and budget GPUs)
        //   texture_quality=high  keep full-precision textures on GPUs without DXT support
        //   show_all_servers=1    list every CoD4x server, not only verified compatible ones
        //   commandline=+set ...  engine startup commands
        File file = new File(dataDir, "android_settings.txt");
        if (!file.isFile())
            return;
        try (BufferedReader reader = new BufferedReader(new FileReader(file))) {
            String line;
            while ((line = reader.readLine()) != null) {
                int equals = line.indexOf('=');
                if (equals < 0 || line.trim().startsWith("#"))
                    continue;
                String key = line.substring(0, equals).trim().toLowerCase(Locale.ROOT);
                String value = line.substring(equals + 1).trim();
                if (key.equals("render_scale")) {
                    try {
                        renderScale = Math.max(0.25f, Math.min(1.0f, Float.parseFloat(value)));
                    } catch (NumberFormatException ignored) {
                    }
                } else if (key.equals("commandline")) {
                    commandLine = value;
                } else if (key.equals("show_all_servers")) {
                    showAllServers = value.equals("1") || value.equalsIgnoreCase("true");
                } else if (key.equals("texture_quality")) {
                    textureQuality = value.toLowerCase(Locale.ROOT);
                }
            }
        } catch (Exception ignored) {
        }
    }

    private void showStatus(String message, boolean offerImport) {
        statusPanel.setVisibility(View.VISIBLE);
        statusText.setText(message);
        importButton.setVisibility(offerImport ? View.VISIBLE : View.GONE);
    }

    private void prepare() {
        if (engineStarted) {
            statusPanel.setVisibility(View.GONE);
            return;
        }
        if (!GameData.present(dataDir)) {
            showStatus("Game files not found.\n\nCopy localization.txt, main and zone from your own Call of Duty 4 (PC, 2007) "
                    + "installation into\n\n" + dataDir.getAbsolutePath() + "\n\n(over USB: Android/data/" + getPackageName()
                    + "/files), or import them from a folder on this device.", true);
            return;
        }
        if (!loadEngine())
            return;
        if (NativeBridge.nativeIsMultiplayer() && !patchReady) {
            if (preparingPatch)
                return;
            preparingPatch = true;
            showStatus("Preparing CoD4x multiplayer…", false);
            new Thread(() -> {
                String error = ClientPatch.prepare(dataDir);
                ui.post(() -> {
                    preparingPatch = false;
                    if (error != null) {
                        showStatus(error + "\n\nCheck your connection and reopen the app to retry.", false);
                        return;
                    }
                    patchReady = true;
                    startIfReady();
                });
            }, "COD4 patch").start();
            return;
        }
        patchReady = true;
        startIfReady();
    }

    private boolean loadEngine() {
        if (libraryLoaded)
            return true;
        profile = DeviceProfile.probe(this);
        System.err.println("COD4Android: GPU \"" + profile.renderer + "\" (" + (profile.fastGpu ? "native resolution" : "720p default")
                + ", DXT " + (profile.s3tc ? "hardware" : "decoded") + "), " + profile.totalMemoryBytes / (1024 * 1024) + " MB RAM");
        String mode = GameData.engineMode(dataDir);
        String[] order = "sp".equals(mode) ? new String[] {"sp", "mp"} : new String[] {"mp", "sp"};
        for (String candidate : order) {
            try {
                System.loadLibrary("kisakcod_" + candidate);
                libraryLoaded = true;
                loadedMode = candidate;
                break;
            } catch (UnsatisfiedLinkError e) {
                // Fall back to the other engine rather than leaving a dead icon.
                System.err.println("COD4Android: cannot load kisakcod_" + candidate + ": " + e.getMessage());
            }
        }
        if (!libraryLoaded) {
            showStatus("The game engine could not be loaded on this device.", false);
            return false;
        }
        overlay.attachEngine();
        return true;
    }

    private void chooseRenderSize() {
        float scale = renderScale;
        if (scale <= 0) {
            int shortSide = Math.min(surfaceWidth, surfaceHeight);
            int cap = profile != null ? profile.defaultRenderShortSide() : Integer.MAX_VALUE;
            scale = shortSide > cap ? (float) cap / shortSide : 1.0f;
        }
        renderWidth = Math.max(2, Math.round(surfaceWidth * scale) & ~1);
        renderHeight = Math.max(2, Math.round(surfaceHeight * scale) & ~1);
    }

    private String engineCommandLine() {
        StringBuilder line = new StringBuilder();
        if (profile != null && profile.lowMemory() && !profile.s3tc) {
            // Under ~4.5 GB, decoded textures do not fit comfortably at full detail.
            line.append("+set r_picmip_manual 1 +set r_picmip 1 +set r_picmip_bump 1 +set r_picmip_spec 1 ");
        }
        if (showAllServers)
            line.append("+set cl_hideSteamServers 0 ");
        line.append(commandLine); // the player's own settings win
        return line.toString().trim();
    }

    private void startIfReady() {
        if (engineStarted || !libraryLoaded || !patchReady || !surfaceReady || surfaceWidth <= 0 || surfaceHeight <= 0)
            return;
        chooseRenderSize();
        SurfaceHolder holder = surfaceView.getHolder();
        if ((renderWidth != surfaceWidth || renderHeight != surfaceHeight) && !fixedSizeRequested) {
            // Render below native resolution: shrink the window buffers too, so the
            // display hardware scales the image up instead of a full-screen GL pass.
            fixedSizeRequested = true;
            holder.setFixedSize(renderWidth, renderHeight);
            return; // continues in surfaceChanged with the new buffer size
        }
        engineStarted = true;
        if (textureQuality.equals("high"))
            NativeBridge.nativeSetEnv("KISAK_TEXTURE_QUALITY", "high");
        float scale = (float) renderWidth / surfaceWidth;
        // Symmetric margins protect the HUD in both landscape orientations (as on iOS).
        float safeHorizontal = Math.max(cutoutLeft, cutoutRight) * scale;
        float safeVertical = Math.max(cutoutTop, cutoutBottom) * scale;
        Surface surface = surfaceView.getHolder().getSurface();
        NativeBridge.nativeStart(dataDir.getAbsolutePath(), getCacheDir().getAbsolutePath(), engineCommandLine(), surface,
                renderWidth, renderHeight, safeHorizontal, safeVertical);
        NativeBridge.nativeSetActive(resumed);
        statusPanel.setVisibility(View.GONE);
        surfaceView.requestFocus();
    }

    // ------------------------------------------------------------------ surface

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        if (Build.VERSION.SDK_INT >= 30) {
            float rate = getDisplay() != null ? getDisplay().getMode().getRefreshRate() : 60f;
            holder.getSurface().setFrameRate(rate, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
        }
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        surfaceReady = true;
        if (!engineStarted) {
            if (!fixedSizeRequested) {
                // Native size of the view; render size is derived from it.
                surfaceWidth = width;
                surfaceHeight = height;
            }
            startIfReady();
        } else {
            NativeBridge.nativeSetSurface(holder.getSurface());
        }
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        surfaceReady = false;
        if (engineStarted)
            NativeBridge.nativeSetSurface(null); // returns once the GL thread let go of it
    }

    // ------------------------------------------------------------------ per frame

    @Override
    public void doFrame(long frameTimeNanos) {
        if (!resumed)
            return;
        Choreographer.getInstance().postFrameCallback(this);
        if (!engineStarted)
            return;
        int buttons = padKeyButtons | padHatButtons;
        if (padAxes[4] > 0.5f)
            buttons |= 1 << L2;
        if (padAxes[5] > 0.5f)
            buttons |= 1 << R2;
        NativeBridge.nativePublish(padDeviceId >= 0, padAxes, buttons);
        overlay.refresh();
        long now = frameTimeNanos / 1000000L;
        if (now - lastKeyboardSync >= 200) {
            lastKeyboardSync = now;
            syncKeyboard();
        }
    }

    private void syncKeyboard() {
        boolean editing = NativeBridge.nativeTextInputActive();
        if (editing != engineEditing) {
            engineEditing = editing;
            // Follow the game: show the keyboard when a field starts editing, hide it after.
            setKeyboardVisible(editing);
        }
    }

    private void toggleKeyboard() {
        setKeyboardVisible(!keyboardShown);
    }

    private void setKeyboardVisible(boolean visible) {
        InputMethodManager input = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
        keyboardShown = visible;
        if (visible) {
            surfaceView.requestFocus();
            input.showSoftInput(surfaceView, InputMethodManager.SHOW_IMPLICIT);
        } else {
            input.hideSoftInputFromWindow(surfaceView.getWindowToken(), 0);
            hideSystemBars();
        }
    }

    // ------------------------------------------------------------------ gamepad

    private static boolean isGamepad(InputDevice device) {
        if (device == null || device.isVirtual())
            return false;
        int sources = device.getSources();
        return (sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    private void refreshGamepad() {
        int selected = -1;
        // Keep the active controller when a second one connects.
        if (padDeviceId >= 0 && isGamepad(InputDevice.getDevice(padDeviceId)))
            selected = padDeviceId;
        if (selected < 0)
            for (int id : InputDevice.getDeviceIds())
                if (isGamepad(InputDevice.getDevice(id))) {
                    selected = id;
                    break;
                }
        if (selected != padDeviceId) {
            padDeviceId = selected;
            padKeyButtons = padHatButtons = 0;
            java.util.Arrays.fill(padAxes, 0f);
            if (libraryLoaded)
                NativeBridge.nativeOverlayCancelAll();
            InputDevice device = selected >= 0 ? InputDevice.getDevice(selected) : null;
            System.err.println("GameController: " + (device != null ? device.getName() : "none connected"));
        }
    }

    @Override
    public void onInputDeviceAdded(int deviceId) { refreshGamepad(); }

    @Override
    public void onInputDeviceRemoved(int deviceId) { refreshGamepad(); }

    @Override
    public void onInputDeviceChanged(int deviceId) { refreshGamepad(); }

    private static int buttonFor(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_BUTTON_A: return SOUTH;
            case KeyEvent.KEYCODE_BUTTON_B: return EAST;
            case KeyEvent.KEYCODE_BUTTON_X: return WEST;
            case KeyEvent.KEYCODE_BUTTON_Y: return NORTH;
            case KeyEvent.KEYCODE_BUTTON_L1: return L1;
            case KeyEvent.KEYCODE_BUTTON_R1: return R1;
            case KeyEvent.KEYCODE_BUTTON_L2: return L2;
            case KeyEvent.KEYCODE_BUTTON_R2: return R2;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return L3;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return R3;
            case KeyEvent.KEYCODE_BUTTON_START:
            case KeyEvent.KEYCODE_MENU: return MENU;
            case KeyEvent.KEYCODE_BUTTON_SELECT:
            case KeyEvent.KEYCODE_BACK: return OPTIONS;
            case KeyEvent.KEYCODE_DPAD_UP: return UP;
            case KeyEvent.KEYCODE_DPAD_DOWN: return DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT: return LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return RIGHT;
            default: return -1;
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        InputDevice device = event.getDevice();
        if (engineStarted && isGamepad(device)) {
            int button = buttonFor(event.getKeyCode());
            if (button >= 0) {
                if (padDeviceId != event.getDeviceId()) {
                    padDeviceId = event.getDeviceId();
                    NativeBridge.nativeOverlayCancelAll();
                }
                if (event.getAction() == KeyEvent.ACTION_DOWN)
                    padKeyButtons |= 1 << button;
                else if (event.getAction() == KeyEvent.ACTION_UP)
                    padKeyButtons &= ~(1 << button);
                return true;
            }
        }
        // Hardware keyboards type into the game's text fields, as on iOS.
        if (engineStarted && !isGamepad(device) && event.getAction() == KeyEvent.ACTION_DOWN && NativeBridge.nativeTextInputActive()) {
            int keyCode = event.getKeyCode();
            if (keyCode == KeyEvent.KEYCODE_DEL) {
                NativeBridge.nativeTextBackspace();
                return true;
            }
            if (keyCode == KeyEvent.KEYCODE_ENTER || keyCode == KeyEvent.KEYCODE_NUMPAD_ENTER) {
                NativeBridge.nativeTextReturn();
                return true;
            }
            int unicode = event.getUnicodeChar(event.getMetaState());
            if (unicode >= 32 && unicode < 127) {
                NativeBridge.nativeTextInput(String.valueOf((char) unicode));
                return true;
            }
        }
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK) {
            // The back button/gesture opens and closes the game's pause menu.
            if (event.getAction() == KeyEvent.ACTION_UP && engineStarted)
                NativeBridge.nativeEscape();
            return engineStarted || super.dispatchKeyEvent(event);
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (engineStarted && (event.getSource() & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
                && event.getAction() == MotionEvent.ACTION_MOVE) {
            InputDevice device = event.getDevice();
            if (padDeviceId != event.getDeviceId()) {
                padDeviceId = event.getDeviceId();
                NativeBridge.nativeOverlayCancelAll();
            }
            boolean hasZ = device != null && device.getMotionRange(MotionEvent.AXIS_Z, event.getSource()) != null;
            padAxes[0] = event.getAxisValue(MotionEvent.AXIS_X);
            padAxes[1] = -event.getAxisValue(MotionEvent.AXIS_Y);
            padAxes[2] = event.getAxisValue(hasZ ? MotionEvent.AXIS_Z : MotionEvent.AXIS_RX);
            padAxes[3] = -event.getAxisValue(hasZ ? MotionEvent.AXIS_RZ : MotionEvent.AXIS_RY);
            padAxes[4] = Math.max(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE));
            padAxes[5] = Math.max(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS));
            float hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X), hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y);
            padHatButtons = (hatY < -0.5f ? 1 << UP : 0) | (hatY > 0.5f ? 1 << DOWN : 0) | (hatX < -0.5f ? 1 << LEFT : 0)
                    | (hatX > 0.5f ? 1 << RIGHT : 0);
            return true;
        }
        return super.dispatchGenericMotionEvent(event);
    }

    // ------------------------------------------------------------------ engine switching

    void promptEngineRestart(String mode) {
        String name = "sp".equals(mode) ? "Singleplayer" : "Multiplayer";
        new AlertDialog.Builder(this)
                .setTitle("Switching to " + name)
                .setMessage("The game restarts to load the " + name.toLowerCase(Locale.ROOT) + " engine.")
                .setPositiveButton("Restart now", (dialog, which) -> {
                    Intent intent = new Intent(this, RestartActivity.class);
                    intent.putExtra(RestartActivity.EXTRA_PID, Process.myPid());
                    startActivity(intent);
                })
                .setNegativeButton("Later", null)
                .show();
    }

    // ------------------------------------------------------------------ import

    private void chooseImportFolder() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        startActivityForResult(intent, REQUEST_IMPORT);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_IMPORT || resultCode != RESULT_OK || data == null || data.getData() == null || importing)
            return;
        Uri tree = data.getData();
        importing = true;
        showStatus("Importing game files…", false);
        new Thread(() -> {
            String error = GameData.importFrom(getContentResolver(), tree, dataDir, (copied, total, name) -> ui.post(() ->
                    statusText.setText(String.format(Locale.ROOT, "Importing game files…\n\n%s\n%.1f of %.1f GB", name,
                            copied / 1e9, total / 1e9))));
            ui.post(() -> {
                importing = false;
                if (error != null)
                    showStatus(error, true);
                else
                    prepare();
            });
        }, "COD4 import").start();
    }

    // ------------------------------------------------------------------ display

    private void applyCutout(WindowInsets insets) {
        int left = 0, top = 0, right = 0, bottom = 0;
        if (Build.VERSION.SDK_INT >= 28) {
            DisplayCutout cutout = insets.getDisplayCutout();
            if (cutout != null) {
                left = cutout.getSafeInsetLeft();
                top = cutout.getSafeInsetTop();
                right = cutout.getSafeInsetRight();
                bottom = cutout.getSafeInsetBottom();
            }
        }
        cutoutLeft = left;
        cutoutTop = top;
        cutoutRight = right;
        cutoutBottom = bottom;
        overlay.setInsets(left, top, right, bottom);
    }

    private void hideSystemBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
    }

    /** Requests the panel's fastest mode at the current resolution (like ProMotion on iOS). */
    @SuppressWarnings("deprecation")
    private void requestHighestRefreshRate() {
        Display display = getWindowManager().getDefaultDisplay();
        if (display == null)
            return;
        Display.Mode current = display.getMode();
        Display.Mode best = current;
        for (Display.Mode mode : display.getSupportedModes()) {
            if (mode.getPhysicalWidth() == current.getPhysicalWidth() && mode.getPhysicalHeight() == current.getPhysicalHeight()
                    && mode.getRefreshRate() > best.getRefreshRate())
                best = mode;
        }
        WindowManager.LayoutParams attributes = getWindow().getAttributes();
        attributes.preferredDisplayModeId = best.getModeId();
        getWindow().setAttributes(attributes);
    }
}

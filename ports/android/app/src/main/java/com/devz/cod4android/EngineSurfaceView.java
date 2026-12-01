package com.devz.cod4android;

import android.content.Context;
import android.text.InputType;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceView;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;

/**
 * The surface the engine presents into. Like KISEngineView on iOS, one finger
 * drives the menu cursor (touch down/up are the left mouse button), and the view
 * takes soft-keyboard text for the game's text fields.
 */
final class EngineSurfaceView extends SurfaceView {
    interface KeyboardToggle {
        void toggleKeyboard();
    }

    private int trackedPointer = -1;
    private KeyboardToggle keyboardToggle;
    private long twoFingerDownTime;
    private boolean twoFingerCandidate;

    EngineSurfaceView(Context context) {
        super(context);
        setFocusable(true);
        setFocusableInTouchMode(true);
    }

    void setKeyboardToggle(KeyboardToggle toggle) {
        keyboardToggle = toggle;
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        final int action = event.getActionMasked();
        // Two-finger tap toggles the keyboard while in menus (as on iOS).
        if (action == MotionEvent.ACTION_POINTER_DOWN && event.getPointerCount() == 2 && NativeBridge.nativeTouchContext() == 0) {
            twoFingerCandidate = true;
            twoFingerDownTime = event.getEventTime();
        } else if (action == MotionEvent.ACTION_UP && twoFingerCandidate) {
            twoFingerCandidate = false;
            if (event.getEventTime() - twoFingerDownTime < 400 && keyboardToggle != null)
                keyboardToggle.toggleKeyboard();
        } else if (action == MotionEvent.ACTION_CANCEL) {
            twoFingerCandidate = false;
        }

        switch (action) {
            case MotionEvent.ACTION_DOWN:
                trackedPointer = event.getPointerId(0);
                forward(0, event, 0);
                return true;
            case MotionEvent.ACTION_MOVE: {
                int index = event.findPointerIndex(trackedPointer);
                if (index >= 0)
                    forward(1, event, index);
                return true;
            }
            case MotionEvent.ACTION_POINTER_UP: {
                int index = event.getActionIndex();
                if (event.getPointerId(index) == trackedPointer) {
                    forward(2, event, index);
                    trackedPointer = -1;
                }
                return true;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL: {
                int index = event.findPointerIndex(trackedPointer);
                if (index >= 0)
                    forward(2, event, index);
                trackedPointer = -1;
                return true;
            }
            default:
                return true;
        }
    }

    private void forward(int phase, MotionEvent event, int index) {
        NativeBridge.nativeTouch(phase, event.getX(index), event.getY(index), getWidth(), getHeight());
    }

    @Override
    public boolean onCheckIsTextEditor() {
        return true;
    }

    @Override
    public InputConnection onCreateInputConnection(EditorInfo info) {
        info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS | InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD;
        info.imeOptions = EditorInfo.IME_ACTION_DONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_FULLSCREEN;
        return new BaseInputConnection(this, false) {
            @Override
            public boolean commitText(CharSequence text, int newCursorPosition) {
                String value = text.toString();
                for (int i = 0; i < value.length(); ++i) {
                    char c = value.charAt(i);
                    if (c == '\n')
                        NativeBridge.nativeTextReturn();
                    else
                        NativeBridge.nativeTextInput(String.valueOf(c));
                }
                return true;
            }

            @Override
            public boolean deleteSurroundingText(int beforeLength, int afterLength) {
                for (int i = 0; i < Math.max(beforeLength, 1); ++i)
                    NativeBridge.nativeTextBackspace();
                return true;
            }

            @Override
            public boolean performEditorAction(int actionCode) {
                NativeBridge.nativeTextReturn();
                return true;
            }

            @Override
            public boolean sendKeyEvent(KeyEvent event) {
                if (event.getAction() == KeyEvent.ACTION_DOWN) {
                    if (event.getKeyCode() == KeyEvent.KEYCODE_DEL) {
                        NativeBridge.nativeTextBackspace();
                        return true;
                    }
                    if (event.getKeyCode() == KeyEvent.KEYCODE_ENTER) {
                        NativeBridge.nativeTextReturn();
                        return true;
                    }
                    int unicode = event.getUnicodeChar();
                    if (unicode >= 32 && unicode < 127) {
                        NativeBridge.nativeTextInput(String.valueOf((char) unicode));
                        return true;
                    }
                }
                return super.sendKeyEvent(event);
            }
        };
    }
}

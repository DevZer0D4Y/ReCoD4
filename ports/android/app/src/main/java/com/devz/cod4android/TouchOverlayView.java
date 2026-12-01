package com.devz.cod4android;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Typeface;
import android.view.MotionEvent;
import android.view.View;

import java.util.Arrays;

/**
 * On-screen controls: the "FPS Compact" layout shared with iOS
 * (ports/ios/input/TouchControls.h, kept in native code), drawn here with the
 * same look as ports/ios/app/touch_controls.mm. Touches that hit no control
 * belong to the engine's menu cursor, as with UIKit hit-testing on iOS.
 */
final class TouchOverlayView extends View {
    private static final int HEADER = 4, STRIDE = 5;

    private final float density;
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint chevron = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private String[] labels = new String[0];
    private float[] state = new float[0];
    private float[] previous = new float[0];
    private boolean ready;
    private int enginePointer = -1; // a finger that hit no control while others were held

    // Safe-area insets (display cutout) in pixels.
    private int insetLeft, insetTop, insetRight, insetBottom;

    TouchOverlayView(Context context) {
        super(context);
        density = context.getResources().getDisplayMetrics().density;
        stroke.setStyle(Paint.Style.STROKE);
        stroke.setStrokeWidth(1.5f * density);
        fill.setStyle(Paint.Style.FILL);
        text.setColor(0xEBFFFFFF);
        text.setTextAlign(Paint.Align.CENTER);
        text.setTypeface(Typeface.create(Typeface.DEFAULT, Typeface.BOLD));
        chevron.setStyle(Paint.Style.STROKE);
        chevron.setStrokeCap(Paint.Cap.ROUND);
        chevron.setStrokeJoin(Paint.Join.ROUND);
        chevron.setColor(0xD9FFFFFF);
    }

    /** Called once the engine library is loaded. */
    void attachEngine() {
        int count = NativeBridge.nativeOverlayCount();
        labels = new String[count];
        for (int i = 0; i < count; ++i)
            labels[i] = NativeBridge.nativeOverlayLabel(i);
        state = new float[HEADER + count * STRIDE];
        previous = new float[state.length];
        ready = true;
        updateBounds();
    }

    void setInsets(int left, int top, int right, int bottom) {
        insetLeft = left;
        insetTop = top;
        insetRight = right;
        insetBottom = bottom;
        updateBounds();
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        updateBounds();
    }

    private void updateBounds() {
        if (!ready || getWidth() == 0)
            return;
        float margin = 4 * density;
        float x = insetLeft + margin, y = insetTop + margin;
        NativeBridge.nativeOverlayBounds(x, y, getWidth() - insetRight - margin - x, getHeight() - insetBottom - margin - y);
    }

    /** Per display frame: redraw only when the overlay changed. */
    void refresh() {
        if (!ready)
            return;
        NativeBridge.nativeOverlayState(state);
        if (!Arrays.equals(state, previous)) {
            System.arraycopy(state, 0, previous, 0, state.length);
            invalidate();
        }
    }

    @Override
    protected void onDraw(Canvas canvas) {
        if (!ready || state[0] == 0f)
            return;
        for (int i = 0; i < labels.length; ++i) {
            int base = HEADER + i * STRIDE;
            if (state[base + 4] == 0f)
                continue;
            float x = state[base], y = state[base + 1], size = state[base + 2];
            boolean pressed = state[base + 3] != 0f;
            boolean stick = i == 0;
            float cx = x + size / 2, cy = y + size / 2, radius = size / 2;
            fill.setColor(argb(pressed ? .23f : stick ? .10f : .08f));
            stroke.setColor(argb(pressed ? .78f : stick ? .38f : .32f));
            canvas.drawCircle(cx, cy, radius, fill);
            canvas.drawCircle(cx, cy, radius - stroke.getStrokeWidth() / 2, stroke);
            if (stick)
                drawChevrons(canvas, cx, cy, size);
            String label = labels[i];
            if (!label.isEmpty()) {
                float textSize = 12 * density;
                text.setTextSize(textSize);
                float available = size - 10 * density;
                float width = text.measureText(label);
                if (width > available && width > 0)
                    text.setTextSize(Math.max(textSize * .6f, textSize * available / width));
                Paint.FontMetrics metrics = text.getFontMetrics();
                canvas.drawText(label, cx, cy - (metrics.ascent + metrics.descent) / 2, text);
            }
        }
        // Move-stick knob.
        float size = state[HEADER + 2];
        float cx = state[HEADER] + size / 2 + state[2], cy = state[HEADER + 1] + size / 2 + state[3];
        float knob = size * .30f / 2;
        fill.setColor(argb(.18f));
        stroke.setColor(argb(.72f));
        canvas.drawCircle(cx, cy, knob, fill);
        canvas.drawCircle(cx, cy, knob - stroke.getStrokeWidth() / 2, stroke);
    }

    private void drawChevrons(Canvas canvas, float cx, float cy, float size) {
        float r = size * .41f, arm = Math.max(size * .15f, 18 * density) * .28f;
        chevron.setStrokeWidth(Math.max(2f * density, size * .02f));
        float[][] centers = {{cx, cy - r}, {cx, cy + r}, {cx - r, cy}, {cx + r, cy}};
        float[][] directions = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        for (int n = 0; n < 4; ++n) {
            float px = centers[n][0], py = centers[n][1], dx = directions[n][0], dy = directions[n][1];
            path.reset();
            path.moveTo(px - dy * arm - dx * arm * .5f, py - dx * arm - dy * arm * .5f);
            path.lineTo(px + dx * arm * .5f, py + dy * arm * .5f);
            path.lineTo(px + dy * arm - dx * arm * .5f, py + dx * arm - dy * arm * .5f);
            canvas.drawPath(path, chevron);
        }
    }

    private static int argb(float alpha) {
        return ((int) (alpha * 255) << 24) | 0xFFFFFF;
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        if (!ready)
            return false;
        final int action = event.getActionMasked();
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                int index = event.getActionIndex();
                float x = event.getX(index), y = event.getY(index);
                int id = event.getPointerId(index);
                if (NativeBridge.nativeOverlayHit(x, y) == -2) {
                    // Not a control: on a fresh gesture let the engine view take it.
                    if (action == MotionEvent.ACTION_DOWN)
                        return false;
                    if (enginePointer < 0) {
                        enginePointer = id;
                        NativeBridge.nativeTouch(0, x, y, getWidth(), getHeight());
                    }
                    return true;
                }
                NativeBridge.nativeOverlayDown(id, x, y);
                return true;
            }
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < event.getPointerCount(); ++i) {
                    int id = event.getPointerId(i);
                    if (id == enginePointer)
                        NativeBridge.nativeTouch(1, event.getX(i), event.getY(i), getWidth(), getHeight());
                    else
                        NativeBridge.nativeOverlayMove(id, event.getX(i), event.getY(i));
                }
                return true;
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_UP: {
                int index = event.getActionIndex();
                int id = event.getPointerId(index);
                if (id == enginePointer) {
                    NativeBridge.nativeTouch(2, event.getX(index), event.getY(index), getWidth(), getHeight());
                    enginePointer = -1;
                } else {
                    NativeBridge.nativeOverlayUp(id, false);
                }
                return true;
            }
            case MotionEvent.ACTION_CANCEL:
                for (int i = 0; i < event.getPointerCount(); ++i) {
                    int id = event.getPointerId(i);
                    if (id == enginePointer)
                        NativeBridge.nativeTouch(2, event.getX(i), event.getY(i), getWidth(), getHeight());
                    else
                        NativeBridge.nativeOverlayUp(id, true);
                }
                enginePointer = -1;
                return true;
            default:
                return true;
        }
    }
}

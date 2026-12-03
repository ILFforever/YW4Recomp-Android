package dev.yw4recomp.game;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.util.SparseArray;
import android.view.MotionEvent;
import android.view.View;
import org.libsdl.app.SDLActivity;

/* On-screen touch controls, laid over the game (the native half, touch_pad.c, makes them a Switch Pro Controller).
 *
 * Layout, as most mobile games: a stick on the left that appears where the thumb lands; A B X Y bottom right in the
 * Switch's places (A right, B bottom, X top, Y left); L/ZL and R/ZR in the top corners; along the top middle: our
 * overlay (the menu button), -, a button that hides or shows the controls, +, and the performance HUD (FPS). Dragging in the empty area right of centre moves the camera
 * (right stick). A touch that starts anywhere else, and a short tap in the camera area, go on to the game as an
 * ordinary touch, so menus still work by tapping.
 *
 * Sizes are in units of the screen's short side / 1440 (the layout was drawn on a 3200x1440 screen). */
public class TouchPad extends View {
    // SDL_GamepadButton and SDL_GamepadAxis values
    static final int B_SOUTH = 0, B_EAST = 1, B_WEST = 2, B_NORTH = 3, B_BACK = 4, B_START = 6, B_LSHOULDER = 9,
                     B_RSHOULDER = 10, B_MISC1 = 15;  // MISC1: Capture on a Switch Pro pad, which opens our overlay
    static final int A_LEFTX = 0, A_LEFTY = 1, A_RIGHTX = 2, A_RIGHTY = 3, A_LTRIGGER = 4, A_RTRIGGER = 5;

    static native void nativeButton(int button, boolean down);
    static native void nativeAxis(int axis, float value);
    static native void nativeHud();  // F3: the performance HUD

    /* a control: a circle (pill = false) or a rounded bar; what it presses: a button, or a trigger axis (-1 = the hide
     * button, -2 = the performance HUD) */
    static final class Control {
        final String label;
        final boolean pill;
        final int button, trigger;
        float x, y, w, h;  // centre and size, set in layout()
        boolean down;
        Control(String label, boolean pill, int button, int trigger) {
            this.label = label; this.pill = pill; this.button = button; this.trigger = trigger;
        }
        boolean hit(float px, float py, float slop) {
            if (pill) return Math.abs(px - x) <= w / 2 + slop && Math.abs(py - y) <= h / 2 + slop;
            float r = w / 2 + slop;
            return (px - x) * (px - x) + (py - y) * (py - y) <= r * r;
        }
    }

    final Control a = new Control("A", false, B_EAST, -1), b = new Control("B", false, B_SOUTH, -1),
                  x = new Control("X", false, B_NORTH, -1), y = new Control("Y", false, B_WEST, -1),
                  l = new Control("L", true, B_LSHOULDER, -1), zl = new Control("ZL", true, -1, A_LTRIGGER),
                  r = new Control("R", true, B_RSHOULDER, -1), zr = new Control("ZR", true, -1, A_RTRIGGER),
                  minus = new Control("−", false, B_BACK, -1), plus = new Control("+", false, B_START, -1),
                  hide = new Control("◐", false, -1, -1),
                  menu = new Control("☰", false, B_MISC1, -1), fps = new Control("FPS", false, -1, -2);
    final Control[] controls = {a, b, x, y, l, zl, r, zr, minus, plus, hide, menu, fps};

    static final int PASS = 0, STICK = 1, CAMERA = 2, BUTTON = 3;
    static final class Finger {
        int role;
        Control control;
        float sx, sy;      // where it went down
        long t0;
        boolean moved;     // camera: became a drag
    }
    final SparseArray<Finger> fingers = new SparseArray<>();

    boolean shown = true;
    float u = 1;                       // one layout unit in pixels
    float stickR, knobR, stickX, stickY, knobX, knobY;
    boolean stickActive;
    final RectF camera = new RectF();
    final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), edge = new Paint(Paint.ANTI_ALIAS_FLAG),
                pressed = new Paint(Paint.ANTI_ALIAS_FLAG), text = new Paint(Paint.ANTI_ALIAS_FLAG);

    public TouchPad(Context c) {
        super(c);
        fill.setColor(0x78141420);
        pressed.setColor(0xB0FFFFFF);
        edge.setColor(0xBEFFFFFF);
        edge.setStyle(Paint.Style.STROKE);
        text.setColor(0xDCFFFFFF);
        text.setTextAlign(Paint.Align.CENTER);
        text.setFakeBoldText(true);
    }

    void place(Control c, float cx, float cy, float w, float h) { c.x = cx; c.y = cy; c.w = w; c.h = h; }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        u = Math.min(w, h) / 1440f;
        edge.setStrokeWidth(6 * u);
        float fr = 190 * u, s = 175 * u, cx = w - 400 * u, cy = h - 400 * u;
        place(x, cx, cy - s, fr, fr);
        place(a, cx + s, cy, fr, fr);
        place(b, cx, cy + s, fr, fr);
        place(y, cx - s, cy, fr, fr);
        place(zl, 300 * u, 115 * u, 300 * u, 110 * u);
        place(l, 300 * u, 255 * u, 300 * u, 110 * u);
        place(zr, w - 300 * u, 115 * u, 300 * u, 110 * u);
        place(r, w - 300 * u, 255 * u, 300 * u, 110 * u);
        place(minus, w / 2f - 170 * u, 110 * u, 120 * u, 120 * u);
        place(plus, w / 2f + 170 * u, 110 * u, 120 * u, 120 * u);
        place(hide, w / 2f, 110 * u, 100 * u, 100 * u);
        place(menu, w / 2f - 340 * u, 110 * u, 120 * u, 120 * u);  // our overlay
        place(fps, w / 2f + 340 * u, 110 * u, 120 * u, 120 * u);   // the performance HUD
        stickR = 230 * u;
        knobR = 95 * u;
        stickX = knobX = 380 * u;
        stickY = knobY = h - 380 * u;
        camera.set(w / 2f + 80 * u, 380 * u, w - 760 * u, h - 140 * u);
    }

    @Override
    protected void onDraw(Canvas c) {
        if (!shown) {  // only the button that brings them back
            drawControl(c, hide);
            return;
        }
        c.drawCircle(stickX, stickY, stickR, fill);
        c.drawCircle(stickX, stickY, stickR, edge);
        c.drawCircle(knobX, knobY, knobR, stickActive ? pressed : fill);
        c.drawCircle(knobX, knobY, knobR, edge);
        for (Control k : controls) drawControl(c, k);
    }

    void drawControl(Canvas c, Control k) {
        Paint p = k.down ? pressed : fill;
        if (k.pill) {
            RectF rf = new RectF(k.x - k.w / 2, k.y - k.h / 2, k.x + k.w / 2, k.y + k.h / 2);
            c.drawRoundRect(rf, k.h / 2, k.h / 2, p);
            c.drawRoundRect(rf, k.h / 2, k.h / 2, edge);
        } else {
            c.drawCircle(k.x, k.y, k.w / 2, p);
            c.drawCircle(k.x, k.y, k.w / 2, edge);
        }
        text.setTextSize((k.pill ? 46 : 64) * u * (k.w < 130 * u ? 0.75f : 1));
        Paint.FontMetrics fm = text.getFontMetrics();
        c.drawText(k.label, k.x, k.y - (fm.ascent + fm.descent) / 2, text);
    }

    void press(Control k, boolean down) {
        k.down = down;
        if (k.button >= 0) nativeButton(k.button, down);
        else if (k.trigger >= 0) nativeAxis(k.trigger, down ? 1 : 0);
        else if (k.trigger == -2) { if (down) nativeHud(); }
        else if (down) {  // the hide button
            shown = !shown;
            if (!shown) releaseAll();
        }
    }

    void releaseAll() {
        for (Control k : controls) if (k.down && k != hide) press(k, false);
        nativeAxis(A_LEFTX, 0); nativeAxis(A_LEFTY, 0); nativeAxis(A_RIGHTX, 0); nativeAxis(A_RIGHTY, 0);
        stickActive = false;
        knobX = stickX; knobY = stickY;
    }

    /* a touch the controls don't take: on to the game as SDL's own surface would send it */
    void forward(MotionEvent e, int action, int id, float px, float py) {
        SDLActivity.onNativeTouch(e.getDeviceId(), id, action, px / Math.max(1, getWidth() - 1),
                                  py / Math.max(1, getHeight() - 1), 1.0f);
    }

    void stickTo(float px, float py) {
        float dx = px - stickX, dy = py - stickY, d = (float) Math.sqrt(dx * dx + dy * dy);
        if (d > stickR) { dx = dx * stickR / d; dy = dy * stickR / d; }
        knobX = stickX + dx; knobY = stickY + dy;
        nativeAxis(A_LEFTX, dx / stickR);
        nativeAxis(A_LEFTY, dy / stickR);
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        int act = e.getActionMasked();
        switch (act) {
        case MotionEvent.ACTION_DOWN:
        case MotionEvent.ACTION_POINTER_DOWN: {
            int i = e.getActionIndex(), id = e.getPointerId(i);
            float px = e.getX(i), py = e.getY(i);
            Finger f = new Finger();
            f.sx = px; f.sy = py; f.t0 = e.getEventTime();
            Control hit = null;
            if (shown) {
                for (Control k : controls) if (k.hit(px, py, 20 * u)) { hit = k; break; }
            } else if (hide.hit(px, py, 20 * u)) {
                hit = hide;
            }
            if (hit != null) {
                f.role = BUTTON; f.control = hit;
                press(hit, true);
            } else if (shown && px < getWidth() * 0.4f && py > getHeight() * 0.35f && !stickActive) {
                f.role = STICK;
                stickX = px; stickY = py; knobX = px; knobY = py;  // the stick appears under the thumb
                stickActive = true;
            } else if (shown && camera.contains(px, py)) {
                f.role = CAMERA;
            } else {
                f.role = PASS;
                forward(e, act, id, px, py);
            }
            fingers.put(id, f);
            invalidate();
            return true;
        }
        case MotionEvent.ACTION_MOVE:
            for (int i = 0; i < e.getPointerCount(); i++) {
                int id = e.getPointerId(i);
                Finger f = fingers.get(id);
                if (f == null) continue;
                float px = e.getX(i), py = e.getY(i);
                if (f.role == STICK) {
                    stickTo(px, py);
                } else if (f.role == CAMERA) {
                    float dx = px - f.sx, dy = py - f.sy;
                    if (!f.moved && dx * dx + dy * dy > 30 * u * 30 * u) f.moved = true;
                    if (f.moved) {
                        float range = 200 * u;
                        nativeAxis(A_RIGHTX, Math.max(-1, Math.min(1, dx / range)));
                        nativeAxis(A_RIGHTY, Math.max(-1, Math.min(1, dy / range)));
                    }
                } else if (f.role == PASS) {
                    forward(e, MotionEvent.ACTION_MOVE, id, px, py);
                }
            }
            invalidate();
            return true;
        case MotionEvent.ACTION_UP:
        case MotionEvent.ACTION_POINTER_UP:
        case MotionEvent.ACTION_CANCEL: {
            int i = e.getActionIndex(), id = e.getPointerId(i);
            Finger f = fingers.get(id);
            fingers.remove(id);
            if (f != null) {
                float px = e.getX(i), py = e.getY(i);
                if (f.role == BUTTON) {
                    if (f.control != hide) press(f.control, false);
                    else hide.down = false;
                } else if (f.role == STICK) {
                    stickActive = false;
                    knobX = stickX; knobY = stickY;
                    nativeAxis(A_LEFTX, 0); nativeAxis(A_LEFTY, 0);
                } else if (f.role == CAMERA) {
                    if (f.moved) {
                        nativeAxis(A_RIGHTX, 0); nativeAxis(A_RIGHTY, 0);
                    } else if (e.getEventTime() - f.t0 < 300) {  // a tap: on to the game
                        forward(e, MotionEvent.ACTION_DOWN, id, f.sx, f.sy);
                        forward(e, MotionEvent.ACTION_UP, id, f.sx, f.sy);
                    }
                } else {
                    forward(e, act == MotionEvent.ACTION_CANCEL ? MotionEvent.ACTION_UP : act, id, px, py);
                }
            }
            invalidate();
            return true;
        }
        }
        return true;
    }
}

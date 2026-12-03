/* On-screen touch controls, native half (the drawing and touch handling are TouchPad.java).
 *
 * The controls are an SDL virtual gamepad, so the runtime sees an ordinary controller and needs no change. It says it
 * is a Switch Pro Controller (Nintendo's USB ids): SDL then reports SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO, and the
 * runtime treats its face buttons by place as on a Switch (bindings.c: A = east, B = south, X = north, Y = west) and
 * shows Nintendo button icons. Java sends buttons and axes in SDL's gamepad order (SDL_GamepadButton,
 * SDL_GamepadAxis). The gamepad is attached at the first touch, once the runtime has started SDL's gamepad support. */
#include <jni.h>
#include <stdio.h>

#include <SDL3/SDL.h>

static SDL_Joystick *pad;

static SDL_Joystick *touch_pad(void) {
    if (pad) return pad;
    if (!SDL_WasInit(SDL_INIT_JOYSTICK)) return NULL;  /* the runtime hasn't started SDL's gamepads yet */
    SDL_VirtualJoystickDesc d;
    SDL_INIT_INTERFACE(&d);
    d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    d.vendor_id = 0x057e;   /* Nintendo */
    d.product_id = 0x2009;  /* Switch Pro Controller */
    d.naxes = SDL_GAMEPAD_AXIS_COUNT;
    d.nbuttons = SDL_GAMEPAD_BUTTON_MISC1 + 1;  /* the standard buttons + MISC1 (Capture: our overlay), SDL order */
    d.name = "YW4 touch controls";
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
    if (!id) {
        fprintf(stderr, "yw4-android: touch controls: no virtual gamepad: %s\n", SDL_GetError());
        return NULL;
    }
    pad = SDL_OpenJoystick(id);
    fprintf(stderr, "yw4-android: touch controls: virtual gamepad %u %s\n", (unsigned)id, pad ? "ready" : SDL_GetError());
    return pad;
}

JNIEXPORT void JNICALL Java_dev_yw4recomp_game_TouchPad_nativeButton(JNIEnv *env, jclass cls, jint button, jboolean down) {
    (void)env, (void)cls;
    SDL_Joystick *j = touch_pad();
    if (j) SDL_SetJoystickVirtualButton(j, button, down);
}

/* value -1..1 (sticks: +x right, +y down, as SDL), 0..1 (triggers) */
JNIEXPORT void JNICALL Java_dev_yw4recomp_game_TouchPad_nativeAxis(JNIEnv *env, jclass cls, jint axis, jfloat value) {
    (void)env, (void)cls;
    SDL_Joystick *j = touch_pad();
    if (!j) return;
    if (value > 1) value = 1;
    if (value < -1) value = -1;
    SDL_SetJoystickVirtualAxis(j, axis, (Sint16)(value * 32767.0f));
}

/* F3 pressed and let go, as on a keyboard: the performance HUD (window.c: off, compact, detailed) */
JNIEXPORT void JNICALL Java_dev_yw4recomp_game_TouchPad_nativeHud(JNIEnv *env, jclass cls) {
    (void)env, (void)cls;
    if (!SDL_WasInit(SDL_INIT_VIDEO)) return;
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = SDLK_F3;
    e.key.scancode = SDL_SCANCODE_F3;
    e.key.down = true;
    SDL_PushEvent(&e);
    e.type = SDL_EVENT_KEY_UP;
    e.key.down = false;
    SDL_PushEvent(&e);
}

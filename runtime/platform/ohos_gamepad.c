#ifdef __OHOS__

#include "ohos_gamepad.h"

#include <GameControllerKit/game_controller_type.h>
#include <GameControllerKit/game_device.h>
#include <GameControllerKit/game_device_event.h>
#include <GameControllerKit/game_pad.h>
#include <GameControllerKit/game_pad_event.h>
#include <SDL3/SDL.h>
#include <hilog/log.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OHOS_MAX_PADS 4
#define OHOS_LOG_RING 32
#define OHOS_PAD_BUTTONS 15
#define OHOS_PAD_AXES 6

typedef struct {
    bool used;
    char device_id[128];
    char name[128];
    int32_t vendor;
    int32_t product;
    int32_t version;
    bool online;
    bool want_attach;
    bool want_detach;
    SDL_JoystickID vjoy_id;
    SDL_Joystick *vjoy;
    bool buttons[OHOS_PAD_BUTTONS];
    bool dpad_btn[4];   // 0:up, 1:down, 2:left, 3:right
    bool dpad_axis[4];  // 0:up, 1:down, 2:left, 3:right
    bool trig_btn[2];   // 0:LT, 1:RT
    Sint16 trig_axis[2];
    Sint16 axes[OHOS_PAD_AXES];
    bool dirty;
} OhosPadSlot;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static OhosPadSlot g_slots[OHOS_MAX_PADS];
static bool g_inited = false;
static ohos_gamepad_log_fn g_logger = NULL;
#ifdef OHOS_GAMEPAD_VERBOSE_LOG
static bool g_verbose = true;
#else
static bool g_verbose = false;
#endif

static char g_log_ring[OHOS_LOG_RING][224];
static int g_log_head = 0;
static int g_log_count = 0;

static void log_emit_unlocked(const char *msg) {
    if (g_logger) {
        g_logger(msg);
    } else {
        OH_LOG_Print(LOG_APP, LOG_INFO, 0x0001, "MHGU_PAD", "%{public}s", msg);
    }
}

// Queue messages from IPC callbacks so custom loggers (e.g. runtime log.txt) only run on SDL_main.
static void log_queue_locked(const char *fmt, ...) {
    char buf[224];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = '\0';

    int idx = (g_log_head + g_log_count) % OHOS_LOG_RING;
    if (g_log_count == OHOS_LOG_RING) {
        g_log_head = (g_log_head + 1) % OHOS_LOG_RING;
    } else {
        g_log_count++;
    }
    memcpy(g_log_ring[idx], buf, sizeof(buf));
}

static void log_flush(void) {
    char batch[OHOS_LOG_RING][224];
    int n = 0;
    pthread_mutex_lock(&g_mu);
    while (g_log_count > 0 && n < OHOS_LOG_RING) {
        memcpy(batch[n++], g_log_ring[g_log_head], sizeof(batch[0]));
        g_log_head = (g_log_head + 1) % OHOS_LOG_RING;
        g_log_count--;
    }
    pthread_mutex_unlock(&g_mu);

    for (int i = 0; i < n; i++) {
        log_emit_unlocked(batch[i]);
    }
}

static Sint16 norm_to_s16(double v) {
    if (v >= 1.0) return 32767;
    if (v <= -1.0) return -32768;
    double scaled = v * 32767.0;
    if (scaled > 32767.0) return 32767;
    if (scaled < -32768.0) return -32768;
    return (Sint16)lrint(scaled);
}

static Sint16 trig_to_s16(double v) {
    if (v <= 0.0) return 0;
    if (v >= 1.0) return 32767;
    return (Sint16)lrint(v * 32767.0);
}

static OhosPadSlot *find_or_alloc_slot_locked(const char *device_id, bool create_if_missing) {
    if (!device_id || !device_id[0]) return NULL;
    for (int i = 0; i < OHOS_MAX_PADS; i++) {
        if (g_slots[i].used && strcmp(g_slots[i].device_id, device_id) == 0) {
            return &g_slots[i];
        }
    }
    if (!create_if_missing) return NULL;
    for (int i = 0; i < OHOS_MAX_PADS; i++) {
        if (!g_slots[i].used) {
            OhosPadSlot *s = &g_slots[i];
            SDL_JoystickID old_id = s->vjoy_id;
            SDL_Joystick *old_joy = s->vjoy;
            memset(s, 0, sizeof(*s));
            s->used = true;
            s->vjoy_id = old_id;
            s->vjoy = old_joy;
            snprintf(s->device_id, sizeof(s->device_id), "%s", device_id);
            snprintf(s->name, sizeof(s->name), "HarmonyOS Gamepad");
            s->online = true;
            s->want_attach = (s->vjoy_id == 0);
            return s;
        }
    }
    return NULL;
}

static void handle_device_info_locked(const GameDevice_DeviceInfo *info, bool is_online, const char *source) {
    if (!info) return;
    GameDevice_DeviceType dtype = UNKNOWN;
    OH_GameDevice_DeviceInfo_GetDeviceType(info, &dtype);

    char *dev_id = NULL;
    char *name = NULL;
    int32_t vendor = 0, product = 0, version = 0;
    OH_GameDevice_DeviceInfo_GetDeviceId(info, &dev_id);
    OH_GameDevice_DeviceInfo_GetName(info, &name);
    OH_GameDevice_DeviceInfo_GetProduct(info, &product);
    OH_GameDevice_DeviceInfo_GetVendor(info, &vendor);
    OH_GameDevice_DeviceInfo_GetVersion(info, &version);

    log_queue_locked("[ohos-pad] %s type=%d id=%s name=%s vid=0x%04x pid=0x%04x ver=%d %s",
                     source, (int)dtype, dev_id ? dev_id : "?", name ? name : "?",
                     vendor & 0xffff, product & 0xffff, version, is_online ? "ONLINE" : "OFFLINE");

    if (dtype == GAME_PAD && dev_id && dev_id[0]) {
        OhosPadSlot *s = find_or_alloc_slot_locked(dev_id, is_online);
        if (s) {
            if (is_online) {
                if (name && name[0]) snprintf(s->name, sizeof(s->name), "%s", name);
                s->vendor = vendor;
                s->product = product;
                s->version = version;
                s->online = true;
                s->want_detach = false;
                if (s->vjoy_id == 0) s->want_attach = true;
            } else {
                s->online = false;
                s->want_attach = false;
                s->want_detach = true;
            }
        }
    }

    if (dev_id) free(dev_id);
    if (name) free(name);
}

static void on_device_monitor(const struct GameDevice_DeviceEvent *event) {
    if (!event) return;
    GameDevice_StatusChangedType changed = OFFLINE;
    GameDevice_DeviceInfo *info = NULL;
    if (OH_GameDevice_DeviceEvent_GetChangedType(event, &changed) != GAME_CONTROLLER_SUCCESS) return;
    if (OH_GameDevice_DeviceEvent_GetDeviceInfo(event, &info) != GAME_CONTROLLER_SUCCESS || !info) return;

    pthread_mutex_lock(&g_mu);
    handle_device_info_locked(info, changed == ONLINE, "monitor");
    pthread_mutex_unlock(&g_mu);

    OH_GameDevice_DestroyDeviceInfo(&info);
}

static void update_dpad_buttons_locked(OhosPadSlot *s) {
    s->buttons[SDL_GAMEPAD_BUTTON_DPAD_UP] = s->dpad_btn[0] || s->dpad_axis[0];
    s->buttons[SDL_GAMEPAD_BUTTON_DPAD_DOWN] = s->dpad_btn[1] || s->dpad_axis[1];
    s->buttons[SDL_GAMEPAD_BUTTON_DPAD_LEFT] = s->dpad_btn[2] || s->dpad_axis[2];
    s->buttons[SDL_GAMEPAD_BUTTON_DPAD_RIGHT] = s->dpad_btn[3] || s->dpad_axis[3];
}

static void handle_button_event(const struct GamePad_ButtonEvent *event, int sdl_btn, int dpad_idx, int trig_idx,
                                const char *label, bool always_log) {
    if (!event) return;
    char *dev_id = NULL;
    GamePad_Button_ActionType action = UP;
    int32_t code = 0;
    char *code_name = NULL;

    if (OH_GamePad_ButtonEvent_GetDeviceId(event, &dev_id) != GAME_CONTROLLER_SUCCESS) return;
    if (OH_GamePad_ButtonEvent_GetButtonAction(event, &action) != GAME_CONTROLLER_SUCCESS) {
        if (dev_id) free(dev_id);
        return;
    }
    OH_GamePad_ButtonEvent_GetButtonCode(event, &code);
    OH_GamePad_ButtonEvent_GetButtonCodeName(event, &code_name);

    bool down = (action == DOWN);

    pthread_mutex_lock(&g_mu);
    OhosPadSlot *s = find_or_alloc_slot_locked(dev_id, true);
    if (s) {
        if (sdl_btn >= 0 && sdl_btn < OHOS_PAD_BUTTONS) {
            s->buttons[sdl_btn] = down;
            s->dirty = true;
        }
        if (dpad_idx >= 0 && dpad_idx < 4) {
            s->dpad_btn[dpad_idx] = down;
            update_dpad_buttons_locked(s);
            s->dirty = true;
        }
        if (trig_idx >= 0 && trig_idx < 2) {
            s->trig_btn[trig_idx] = down;
            int axis = (trig_idx == 0) ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
            s->axes[axis] = (s->trig_axis[trig_idx] > 0) ? s->trig_axis[trig_idx] : (down ? 32767 : 0);
            s->dirty = true;
        }
        if (g_verbose || always_log) {
            log_queue_locked("[ohos-pad] btn %s %s code=%d (%s) id=%s",
                             label, down ? "DOWN" : "UP", code, code_name ? code_name : "?",
                             dev_id ? dev_id : "?");
        }
    }
    pthread_mutex_unlock(&g_mu);

    if (dev_id) free(dev_id);
    if (code_name) free(code_name);
}

#define DEF_BTN_CB(fn_name, sdl_btn, dpad_idx, trig_idx, label, always_log) \
    static void fn_name(const struct GamePad_ButtonEvent *event) {           \
        handle_button_event(event, sdl_btn, dpad_idx, trig_idx, label, always_log); \
    }

DEF_BTN_CB(cb_btn_a, SDL_GAMEPAD_BUTTON_SOUTH, -1, -1, "A", false)
DEF_BTN_CB(cb_btn_b, SDL_GAMEPAD_BUTTON_EAST, -1, -1, "B", false)
DEF_BTN_CB(cb_btn_x, SDL_GAMEPAD_BUTTON_WEST, -1, -1, "X", false)
DEF_BTN_CB(cb_btn_y, SDL_GAMEPAD_BUTTON_NORTH, -1, -1, "Y", false)
DEF_BTN_CB(cb_btn_c, SDL_GAMEPAD_BUTTON_BACK, -1, -1, "C", true)
DEF_BTN_CB(cb_btn_l1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, -1, -1, "L1", false)
DEF_BTN_CB(cb_btn_r1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, -1, -1, "R1", false)
DEF_BTN_CB(cb_btn_l2, -1, -1, 0, "L2", false)
DEF_BTN_CB(cb_btn_r2, -1, -1, 1, "R2", false)
DEF_BTN_CB(cb_btn_menu, SDL_GAMEPAD_BUTTON_START, -1, -1, "Menu", true)
// HarmonyOS Game Controller Kit reports Xbox View/Select (code=2311) via ButtonHome, which maps to BACK / BTN_MINUS.
DEF_BTN_CB(cb_btn_home, SDL_GAMEPAD_BUTTON_BACK, -1, -1, "Home/Select", true)
DEF_BTN_CB(cb_btn_l3, SDL_GAMEPAD_BUTTON_LEFT_STICK, -1, -1, "L3", false)
DEF_BTN_CB(cb_btn_r3, SDL_GAMEPAD_BUTTON_RIGHT_STICK, -1, -1, "R3", false)
DEF_BTN_CB(cb_btn_dpad_up, -1, 0, -1, "DpadUp", false)
DEF_BTN_CB(cb_btn_dpad_down, -1, 1, -1, "DpadDown", false)
DEF_BTN_CB(cb_btn_dpad_left, -1, 2, -1, "DpadLeft", false)
DEF_BTN_CB(cb_btn_dpad_right, -1, 3, -1, "DpadRight", false)
DEF_BTN_CB(cb_btn_nonstd, SDL_GAMEPAD_BUTTON_BACK, -1, -1, "Nonstandard", true)

static void cb_axis_event(const struct GamePad_AxisEvent *event) {
    if (!event) return;
    char *dev_id = NULL;
    GamePad_AxisSourceType src = DPAD;
    if (OH_GamePad_AxisEvent_GetDeviceId(event, &dev_id) != GAME_CONTROLLER_SUCCESS) return;
    if (OH_GamePad_AxisEvent_GetAxisSourceType(event, &src) != GAME_CONTROLLER_SUCCESS) {
        if (dev_id) free(dev_id);
        return;
    }

    double v1 = 0.0, v2 = 0.0;
    switch (src) {
    case LEFT_THUMBSTICK:
        OH_GamePad_AxisEvent_GetXAxisValue(event, &v1);
        OH_GamePad_AxisEvent_GetYAxisValue(event, &v2);
        break;
    case RIGHT_THUMBSTICK:
        OH_GamePad_AxisEvent_GetZAxisValue(event, &v1);
        OH_GamePad_AxisEvent_GetRZAxisValue(event, &v2);
        break;
    case DPAD:
        OH_GamePad_AxisEvent_GetHatXAxisValue(event, &v1);
        OH_GamePad_AxisEvent_GetHatYAxisValue(event, &v2);
        break;
    case LEFT_TRIGGER:
        OH_GamePad_AxisEvent_GetBrakeAxisValue(event, &v1);
        break;
    case RIGHT_TRIGGER:
        OH_GamePad_AxisEvent_GetGasAxisValue(event, &v1);
        break;
    default:
        break;
    }

    pthread_mutex_lock(&g_mu);
    OhosPadSlot *s = find_or_alloc_slot_locked(dev_id, true);
    if (s) {
        switch (src) {
        case LEFT_THUMBSTICK:
            s->axes[SDL_GAMEPAD_AXIS_LEFTX] = norm_to_s16(v1);
            s->axes[SDL_GAMEPAD_AXIS_LEFTY] = norm_to_s16(v2);
            s->dirty = true;
            break;
        case RIGHT_THUMBSTICK:
            s->axes[SDL_GAMEPAD_AXIS_RIGHTX] = norm_to_s16(v1);
            s->axes[SDL_GAMEPAD_AXIS_RIGHTY] = norm_to_s16(v2);
            s->dirty = true;
            break;
        case DPAD:
            s->dpad_axis[2] = (v1 < -0.5);  // left
            s->dpad_axis[3] = (v1 > 0.5);   // right
            s->dpad_axis[0] = (v2 < -0.5);  // up
            s->dpad_axis[1] = (v2 > 0.5);   // down
            update_dpad_buttons_locked(s);
            s->dirty = true;
            break;
        case LEFT_TRIGGER:
            s->trig_axis[0] = trig_to_s16(v1);
            s->axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] =
                (s->trig_axis[0] > 0) ? s->trig_axis[0] : (s->trig_btn[0] ? 32767 : 0);
            s->dirty = true;
            break;
        case RIGHT_TRIGGER:
            s->trig_axis[1] = trig_to_s16(v1);
            s->axes[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] =
                (s->trig_axis[1] > 0) ? s->trig_axis[1] : (s->trig_btn[1] ? 32767 : 0);
            s->dirty = true;
            break;
        default:
            break;
        }
        if (g_verbose) {
            static uint64_t last_axis_log[5];
            uint64_t now = SDL_GetTicks();
            int idx = (int)src;
            if (idx >= 0 && idx < 5 && (now - last_axis_log[idx] >= 120 || fabs(v1) > 0.5 || fabs(v2) > 0.5)) {
                last_axis_log[idx] = now;
                log_queue_locked("[ohos-pad] axis src=%d v1=%.3f v2=%.3f id=%s",
                                 idx, v1, v2, dev_id ? dev_id : "?");
            }
        }
    }
    pthread_mutex_unlock(&g_mu);

    if (dev_id) free(dev_id);
}

void ohos_gamepad_set_logger(ohos_gamepad_log_fn fn) {
    pthread_mutex_lock(&g_mu);
    g_logger = fn;
    pthread_mutex_unlock(&g_mu);
}

void ohos_gamepad_set_verbose(bool verbose) {
    pthread_mutex_lock(&g_mu);
    g_verbose = verbose;
    pthread_mutex_unlock(&g_mu);
}

void ohos_gamepad_init(void) {
    pthread_mutex_lock(&g_mu);
    if (g_inited) {
        pthread_mutex_unlock(&g_mu);
        return;
    }
    memset(g_slots, 0, sizeof(g_slots));
    g_inited = true;

    GameDevice_AllDeviceInfos *all_infos = NULL;
    GameController_ErrorCode rc = OH_GameDevice_GetAllDeviceInfos(&all_infos);
    if (rc == GAME_CONTROLLER_SUCCESS && all_infos) {
        int32_t count = 0;
        OH_GameDevice_AllDeviceInfos_GetCount(all_infos, &count);
        log_queue_locked("[ohos-pad] init: %d online game device(s)", count);
        for (int32_t i = 0; i < count; i++) {
            GameDevice_DeviceInfo *info = NULL;
            if (OH_GameDevice_AllDeviceInfos_GetDeviceInfo(all_infos, i, &info) == GAME_CONTROLLER_SUCCESS && info) {
                handle_device_info_locked(info, true, "init");
            }
        }
        OH_GameDevice_DestroyAllDeviceInfos(&all_infos);
    } else {
        log_queue_locked("[ohos-pad] OH_GameDevice_GetAllDeviceInfos failed rc=%d", (int)rc);
    }
    pthread_mutex_unlock(&g_mu);

    OH_GameDevice_RegisterDeviceMonitor(on_device_monitor);
    OH_GamePad_ButtonA_RegisterButtonInputMonitor(cb_btn_a);
    OH_GamePad_ButtonB_RegisterButtonInputMonitor(cb_btn_b);
    OH_GamePad_ButtonX_RegisterButtonInputMonitor(cb_btn_x);
    OH_GamePad_ButtonY_RegisterButtonInputMonitor(cb_btn_y);
    OH_GamePad_ButtonC_RegisterButtonInputMonitor(cb_btn_c);
    OH_GamePad_LeftShoulder_RegisterButtonInputMonitor(cb_btn_l1);
    OH_GamePad_RightShoulder_RegisterButtonInputMonitor(cb_btn_r1);
    OH_GamePad_LeftTrigger_RegisterButtonInputMonitor(cb_btn_l2);
    OH_GamePad_RightTrigger_RegisterButtonInputMonitor(cb_btn_r2);
    OH_GamePad_ButtonMenu_RegisterButtonInputMonitor(cb_btn_menu);
    OH_GamePad_ButtonHome_RegisterButtonInputMonitor(cb_btn_home);
    OH_GamePad_LeftThumbstick_RegisterButtonInputMonitor(cb_btn_l3);
    OH_GamePad_RightThumbstick_RegisterButtonInputMonitor(cb_btn_r3);
    OH_GamePad_Dpad_UpButton_RegisterButtonInputMonitor(cb_btn_dpad_up);
    OH_GamePad_Dpad_DownButton_RegisterButtonInputMonitor(cb_btn_dpad_down);
    OH_GamePad_Dpad_LeftButton_RegisterButtonInputMonitor(cb_btn_dpad_left);
    OH_GamePad_Dpad_RightButton_RegisterButtonInputMonitor(cb_btn_dpad_right);
    OH_GamePad_ButtonNonstandard_RegisterButtonInputMonitor(cb_btn_nonstd);

    OH_GamePad_LeftThumbstick_RegisterAxisInputMonitor(cb_axis_event);
    OH_GamePad_RightThumbstick_RegisterAxisInputMonitor(cb_axis_event);
    OH_GamePad_Dpad_RegisterAxisInputMonitor(cb_axis_event);
    OH_GamePad_LeftTrigger_RegisterAxisInputMonitor(cb_axis_event);
    OH_GamePad_RightTrigger_RegisterAxisInputMonitor(cb_axis_event);

    log_flush();
}

void ohos_gamepad_pump(void) {
    log_flush();

    for (int i = 0; i < OHOS_MAX_PADS; i++) {
        bool do_detach = false;
        bool do_attach = false;
        bool do_push = false;
        SDL_JoystickID cur_id = 0;
        SDL_Joystick *cur_joy = NULL;
        char name_copy[128] = {0};
        Uint16 vid = 0, pid = 0;
        bool btns[OHOS_PAD_BUTTONS];
        Sint16 axes[OHOS_PAD_AXES];

        pthread_mutex_lock(&g_mu);
        OhosPadSlot *s = &g_slots[i];
        if (s->used) {
            if (s->want_detach) {
                do_detach = true;
                cur_id = s->vjoy_id;
                cur_joy = s->vjoy;
                s->vjoy_id = 0;
                s->vjoy = NULL;
                s->want_detach = false;
                if (!s->online) s->used = false;
            } else if (s->want_attach && s->vjoy_id == 0) {
                do_attach = true;
                snprintf(name_copy, sizeof(name_copy), "%s", s->name);
                vid = (Uint16)(s->vendor & 0xffff);
                pid = (Uint16)(s->product & 0xffff);
                s->want_attach = false;
            } else if (s->vjoy && s->dirty) {
                do_push = true;
                cur_joy = s->vjoy;
                memcpy(btns, s->buttons, sizeof(btns));
                memcpy(axes, s->axes, sizeof(axes));
                s->dirty = false;
            }
        }
        pthread_mutex_unlock(&g_mu);

        if (do_detach) {
            if (cur_joy) SDL_CloseJoystick(cur_joy);
            if (cur_id) SDL_DetachVirtualJoystick(cur_id);
            char msg[96];
            snprintf(msg, sizeof(msg), "[ohos-pad] detached SDL virtual gamepad id=%u", (unsigned)cur_id);
            log_emit_unlocked(msg);
        }

        if (do_attach) {
            SDL_VirtualJoystickDesc desc;
            SDL_INIT_INTERFACE(&desc);
            desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
            desc.vendor_id = vid;
            desc.product_id = pid;
            desc.naxes = OHOS_PAD_AXES;
            desc.nbuttons = OHOS_PAD_BUTTONS;
            desc.nhats = 0;
            desc.button_mask = (1u << OHOS_PAD_BUTTONS) - 1u;
            desc.axis_mask = (1u << OHOS_PAD_AXES) - 1u;
            desc.name = name_copy[0] ? name_copy : "HarmonyOS Gamepad";

            SDL_JoystickID new_id = SDL_AttachVirtualJoystick(&desc);
            SDL_Joystick *new_joy = new_id ? SDL_OpenJoystick(new_id) : NULL;

            bool kept = false;
            pthread_mutex_lock(&g_mu);
            if (g_slots[i].used && g_slots[i].online && new_id && new_joy) {
                g_slots[i].vjoy_id = new_id;
                g_slots[i].vjoy = new_joy;
                g_slots[i].dirty = true;
                kept = true;
            }
            pthread_mutex_unlock(&g_mu);

            char msg[192];
            if (kept) {
                snprintf(msg, sizeof(msg), "[ohos-pad] attached SDL virtual gamepad id=%u is_gamepad=%d (%s)",
                         (unsigned)new_id, SDL_IsGamepad(new_id) ? 1 : 0, name_copy);
            } else {
                if (new_joy) SDL_CloseJoystick(new_joy);
                if (new_id) SDL_DetachVirtualJoystick(new_id);
                snprintf(msg, sizeof(msg), "[ohos-pad] attach virtual gamepad %s",
                         (new_id && new_joy) ? "cancelled (device went offline)" : SDL_GetError());
            }
            log_emit_unlocked(msg);
        }

        if (do_push && cur_joy) {
            for (int b = 0; b < OHOS_PAD_BUTTONS; b++) {
                SDL_SetJoystickVirtualButton(cur_joy, b, btns[b]);
            }
            for (int a = 0; a < OHOS_PAD_AXES; a++) {
                SDL_SetJoystickVirtualAxis(cur_joy, a, axes[a]);
            }
        }
    }
}

void ohos_gamepad_shutdown(void) {
    pthread_mutex_lock(&g_mu);
    if (!g_inited) {
        pthread_mutex_unlock(&g_mu);
        return;
    }
    g_inited = false;
    pthread_mutex_unlock(&g_mu);

    OH_GameDevice_UnregisterDeviceMonitor();
    OH_GamePad_ButtonA_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonB_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonX_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonY_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonC_UnregisterButtonInputMonitor();
    OH_GamePad_LeftShoulder_UnregisterButtonInputMonitor();
    OH_GamePad_RightShoulder_UnregisterButtonInputMonitor();
    OH_GamePad_LeftTrigger_UnregisterButtonInputMonitor();
    OH_GamePad_RightTrigger_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonMenu_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonHome_UnregisterButtonInputMonitor();
    OH_GamePad_LeftThumbstick_UnregisterButtonInputMonitor();
    OH_GamePad_RightThumbstick_UnregisterButtonInputMonitor();
    OH_GamePad_Dpad_UpButton_UnregisterButtonInputMonitor();
    OH_GamePad_Dpad_DownButton_UnregisterButtonInputMonitor();
    OH_GamePad_Dpad_LeftButton_UnregisterButtonInputMonitor();
    OH_GamePad_Dpad_RightButton_UnregisterButtonInputMonitor();
    OH_GamePad_ButtonNonstandard_UnregisterButtonInputMonitor();

    OH_GamePad_LeftThumbstick_UnregisterAxisInputMonitor();
    OH_GamePad_RightThumbstick_UnregisterAxisInputMonitor();
    OH_GamePad_Dpad_UnregisterAxisInputMonitor();
    OH_GamePad_LeftTrigger_UnregisterAxisInputMonitor();
    OH_GamePad_RightTrigger_UnregisterAxisInputMonitor();

    for (int i = 0; i < OHOS_MAX_PADS; i++) {
        SDL_JoystickID id = 0;
        SDL_Joystick *joy = NULL;
        pthread_mutex_lock(&g_mu);
        if (g_slots[i].used) {
            id = g_slots[i].vjoy_id;
            joy = g_slots[i].vjoy;
            memset(&g_slots[i], 0, sizeof(g_slots[i]));
        }
        pthread_mutex_unlock(&g_mu);
        if (joy) SDL_CloseJoystick(joy);
        if (id) SDL_DetachVirtualJoystick(id);
    }
    log_flush();
}

#endif  // __OHOS__

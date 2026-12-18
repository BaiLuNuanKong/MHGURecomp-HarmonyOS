#include <napi/native_api.h>
#include <stdint.h>

#include "platform.h"

static napi_threadsafe_function g_terminate_tsfn;

static void call_terminate_js(napi_env env, napi_value js_cb, void *context, void *data) {
    (void)context;
    if (!env || !js_cb) return;
    napi_value undef, arg;
    if (napi_get_undefined(env, &undef) != napi_ok) return;
    if (napi_create_int32(env, (int32_t)(intptr_t)data, &arg) != napi_ok) return;
    napi_call_function(env, undef, js_cb, 1, &arg, NULL);
}

static void ohos_terminate_cb(int code) {
    napi_threadsafe_function tsfn = g_terminate_tsfn;
    if (tsfn) napi_call_threadsafe_function(tsfn, (void *)(intptr_t)code, napi_tsfn_nonblocking);
}

static napi_value register_terminate_callback(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1];
    if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok || argc < 1) return NULL;
    napi_valuetype vt = napi_undefined;
    if (napi_typeof(env, argv[0], &vt) != napi_ok || vt != napi_function) return NULL;

    if (g_terminate_tsfn) {
        napi_release_threadsafe_function(g_terminate_tsfn, napi_tsfn_release);
        g_terminate_tsfn = NULL;
    }

    napi_value name;
    if (napi_create_string_utf8(env, "mhgu_terminate", NAPI_AUTO_LENGTH, &name) != napi_ok) return NULL;
    if (napi_create_threadsafe_function(env, argv[0], NULL, name, 4, 1, NULL, NULL, NULL,
                                      call_terminate_js, &g_terminate_tsfn) != napi_ok) {
        g_terminate_tsfn = NULL;
        return NULL;
    }
    plat_ohos_register_terminate(ohos_terminate_cb);
    return NULL;
}

static napi_value init_main_module(napi_env env, napi_value exports) {
    napi_property_descriptor desc[] = {
        { "registerTerminateCallback", NULL, register_terminate_callback, NULL, NULL, NULL, napi_default, NULL },
    };
    napi_define_properties(env, exports, sizeof(desc) / sizeof(desc[0]), desc);
    return exports;
}

static napi_module main_napi_module = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = NULL,
    .nm_register_func = init_main_module,
    .nm_modname = "main",
    .nm_priv = ((void *)0),
    .reserved = { 0 },
};

__attribute__((constructor)) static void register_main_napi_module(void) {
    napi_module_register(&main_napi_module);
}

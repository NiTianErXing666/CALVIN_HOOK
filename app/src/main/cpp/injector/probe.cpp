// Test payload for hook-inject: logs when it is loaded and exports the entry the injector calls.
#include <android/log.h>
#include <sys/system_properties.h>
#include <unistd.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "HookProbe", __VA_ARGS__)

__attribute__((constructor)) static void OnLoad() {
    char model[PROP_VALUE_MAX]{};
    __system_property_get("ro.product.model", model);
    LOGI("loaded into pid %d (%s)", getpid(), model);
}

// Returns its argument plus one, so the injector's output shows the call went through.
extern "C" __attribute__((visibility("default"))) long probe_main(long code) {
    LOGI("probe_main(%ld) ran on tid %d", code, gettid());
    return code + 1;
}

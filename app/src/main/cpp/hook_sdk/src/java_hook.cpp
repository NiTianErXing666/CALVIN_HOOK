#include "java_hook_internal.h"

#include "elf_symbol_resolver.h"
#include "hook_sdk.h"
#include "jni_thunk.h"
#include "logging.h"
#include "lsplant.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <new>
#include <pthread.h>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace hook {
namespace detail {

namespace {

constexpr jint kModifierStatic = 0x0008;
constexpr jint kModifierNative = 0x0100;
constexpr uint32_t kAccConstructor = 0x00010000;

// One character per parameter after the return type: Z B C S I J F D L or [.
bool PlausibleShorty(std::string_view shorty) {
    if (shorty.empty() || shorty.size() - 1 > 40) return false;
    for (size_t i = 0; i < shorty.size(); i++) {
        const char type = shorty[i];
        if (type == 'V') {
            if (i != 0) return false;
            continue;
        }
        if (!strchr("ZBCSIJFDL[", type)) return false;
    }
    return true;
}

JavaVM *g_vm = nullptr;
HookBridge::Options g_options;
Cache g_cache;

// Where the members are declared matters: getDeclaringClass() and getName() live on
// java.lang.reflect.Member (Executable does not declare them), getReturnType() only
// exists on Method, and a constructor returns void.
struct Reflect {
    jclass constructor_class = nullptr;
    jmethodID get_return_type = nullptr;
    jmethodID get_parameter_types = nullptr;
    jmethodID get_name = nullptr;
    jmethodID get_declaring_class = nullptr;
    jmethodID class_get_name = nullptr;

    bool Complete() const {
        return constructor_class && get_return_type && get_parameter_types && get_name &&
               get_declaring_class && class_get_name;
    }
} g_reflect;

// Held only for a lookup or a map update, never across a call into ART: a
// thread blocked here would still be runnable and stall ScopedSuspendAll.
std::shared_mutex g_mutex;
std::unordered_map<void *, State *> g_by_target;
std::unordered_map<std::string, State *> g_by_key;
// Every method this engine ever turned native, newest state per method, sorted by target.
// Copies of it are published for the lock-free lookup in the generic JNI trampoline.
std::vector<State *> g_ever_mutable;
std::shared_ptr<const std::vector<State *>> g_ever;

// One change to ART at a time (hook, unhook, deoptimize): LSPlant keeps its records in
// plain maps. Threads waiting for it are in native state, so it may be held across the
// suspend-all inside LSPlant. Always taken before a State::mutex. Recursive because a
// callback can hook or unhook from inside the reflection calls Install() makes.
std::recursive_mutex g_install;

struct Local {
    JNIEnv *env;
    jobject ref;
    ~Local() {
        if (ref) env->DeleteLocalRef(ref);
    }
};

char TypeShorty(JNIEnv *env, jclass type) {
    const Local name{env, env->CallObjectMethod(type, g_reflect.class_get_name)};
    const std::string text = Utf8(env, static_cast<jstring>(name.ref));
    if (text == "void") return 'V';
    if (text == "boolean") return 'Z';
    if (text == "byte") return 'B';
    if (text == "char") return 'C';
    if (text == "short") return 'S';
    if (text == "int") return 'I';
    if (text == "long") return 'J';
    if (text == "float") return 'F';
    if (text == "double") return 'D';
    if (!text.empty() && text[0] == '[') return '[';
    return 'L';
}

// A snapshot of the callbacks that stays valid while it is used.
std::shared_ptr<const std::vector<Callback>> CallbacksOf(const State &state) {
    return std::atomic_load(&state.callbacks);
}

// ---------------------------------------------------------------------------------------------
// Calls that come in through the generic JNI trampoline.
//
// A thread entering a native method reads the entry point while it is runnable, then
// artQuickGenericJniTrampoline() switches it to native state and only after that reads
// ArtMethod::data and calls it. The switch is a suspension point: an unhook that suspends
// every thread can park the thread right there, restore the method, and let the thread
// continue into a method that is no longer native. It would jump to the packed code item
// offset, and the JNI frame it then creates belongs to a non-native method, which aborts
// the next stack walk with CHECK(IsNative()).
//
// So an unhooked method stays bound to the engine's entry until every call that read the
// entry point has left the trampoline; calls arriving meanwhile find no callbacks and
// just run the original. Both trampoline helpers are wrapped to count those calls: the
// wrap of the begin helper runs before the suspension point, the wrap of the end helper
// runs after the frame is gone. The restore itself is one suspend-all that only goes
// ahead when the count is zero.
// ---------------------------------------------------------------------------------------------

using GenericJniTrampolineFn = const void *(*)(void *self, void *saved, void *scratch);
using GenericJniEndFn = uint64_t (*)(void *self, uint64_t result, uint64_t floating_result);
GenericJniTrampolineFn g_original_trampoline = nullptr;
GenericJniEndFn g_original_end = nullptr;

// Per thread, one slot per native call in progress, outermost first. Every call gets a
// slot, so the end of a nested native call never consumes the slot of another.
constexpr size_t kInlineEntries = 64;

struct EnteredStack {
    State *inline_slots[kInlineEntries];
    State **slots = inline_slots;
    size_t size = 0;
    size_t capacity = kInlineEntries;

    ~EnteredStack() {
        if (slots != inline_slots) delete[] slots;
    }

    void Push(State *state) {
        if (size == capacity) {
            // Deep recursion through native calls: rarely more than the inline storage.
            State **grown = new (std::nothrow) State *[capacity * 2];
            if (!grown) return;  // this call is then untracked: its slot stays missing
            std::memcpy(grown, slots, size * sizeof(State *));
            if (slots != inline_slots) delete[] slots;
            slots = grown;
            capacity *= 2;
        }
        slots[size++] = state;
    }

    // Null when the stack is empty or the top slot belongs to an untracked call.
    State *Pop() { return size == 0 ? nullptr : slots[--size]; }
};

thread_local EnteredStack t_entered;

const void *GenericJniTrampoline(void *self, void *saved, void *scratch) {
    // The trampoline saved the ArtMethod* as the first word of the callee-save frame.
    State *state = FindEverHooked(*static_cast<void **>(saved));
    const bool tracked = state && state->bound.load(std::memory_order_acquire) && !state->was_native;
    if (tracked) state->entries->active.fetch_add(1, std::memory_order_acq_rel);
    const void *code = g_original_trampoline(self, saved, scratch);
    if (!code) {
        // Nothing gets called, so there is no end trampoline either.
        if (tracked) state->entries->active.fetch_sub(1, std::memory_order_acq_rel);
        return nullptr;
    }
    t_entered.Push(tracked ? state : nullptr);
    return tracked ? state->entry : code;
}

uint64_t GenericJniEnd(void *self, uint64_t result, uint64_t floating_result) {
    // After this the JNI frame is off the thread's stack and the thread is runnable again.
    const uint64_t value = g_original_end(self, result, floating_result);
    State *state = t_entered.Pop();
    if (!state) return value;
    // With no hook left and no call inside the trampoline, the method can be restored.
    if (state->entries->active.fetch_sub(1, std::memory_order_acq_rel) == 1 &&
        state->entries->draining.load(std::memory_order_acquire)) {
        RequestFinish(state);
    }
    return value;
}

// Finishes the unhooks that have to wait for calls still inside the trampoline. Started on
// first use; waits for work the rest of its life.
std::mutex g_finish_mutex;
std::condition_variable g_finish_cv;
std::vector<State *> g_finish_queue;
bool g_finish_thread_started = false;

void *JanitorMain(void *) {
    JNIEnv *env = nullptr;
    if (!g_vm || g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) {
        LOGE("cannot start the thread that finishes unhooks: methods in use keep their native flag");
        return nullptr;
    }
    pthread_setname_np(pthread_self(), "HookJanitor");
    for (;;) {
        State *state = nullptr;
        {
            std::unique_lock lock(g_finish_mutex);
            g_finish_cv.wait(lock, [] { return !g_finish_queue.empty(); });
            state = g_finish_queue.back();
            g_finish_queue.pop_back();
        }
        FinishUnhook(env, state);
    }
}

void StartFinishThread() {
    std::lock_guard lock(g_finish_mutex);
    if (g_finish_thread_started) return;
    g_finish_thread_started = true;
    pthread_t thread;
    if (pthread_create(&thread, nullptr, JanitorMain, nullptr) != 0) {
        g_finish_thread_started = false;
        LOGE("cannot start the thread that finishes unhooks: methods in use keep their native flag");
        return;
    }
    pthread_detach(thread);
}

}  // namespace

// The newest state of a method this engine ever hooked, or null.
State *FindEverHooked(const void *target) {
    const auto ever = std::atomic_load(&g_ever);
    if (!ever) return nullptr;
    const auto it = std::lower_bound(ever->begin(), ever->end(), target,
                                     [](const State *state, const void *method) {
                                         return state->target < method;
                                     });
    return it != ever->end() && (*it)->target == target ? *it : nullptr;
}

void RequestFinish(State *state) {
    // May run on a thread that is back in runnable state: the lock is never held across
    // anything that can block on ART.
    {
        std::lock_guard lock(g_finish_mutex);
        g_finish_queue.push_back(state);
    }
    g_finish_cv.notify_all();
}

void FinishUnhook(JNIEnv *env, State *state) {
    std::lock_guard install(g_install);
    const auto entries = state->entries;
    if (!state->bound.load() || !entries->draining.load()) return;
    // Hooked again meanwhile: that hook keeps the method bound.
    if (FindActiveByTarget(state->target)) return;
    const auto safe = [&] {
        // Runs with every thread suspended: a thread parked in the trampoline has already
        // been counted, one past the suspension point is in native state and counted too.
        return entries->active.load(std::memory_order_acquire) == 0 &&
               !FindActiveByTarget(state->target);
    };
    if (!lsplant::RestoreNativeHook(env, state->method, state->backup, state->original_flags, safe)) {
        return;  // a call arrived meanwhile: the end of it asks again
    }
    entries->draining.store(false, std::memory_order_release);
    state->bound.store(false, std::memory_order_release);
}

bool InstallEntryGuard() {
    const void *begin = ArtSymbolResolver("artQuickGenericJniTrampoline");
    const void *end = ArtSymbolResolver("artQuickGenericJniEndTrampoline");
    if (!begin || !end) {
        LOGE("generic JNI trampoline helpers not found: unhooking under load is not safe");
        return false;
    }
    return HookInstall(const_cast<void *>(begin), reinterpret_cast<void *>(GenericJniTrampoline),
                       reinterpret_cast<void **>(&g_original_trampoline)) == HOOK_OK &&
           HookInstall(const_cast<void *>(end), reinterpret_cast<void *>(GenericJniEnd),
                       reinterpret_cast<void **>(&g_original_end)) == HOOK_OK;
}

namespace {

Unhook Attach(State *state, MethodHook *callback, std::shared_ptr<ReceiverRef> receiver) {
    std::lock_guard lock(state->mutex);
    const auto current = CallbacksOf(*state);
    auto next = std::make_shared<std::vector<Callback>>();
    if (current) *next = *current;
    const Callback entry{callback, receiver};
    // Higher priority first; equal priorities keep registration order.
    next->insert(std::upper_bound(next->begin(), next->end(), entry,
                                  [](const Callback &a, const Callback &b) {
                                      return a.callback->priority > b.callback->priority;
                                  }),
                 entry);
    std::atomic_store(&state->callbacks,
                      std::shared_ptr<const std::vector<Callback>>(std::move(next)));
    return MakeUnhook(state, callback, receiver);
}

}  // namespace

Unhook MakeUnhook(State *state, MethodHook *callback, std::shared_ptr<ReceiverRef> receiver) {
    return Unhook(state, callback, std::move(receiver));
}

ReceiverRef::~ReceiverRef() {
    // Needs a VM thread. The last owner is normally a call, the handle or the janitor, all attached.
    JNIEnv *env = CurrentEnv();
    if (ref && env) env->DeleteWeakGlobalRef(ref);
}

std::recursive_mutex &LsplantMutex() { return g_install; }

JNIEnv *CurrentEnv() {
    JNIEnv *env = nullptr;
    if (!g_vm || g_vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6) != JNI_OK) {
        return nullptr;
    }
    return env;
}

void SetJavaVM(JavaVM *vm) { g_vm = vm; }

void SetOptions(const HookBridge::Options &options) { g_options = options; }

void SetReflect(jclass constructor_class, jmethodID get_return_type, jmethodID get_parameter_types,
                jmethodID get_name, jmethodID get_declaring_class, jmethodID class_get_name) {
    g_reflect.constructor_class = constructor_class;
    g_reflect.get_return_type = get_return_type;
    g_reflect.get_parameter_types = get_parameter_types;
    g_reflect.get_name = get_name;
    g_reflect.get_declaring_class = get_declaring_class;
    g_reflect.class_get_name = class_get_name;
}

const Cache &Cached() { return g_cache; }

Cache &MutableCache() { return g_cache; }

HookBridge::Options CurrentOptions() { return g_options; }

std::string Utf8(JNIEnv *env, jstring string) {
    if (!string) return {};
    const char *utf = env->GetStringUTFChars(string, nullptr);
    if (!utf) {
        env->ExceptionClear();
        return {};
    }
    std::string result(utf);
    env->ReleaseStringUTFChars(string, utf);
    return result;
}

void ThrowRuntimeException(JNIEnv *env, const char *message) {
    if (env->ExceptionCheck() || !g_cache.runtime_exception) return;
    env->ThrowNew(g_cache.runtime_exception, message);
}

bool ReadMethod(JNIEnv *env, jobject method, MethodInfo &info) {
    // Straight from the ArtMethod when the runtime has the symbols: no Java code runs, so a
    // hook can be put on a method whose fellows were never invoked in this process.
    if (const std::string_view shorty = lsplant::GetShorty(env, method); PlausibleShorty(shorty)) {
        std::string key = lsplant::DescribeMethod(env, method);
        if (!key.empty() && key.find('#') != std::string::npos) {
            const uint32_t flags = lsplant::GetAccessFlags(env, method);
            info.shorty.assign(shorty);
            info.key = std::move(key);
            info.is_static = (flags & kModifierStatic) != 0;
            info.is_native = (flags & kModifierNative) != 0;
            info.is_constructor = (flags & kAccConstructor) != 0;
            return true;
        }
    }

    // Reflection, for runtimes without those symbols.
    if (!g_reflect.Complete() || !g_cache.executable_get_modifiers) return false;
    const jint modifiers = env->CallIntMethod(method, g_cache.executable_get_modifiers);
    info.is_static = (modifiers & kModifierStatic) != 0;
    info.is_native = (modifiers & kModifierNative) != 0;
    info.is_constructor = env->IsInstanceOf(method, g_reflect.constructor_class);

    const Local name{env, env->CallObjectMethod(method, g_reflect.get_name)};
    const Local declaring{env, env->CallObjectMethod(method, g_reflect.get_declaring_class)};
    const Local class_name{
        env, declaring.ref ? env->CallObjectMethod(declaring.ref, g_reflect.class_get_name) : nullptr};

    if (env->IsInstanceOf(method, g_reflect.constructor_class)) {
        info.shorty.push_back('V');
    } else {
        const Local return_type{env, env->CallObjectMethod(method, g_reflect.get_return_type)};
        info.shorty.push_back(TypeShorty(env, static_cast<jclass>(return_type.ref)));
    }

    const Local types{env, env->CallObjectMethod(method, g_reflect.get_parameter_types)};
    const jsize count = types.ref ? env->GetArrayLength(static_cast<jobjectArray>(types.ref)) : 0;
    for (jsize i = 0; i < count && !env->ExceptionCheck(); i++) {
        const Local type{env, env->GetObjectArrayElement(static_cast<jobjectArray>(types.ref), i)};
        info.shorty.push_back(TypeShorty(env, static_cast<jclass>(type.ref)));
    }

    if (env->ExceptionCheck() || !name.ref || !declaring.ref) {
        env->ExceptionClear();
        return false;
    }
    info.key = Utf8(env, static_cast<jstring>(class_name.ref)) + "#" +
               Utf8(env, static_cast<jstring>(name.ref));
    return true;
}

void Call(JNIEnv *env, bool is_static, bool nonvirtual, jobject thiz, jclass clazz, jmethodID method,
          const jvalue *args, char ret, jvalue &out) {

    // `method` is a jmethodID, or the backup ArtMethod* of a hook: ART treats an
    // aligned pointer as the method itself, whichever jmethodID type the runtime uses.
    if (is_static) {
        switch (ret) {
            case 'V': env->CallStaticVoidMethodA(clazz, method, args); break;
            case 'Z': out.z = env->CallStaticBooleanMethodA(clazz, method, args); break;
            case 'B': out.b = env->CallStaticByteMethodA(clazz, method, args); break;
            case 'C': out.c = env->CallStaticCharMethodA(clazz, method, args); break;
            case 'S': out.s = env->CallStaticShortMethodA(clazz, method, args); break;
            case 'I': out.i = env->CallStaticIntMethodA(clazz, method, args); break;
            case 'J': out.j = env->CallStaticLongMethodA(clazz, method, args); break;
            case 'F': out.f = env->CallStaticFloatMethodA(clazz, method, args); break;
            case 'D': out.d = env->CallStaticDoubleMethodA(clazz, method, args); break;
            default: out.l = env->CallStaticObjectMethodA(clazz, method, args); break;
        }
    } else if (nonvirtual) {
        switch (ret) {
            case 'V': env->CallNonvirtualVoidMethodA(thiz, clazz, method, args); break;
            case 'Z': out.z = env->CallNonvirtualBooleanMethodA(thiz, clazz, method, args); break;
            case 'B': out.b = env->CallNonvirtualByteMethodA(thiz, clazz, method, args); break;
            case 'C': out.c = env->CallNonvirtualCharMethodA(thiz, clazz, method, args); break;
            case 'S': out.s = env->CallNonvirtualShortMethodA(thiz, clazz, method, args); break;
            case 'I': out.i = env->CallNonvirtualIntMethodA(thiz, clazz, method, args); break;
            case 'J': out.j = env->CallNonvirtualLongMethodA(thiz, clazz, method, args); break;
            case 'F': out.f = env->CallNonvirtualFloatMethodA(thiz, clazz, method, args); break;
            case 'D': out.d = env->CallNonvirtualDoubleMethodA(thiz, clazz, method, args); break;
            default: out.l = env->CallNonvirtualObjectMethodA(thiz, clazz, method, args); break;
        }
    } else {
        switch (ret) {
            case 'V': env->CallVoidMethodA(thiz, method, args); break;
            case 'Z': out.z = env->CallBooleanMethodA(thiz, method, args); break;
            case 'B': out.b = env->CallByteMethodA(thiz, method, args); break;
            case 'C': out.c = env->CallCharMethodA(thiz, method, args); break;
            case 'S': out.s = env->CallShortMethodA(thiz, method, args); break;
            case 'I': out.i = env->CallIntMethodA(thiz, method, args); break;
            case 'J': out.j = env->CallLongMethodA(thiz, method, args); break;
            case 'F': out.f = env->CallFloatMethodA(thiz, method, args); break;
            case 'D': out.d = env->CallDoubleMethodA(thiz, method, args); break;
            default: out.l = env->CallObjectMethodA(thiz, method, args); break;
        }
    }
    // A thrown exception stays pending; the result is not a value then.
    if (env->ExceptionCheck()) std::memset(&out, 0, sizeof(jvalue));
}

namespace {

// Entry point of every hooked method, reached through the generated JNI thunk.
// Object arguments of a native call may be "transition" references: pointers into the
// spill slots of the generic JNI frame rather than regular local references. They only
// mean something while that frame is on top of the stack, so turn them into real
// local references right away. They are freed when this native call returns.
jobject Localize(JNIEnv *env, jobject reference) {
    if (!reference) return nullptr;
    jobject local = env->NewLocalRef(reference);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return local;
}

// A callback sent the original to a null receiver: the call throws, the way the managed
// code would have, instead of aborting on a bad reference inside ART.
bool FailNullReceiver(JNIEnv *env, Param &param) {
    jclass type = env->FindClass("java/lang/NullPointerException");
    if (!type) {
        env->ExceptionClear();
        return false;
    }
    env->ThrowNew(type, "a hook replaced the receiver with null");
    env->DeleteLocalRef(type);
    const jthrowable thrown = static_cast<jthrowable>(env->ExceptionOccurred());
    env->ExceptionClear();
    if (!thrown) return false;
    ParamAccess::Fail(param, thrown);
    return true;
}

void Dispatch(void *context, JNIEnv *env, jobject thiz, jvalue *frame) {
    auto *state = static_cast<State *>(context);
    thiz = state->is_static ? nullptr : Localize(env, thiz);
    // ART aborts a native call whose frame runs out of local references; callbacks that
    // walk arrays or build strings need room beyond the arguments.
    env->EnsureLocalCapacity(static_cast<jint>(state->shorty.size()) + 16);
    for (size_t i = 0; i < state->shorty.size() - 1; i++) {
        if (state->shorty[1 + i] == 'L' || state->shorty[1 + i] == '[') {
            frame[1 + i].l = Localize(env, frame[1 + i].l);
        }
    }
    Param param = ParamAccess::Make(env, thiz, state->shorty.c_str(), frame + 1, frame[0]);
    ParamAccess::Finish(param, state->shorty.size() - 1, state->is_static);

    // A snapshot: callbacks may unhook themselves, and unhook() must not wait
    // for a callback that is blocked on something the unhooking thread holds.
    const auto callbacks = CallbacksOf(*state);
    // A callback bound to one instance runs for the receiver the call came in on, whatever
    // an earlier callback has done to thisObject since.
    const jobject caller = thiz;
    const auto runs_here = [&](const Callback &entry) {
        return !entry.receiver || (caller && env->IsSameObject(caller, entry.receiver->ref));
    };

    if (callbacks) {
        for (const Callback &entry : *callbacks) {
            if (!runs_here(entry)) continue;
            try {
                entry.callback->before(param);
            } catch (const std::exception &e) {
                ThrowRuntimeException(env, e.what());
            } catch (...) {
                ThrowRuntimeException(env, "hook callback threw");
            }
            if (env->ExceptionCheck()) {
                // Like Xposed: a before callback that throws is skipped.
                env->ExceptionClear();
                ParamAccess::ClearResult(param);
                ParamAccess::KeepGoing(param);
                continue;
            }
            if (!param.willCallOriginal()) break;
        }
    }

    if (param.willCallOriginal()) {
        bool callable = true;
        if (!state->is_static && !ParamAccess::Receiver(param)) callable = !FailNullReceiver(env, param);
        if (callable) {
            Call(env, state->is_static, true, ParamAccess::Receiver(param), state->clazz,
                 static_cast<jmethodID>(state->backup), frame + 1, state->shorty[0],
                 ParamAccess::Result(param));
            if (env->ExceptionCheck()) {
                // A plain local reference on purpose: after() gets to inspect it, and the
                // reference lives until this native call returns.
                const jthrowable thrown = static_cast<jthrowable>(env->ExceptionOccurred());
                env->ExceptionClear();
                ParamAccess::Caught(param, thrown);
            }
        }
    }

    if (callbacks) {
        for (auto it = callbacks->rbegin(); it != callbacks->rend(); ++it) {
            if (!runs_here(*it)) continue;
            const jvalue last_result = ParamAccess::Result(param);
            const jthrowable last_throwable = param.getThrowable();
            try {
                it->callback->after(param);
            } catch (const std::exception &e) {
                ThrowRuntimeException(env, e.what());
            } catch (...) {
                ThrowRuntimeException(env, "hook callback threw");
            }
            if (env->ExceptionCheck()) {
                // Like Xposed: an after callback that throws leaves the result alone.
                env->ExceptionClear();
                ParamAccess::Result(param) = last_result;
                ParamAccess::Caught(param, last_throwable);
            }
        }
    }

    if (jthrowable throwable = param.getThrowable()) {
        env->Throw(throwable);
        ParamAccess::ClearResult(param);
    }
}

}  // namespace

State *FindActiveByTarget(void *art_method) {
    std::shared_lock lock(g_mutex);
    const auto it = g_by_target.find(art_method);
    return it != g_by_target.end() && it->second->active ? it->second : nullptr;
}

bool IsActiveHook(void *art_method) { return FindActiveByTarget(art_method) != nullptr; }

State *FindStateByKey(const std::string &key) {
    std::shared_lock lock(g_mutex);
    const auto it = g_by_key.find(key);
    return it != g_by_key.end() && it->second->active ? it->second : nullptr;
}

Unhook Install(JNIEnv *env, jobject method, MethodHook *callback, jobject receiver) {
    if (!env || !method || !callback) return {};
    void *target = lsplant::GetArtMethod(env, method);
    if (!target) {
        LOGE("the object to hook is not a reflected method");
        return {};
    }

    // The instance is followed weakly: collecting it merely stops the callback.
    std::shared_ptr<ReceiverRef> weak;
    if (receiver) {
        weak = std::make_shared<ReceiverRef>();
        weak->ref = env->NewWeakGlobalRef(receiver);
        if (!weak->ref) {
            env->ExceptionClear();
            return {};
        }
    }
    // Drops the reference when nothing else holds it: no call has seen it yet.
    const auto discard = [&] { weak.reset(); };

    try {
        std::lock_guard install(g_install);
        if (State *state = FindActiveByTarget(target)) {
            if (weak && state->is_static) {
                discard();
                return {};
            }
            return Attach(state, callback, weak);
        }
        if (State *state = FindEverHooked(target); state && state->bound.load()) {
            // Unhooked a moment ago and still bound: calls from before that may still be
            // inside the trampoline. Hooking it again is just adding the callback back.
            if (weak && state->is_static) {
                discard();
                return {};
            }
            state->active.store(true, std::memory_order_release);
            state->entries->draining.store(false, std::memory_order_release);
            return Attach(state, callback, weak);
        }

        auto state = std::make_unique<State>();
        MethodInfo info;
        // Calls inside the trampoline are counted per method, so every hook of the method
        // shares one counter.
        if (const State *previous = FindEverHooked(target)) state->entries = previous->entries;
        else state->entries = std::make_shared<MethodEntries>();
        const bool accepted =
            ReadMethod(env, method, info) && !(weak && (info.is_static || info.is_constructor));
        if (!accepted) {
            LOGE("cannot hook this member%s", weak ? " for one instance" : "");
            discard();
            return {};
        }
        state->shorty = info.shorty;
        state->key = info.key;
        state->is_static = info.is_static;
        state->was_native = info.is_native;

        const JniThunk thunk = BuildJniThunk(state->shorty, Dispatch, state.get());
        if (!thunk.entry) {
            LOGE("unsupported signature: shorty %s", state->shorty.c_str());
            discard();
            return {};
        }
        state->entry = thunk.entry;

        // Everything a call can read is prepared before the method is bound: calls arrive
        // on any thread from the moment the entry point changes.
        const Local declaring{env, env->CallObjectMethod(method, g_reflect.get_declaring_class)};
        state->method = env->NewGlobalRef(method);
        state->clazz = declaring.ref ? static_cast<jclass>(env->NewGlobalRef(declaring.ref)) : nullptr;
        if (env->ExceptionCheck() || !state->method || !state->clazz) {
            env->ExceptionClear();
            LOGE("cannot keep references on the hooked method");
            discard();
            return {};
        }
        state->target = target;

        // States are never freed: a thread that entered the original through this
        // hook before it was removed may still be running it.
        State *installed = state.release();
        const auto abandon = [&] {
            env->DeleteGlobalRef(installed->method);
            env->DeleteGlobalRef(installed->clazz);
            installed->active = false;
            installed->bound = false;
            std::unique_lock lock(g_mutex);
            if (g_by_target.count(target) && g_by_target[target] == installed) g_by_target.erase(target);
            if (g_by_key.count(installed->key) && g_by_key[installed->key] == installed) {
                g_by_key.erase(installed->key);
            }
            g_ever_mutable.erase(std::remove(g_ever_mutable.begin(), g_ever_mutable.end(), installed),
                                 g_ever_mutable.end());
            std::atomic_store(&g_ever,
                              std::make_shared<const std::vector<State *>>(g_ever_mutable));
        };
        {
            std::unique_lock lock(g_mutex);
            g_by_target[target] = installed;
            g_by_key[installed->key] = installed;
            const auto it = std::lower_bound(g_ever_mutable.begin(), g_ever_mutable.end(), target,
                                             [](const State *state, const void *method) {
                                                 return state->target < method;
                                             });
            if (it != g_ever_mutable.end() && (*it)->target == target) *it = installed;
            else g_ever_mutable.insert(it, installed);
            std::atomic_store(&g_ever, std::make_shared<const std::vector<State *>>(g_ever_mutable));
        }
        // Found by the trampoline guard from the first call on, and by unhook().
        installed->active = true;
        installed->bound = true;
        // The backup is recorded before the binding: a call arriving right after it needs it.
        const auto record_backup = [installed](void *backup) { installed->backup = backup; };
        if (!lsplant::HookNative(env, method, thunk.entry, &installed->original_flags, record_backup)) {
            abandon();
            discard();
            return {};
        }
        return Attach(installed, callback, weak);
    } catch (const std::exception &e) {
        // Out of memory while registering: the method is untouched. The entry may have
        // made it into the list, so its weak reference is left alone.
        LOGE("cannot register the hook: %s", e.what());
        return {};
    }
}

void Remove(JNIEnv *env, State *state, MethodHook *callback, const std::shared_ptr<ReceiverRef> &receiver) {
    // Taken before state->mutex, like Install(): a hook being installed on the method
    // while this one is being taken off has to wait, or LSPlant would mix up the two.
    std::lock_guard install(g_install);
    std::lock_guard lock(state->mutex);
    const auto current = CallbacksOf(*state);
    if (!current) return;
    const auto wanted = [&](const Callback &entry) { return SameCallback(entry, callback, receiver); };
    if (std::none_of(current->begin(), current->end(), wanted)) return;

    auto next = std::make_shared<std::vector<Callback>>();
    for (const Callback &entry : *current) {
        if (!wanted(entry)) next->push_back(entry);
        // The weak reference lives on in the snapshots that running calls hold; it is
        // deleted when the last of them, and the handle, let go of it.
    }
    const bool empty = next->empty();
    std::atomic_store(&state->callbacks,
                      std::shared_ptr<const std::vector<Callback>>(std::move(next)));
    if (!empty) return;

    state->active = false;
    if (state->was_native) {
        // Native to begin with: a late call finds the original function where it looks for it.
        if (!lsplant::UnHook(env, state->method)) {
            LOGE("failed to restore a hooked method; it stays intercepted");
        }
        state->bound = false;
        return;
    }
    if (!lsplant::UnhookDeferred(env, state->method)) {
        LOGE("failed to restore a hooked method; it stays intercepted");
        return;
    }
    // Calls that read the entry point while the method was hooked may still be inside the
    // trampoline (see GenericJniTrampoline). The method stays bound until the last one has
    // left; calls arriving meanwhile just run the original.
    const auto entries = state->entries;
    entries->draining.store(true, std::memory_order_release);
    if (entries->active.load(std::memory_order_acquire) == 0) {
        FinishUnhook(env, state);
    } else {
        StartFinishThread();
    }
}

}  // namespace detail
}  // namespace hook

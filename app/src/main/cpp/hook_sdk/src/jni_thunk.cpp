#include "jni_thunk.h"

#include "arm64_constants.h"
#include "code_writer.h"
#include "logging.h"
#include "memory_allocator.h"

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

namespace hook {

namespace {

// Keeps the stack frame (and its stp/ldp immediates) inside the 7-bit encoding.
constexpr size_t kMaxParams = 40;

// Frame layout below x29 (== sp once the prologue has run), in bytes.
constexpr uint32_t kSaveX01 = 16;  // x0 = JNIEnv*, x1 = thiz / class
constexpr uint32_t kSaveX2 = 32;   // x2..x7: first six integer/reference arguments
constexpr uint32_t kSaveD0 = 80;   // d0..d7: first eight float/double arguments
constexpr uint32_t kContext = 144;
constexpr uint32_t kResult = 152;  // frame[0]
constexpr uint32_t kArgs = 160;    // frame[1..]
// Arguments that did not fit in registers follow at [x29 + frame + 8 * k].

constexpr uint32_t kSp = 31;
constexpr uint32_t kFp = 29;
constexpr uint32_t kLr = 30;
constexpr uint32_t kScratch = 9;

constexpr uint32_t kRet = 0xD65F03C0;
constexpr uint32_t kBlr = 0xD63F0000;

inline bool IsFloatClass(char type) { return type == 'F' || type == 'D'; }

// --- AArch64 encodings used by the marshaler ---

// STP Xa, Xb, [Xrn, #offset]: imm7 Rt2 Rn Rt
inline uint32_t StpX(uint32_t a, uint32_t b, uint32_t rn, uint32_t offset) {
    return 0xA9000000 | (offset / 8) << 15 | b << 10 | rn << 5 | a;
}

inline uint32_t StpD(uint32_t a, uint32_t b, uint32_t rn, uint32_t offset) {
    return 0x6D000000 | (offset / 8) << 15 | b << 10 | rn << 5 | a;
}

inline uint32_t LdrX(uint32_t rt, uint32_t rn, uint32_t offset) {
    return 0xF9400000 | (offset / 8) << 10 | rn << 5 | rt;
}

inline uint32_t StrX(uint32_t rt, uint32_t rn, uint32_t offset) {
    return 0xF9000000 | (offset / 8) << 10 | rn << 5 | rt;
}

inline uint32_t LdrW(uint32_t rt, uint32_t rn, uint32_t offset) {
    return 0xB9400000 | (offset / 4) << 10 | rn << 5 | rt;
}

inline uint32_t LdrS(uint32_t rt, uint32_t rn, uint32_t offset) {
    return 0xBD400000 | (offset / 4) << 10 | rn << 5 | rt;
}

inline uint32_t LdrD(uint32_t rt, uint32_t rn, uint32_t offset) {
    return 0xFD400000 | (offset / 8) << 10 | rn << 5 | rt;
}

inline uint32_t StrD(uint32_t rt, uint32_t rn, uint32_t offset) {
    return 0xFD000000 | (offset / 8) << 10 | rn << 5 | rt;
}

bool ValidShorty(std::string_view shorty) {
    if (shorty.empty() || shorty.size() - 1 > kMaxParams) return false;
    for (size_t i = 0; i < shorty.size(); i++) {
        const char type = shorty[i];
        // Only the return type may be void.
        if (type == 'V') {
            if (i != 0) return false;
            continue;
        }
        if (!strchr("ZBCSIJFDL[", type)) return false;
    }
    return true;
}

// The marshaler only depends on the shorty and on the dispatcher it calls, so one serves
// every method that shares both.
void *AcquireMarshaler(std::string_view shorty, Dispatch dispatch) {
    static std::mutex mutex;
    static std::unordered_map<std::string, void *> marshalers;

    std::lock_guard lock(mutex);
    char suffix[32];
    snprintf(suffix, sizeof suffix, "@%p", reinterpret_cast<void *>(dispatch));
    std::string key(shorty);
    key += suffix;
    if (auto it = marshalers.find(key); it != marshalers.end()) return it->second;

    const uint32_t params = static_cast<uint32_t>(shorty.size() - 1);
    const uint32_t frame = (kArgs + 8 * params + 15) & ~15u;

    arm64::CodeWriter w;
    // stp x29, x30, [sp, #-frame]! ; mov x29, sp
    w.Emit(0xA9800000 | ((-static_cast<int32_t>(frame) / 8) & 0x7F) << 15 | kLr << 10 | kSp << 5 | kFp);
    w.Emit(0x910003FD);
    // Save every argument register before touching anything.
    w.Emit(StpX(0, 1, kSp, kSaveX01));
    w.Emit(StpX(2, 3, kSp, 32));
    w.Emit(StpX(4, 5, kSp, 48));
    w.Emit(StpX(6, 7, kSp, 64));
    w.Emit(StpD(0, 1, kSp, kSaveD0));
    w.Emit(StpD(2, 3, kSp, 96));
    w.Emit(StpD(4, 5, kSp, 112));
    w.Emit(StpD(6, 7, kSp, 128));
    w.Emit(StrX(arm64::kRegX17, kSp, kContext));
    w.Emit(StrX(kSp, kSp, kResult));  // xzr: zero the result

    // Collect the arguments in parameter order. AAPCS64 hands out x2..x7 and
    // d0..d7 separately; an argument whose register bank is exhausted takes the
    // next stack slot instead.
    uint32_t integers = 0, floats = 0, stack = 0;
    for (uint32_t i = 0; i < params; i++) {
        const char type = shorty[1 + i];
        const uint32_t destination = kArgs + 8 * i;
        if (IsFloatClass(type)) {
            if (floats < 8) {
                w.Emit(LdrD(kScratch, kSp, kSaveD0 + 8 * floats));
            } else {
                w.Emit(LdrD(kScratch, kFp, frame + 8 * stack++));
            }
            w.Emit(StrD(kScratch, kSp, destination));
            floats++;
        } else {
            if (integers < 6) {
                w.Emit(LdrX(kScratch, kSp, kSaveX2 + 8 * integers));
            } else {
                w.Emit(LdrX(kScratch, kFp, frame + 8 * stack++));
            }
            w.Emit(StrX(kScratch, kSp, destination));
            integers++;
        }
    }

    // dispatch(context, env, thiz, &frame[0])
    w.Emit(LdrX(0, kSp, kContext));
    w.Emit(LdrX(1, kSp, kSaveX01));
    w.Emit(LdrX(2, kSp, kSaveX01 + 8));
    w.Emit(0x91000000 | kResult << 10 | kSp << 5 | 3);  // add x3, sp, #result
    const size_t load = w.EmitLdrLiteralPlaceholder(arm64::kRegX17);
    w.Emit(kBlr | arm64::kRegX17 << 5);

    // Return frame[0] in the register the return type expects.
    switch (shorty[0]) {
        case 'V':
            break;
        case 'Z':
        case 'B':
        case 'C':
        case 'S':
        case 'I':
            w.Emit(LdrW(0, kSp, kResult));
            break;
        case 'F':
            w.Emit(LdrS(0, kSp, kResult));
            break;
        case 'D':
            w.Emit(LdrD(0, kSp, kResult));
            break;
        default:  // J, L, [
            w.Emit(LdrX(0, kSp, kResult));
            break;
    }

    w.Emit(0xA8C00000 | (frame / 8) << 15 | kLr << 10 | kSp << 5 | kFp);  // ldp x29, x30, [sp], #frame
    w.Emit(kRet);
    w.FixupLdrLiteral(load, w.EmitLiteral(reinterpret_cast<uintptr_t>(dispatch)));

    auto &allocator = ExecMemoryAllocator::Shared();
    // Somewhere next to this library: the address does not matter to the code itself.
    void *marshaler = allocator.Alloc(w.size(), reinterpret_cast<uintptr_t>(&BuildJniThunk) & ~0xFFFULL,
                                      64u << 20);
    if (!marshaler || !allocator.Write(marshaler, w.data(), w.size())) {
        LOGE("jni thunk: cannot place marshaler for %s", key.c_str());
        return nullptr;
    }
    marshalers.emplace(std::move(key), marshaler);
    return marshaler;
}

}  // namespace

JniThunk BuildJniThunk(std::string_view shorty, Dispatch dispatch, void *context) {
    JniThunk thunk;
    if (!ValidShorty(shorty) || !dispatch || !context) return thunk;

    thunk.marshaler = AcquireMarshaler(shorty, dispatch);
    if (!thunk.marshaler) return thunk;

    auto &allocator = ExecMemoryAllocator::Shared();
    void *entry = allocator.Alloc(16, reinterpret_cast<uintptr_t>(thunk.marshaler),
                                  static_cast<size_t>(arm64::kBRange) - 65536);
    if (!entry) {
        LOGE("jni thunk: cannot place entry for %.*s", static_cast<int>(shorty.size()),
             shorty.data());
        return {};
    }

    // ldr x16, =context ; b marshaler ; .quad context
    arm64::CodeWriter e;
    e.Emit(arm64::kLdrLitX | (2u << 5) | arm64::kRegX17);
    e.Emit(arm64::kB |
           arm64::EncodeImm26(static_cast<int64_t>(reinterpret_cast<uintptr_t>(thunk.marshaler)) -
                               (reinterpret_cast<uintptr_t>(entry) + 4)));
    e.EmitLiteral(reinterpret_cast<uintptr_t>(context));
    if (!allocator.Write(entry, e.data(), e.size())) return {};

    thunk.entry = entry;
    LOGD("jni thunk %.*s: entry %p, marshaler %p", static_cast<int>(shorty.size()), shorty.data(),
         entry, thunk.marshaler);
    return thunk;
}

}  // namespace hook

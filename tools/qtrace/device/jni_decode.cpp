// Java signature parsing and JNI argument/return decoding for qtrace.
//
// The JNI calls are compiled only for Android; on the host the decode helpers
// degrade to plain pointer/number formatting so the file is unit-testable.

#include "jni_decode.h"

#include <cstdio>
#include <cstring>

#if defined(__ANDROID__)
#include <jni.h>
#endif

namespace qtrace {

namespace {

bool IsPrimitive(char c) {
    switch (c) {
        case 'Z':
        case 'B':
        case 'C':
        case 'S':
        case 'I':
        case 'J':
        case 'F':
        case 'D':
            return true;
        default:
            return false;
    }
}

// Consumes one Java type starting at `p`. Writes the signature kind (the first
// character of the type) into *kind and the position just past the type into
// *next. 'V' is accepted only when allow_void is set (return type position).
bool ScanType(const char* p, bool allow_void, char* kind, const char** next,
              const char** why) {
    if (*p == '\0') {
        *why = "missing type";
        return false;
    }
    if (IsPrimitive(*p)) {
        *kind = *p;
        *next = p + 1;
        return true;
    }
    if (*p == 'V') {
        if (!allow_void) {
            *why = "void is not a valid argument type";
            return false;
        }
        *kind = 'V';
        *next = p + 1;
        return true;
    }
    if (*p == 'L') {
        const char* semi = p + 1;
        while (*semi != '\0' && *semi != ';') ++semi;
        if (*semi != ';') {
            *why = "unterminated object type (missing ';')";
            return false;
        }
        if (semi == p + 1) {
            *why = "empty class name";
            return false;
        }
        *kind = 'L';
        *next = semi + 1;
        return true;
    }
    if (*p == '[') {
        // Array: skip the dimensions, then require a primitive or class
        // component (arrays of arrays are fine).
        const char* q = p;
        while (*q == '[') ++q;
        if (*q == 'L') {
            const char* semi = q + 1;
            while (*semi != '\0' && *semi != ';') ++semi;
            if (*semi != ';') {
                *why = "unterminated array component type (missing ';')";
                return false;
            }
            if (semi == q + 1) {
                *why = "empty array class name";
                return false;
            }
            *kind = '[';
            *next = semi + 1;
            return true;
        }
        if (IsPrimitive(*q)) {
            *kind = '[';
            *next = q + 1;
            return true;
        }
        *why = "bad array component type";
        return false;
    }
    *why = "unknown type character";
    return false;
}

void FormatPointer(uint64_t value, char* out, size_t cap) {
    std::snprintf(out, cap, "0x%llx", static_cast<unsigned long long>(value));
}

void FormatInt(char kind, uint64_t raw, char* out, size_t cap) {
    switch (kind) {
        case 'B':
            std::snprintf(out, cap, "%d", static_cast<int>(static_cast<int8_t>(raw)));
            break;
        case 'C':
            std::snprintf(out, cap, "%u", static_cast<unsigned>(static_cast<uint16_t>(raw)));
            break;
        case 'S':
            std::snprintf(out, cap, "%d", static_cast<int>(static_cast<int16_t>(raw)));
            break;
        case 'I':
            std::snprintf(out, cap, "%d", static_cast<int>(static_cast<int32_t>(raw)));
            break;
        case 'J':
            std::snprintf(out, cap, "%lld", static_cast<long long>(static_cast<int64_t>(raw)));
            break;
        default:
            FormatPointer(raw, out, cap);
            break;
    }
}

#if defined(__ANDROID__)

constexpr size_t kMaxStringBytes = 128;    // cap on decoded jstring payload
constexpr int kMaxStringChars = 1 << 20;   // sanity bound before GetStringUTFChars

// Escapes `len` bytes of `src` into a quoted printable form. Non-ASCII and
// control bytes become \xNN; output is always NUL terminated when cap > 0.
void EscapeQuoted(const char* src, size_t len, char* out, size_t cap) {
    if (!out || cap == 0) return;
    if (cap < 3) {
        out[0] = '\0';
        return;
    }
    static const char kHex[] = "0123456789abcdef";
    size_t w = 0;
    out[w++] = '"';
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(src[i]);
        char tmp[4];
        size_t n = 0;
        switch (c) {
            case '"':
            case '\\':
                tmp[n++] = '\\';
                tmp[n++] = static_cast<char>(c);
                break;
            case '\n':
                tmp[n++] = '\\';
                tmp[n++] = 'n';
                break;
            case '\r':
                tmp[n++] = '\\';
                tmp[n++] = 'r';
                break;
            case '\t':
                tmp[n++] = '\\';
                tmp[n++] = 't';
                break;
            default:
                if (c >= 0x20 && c < 0x7f) {
                    tmp[n++] = static_cast<char>(c);
                } else {
                    tmp[n++] = '\\';
                    tmp[n++] = 'x';
                    tmp[n++] = kHex[(c >> 4) & 0xf];
                    tmp[n++] = kHex[c & 0xf];
                }
                break;
        }
        // Reserve room for the closing quote and the terminating NUL.
        if (w + n + 2 > cap) break;
        std::memcpy(out + w, tmp, n);
        w += n;
    }
    out[w++] = '"';
    out[w] = '\0';
}

// True when `handle` is an instance of java.lang.String. The parsed argument
// table only records 'L', so the concrete class has to be resolved here.
// java.lang.String is always loaded, so FindClass cannot trigger user code.
bool IsStringClass(void* env, uint64_t handle) {
    JNIEnv* jenv = static_cast<JNIEnv*>(env);
    if (!jenv || handle == 0) return false;
    jclass string_cls = jenv->FindClass("java/lang/String");
    if (!string_cls) {
        if (jenv->ExceptionCheck()) jenv->ExceptionClear();
        return false;
    }
    const jboolean is_string =
        jenv->IsInstanceOf(reinterpret_cast<jobject>(handle), string_cls);
    if (jenv->ExceptionCheck()) jenv->ExceptionClear();
    jenv->DeleteLocalRef(string_cls);
    return is_string == JNI_TRUE;
}

#endif  // __ANDROID__

}  // namespace

bool JniDecoder::Parse(const char* signature, std::string* err) {
    valid_ = false;
    ret_ = 'V';
    args_.clear();
    slots_ = 0;
    if (err) err->clear();

    auto fail = [&](const char* msg) {
        if (err) *err = msg;
        args_.clear();
        ret_ = 'V';
        slots_ = 0;
        valid_ = false;
        return false;
    };

    if (!signature) return fail("null signature");

    const char* p = signature;
    if (*p != '(') return fail("signature must start with '('");
    ++p;

    // Arguments run up to the closing ')'.
    while (*p != ')') {
        char kind = 0;
        const char* next = nullptr;
        const char* why = nullptr;
        if (!ScanType(p, false, &kind, &next, &why)) {
            return fail(why ? why : "malformed argument type");
        }
        Arg arg;
        arg.kind = kind;
        // AArch64 register ABI: every argument, including J and D, occupies
        // one 8-byte slot (the caller's FP registerfile is not visible here).
        arg.wide = true;
        args_.push_back(arg);
        p = next;
    }
    ++p;  // skip ')'

    // Exactly one return type, then end of string.
    char ret = 0;
    const char* next = nullptr;
    const char* why = nullptr;
    if (!ScanType(p, true, &ret, &next, &why)) {
        return fail(why ? why : "malformed return type");
    }
    if (*next != '\0') return fail("trailing characters after return type");

    ret_ = ret;
    slots_ = static_cast<int>(args_.size());
    valid_ = true;
    return true;
}

void JniDecoder::DecodeArgs(void* env, const uint64_t* gpr, int ngpr,
                            std::vector<JniValue>* out) {
    if (!out) return;
    out->clear();
    if (!gpr || ngpr <= 0) return;
    // gpr documents x0..x8 (9 entries); never read past them.
    const int avail = ngpr > 9 ? 9 : ngpr;

    // Index equals the GPR number: 0 = env (x0), 1 = receiver (x1), then the
    // signature arguments from x2 on.
    {
        JniValue v;
        v.index = 0;
        v.type = 'L';
        v.text[0] = '\0';
        FormatPointer(gpr[0], v.text, sizeof(v.text));
        v.has_text = true;
        out->push_back(v);
    }
    if (avail < 2) return;
    {
        JniValue v;
        v.index = 1;
        v.type = 'L';
        DescribeObject(env, gpr[1], v.text, sizeof(v.text));
        v.has_text = true;
        out->push_back(v);
    }
    if (!valid_) return;

    for (size_t i = 0; i < args_.size(); ++i) {
        const int slot = 2 + static_cast<int>(i);
        if (slot >= avail) break;  // register snapshot too small: stop here
        JniValue v;
        v.index = slot;
        v.type = args_[i].kind;
        const uint64_t raw = gpr[slot];
        switch (args_[i].kind) {
            case 'Z':
                std::snprintf(v.text, sizeof(v.text), "%s", (raw & 0xff) ? "true" : "false");
                break;
            case 'B':
            case 'C':
            case 'S':
            case 'I':
            case 'J':
                FormatInt(args_[i].kind, raw, v.text, sizeof(v.text));
                break;
            case 'F':
            case 'D':
                // Float/double arguments travel in s0..s7 / d0..d7 on AArch64,
                // not in the GPR file, so the value is not available from gpr.
                std::snprintf(v.text, sizeof(v.text), "fp-arg");
                break;
            case 'L':
#if defined(__ANDROID__)
                if (IsStringClass(env, raw)) {
                    DescribeString(env, raw, v.text, sizeof(v.text));
                } else {
                    DescribeObject(env, raw, v.text, sizeof(v.text));
                }
#else
                DescribeObject(env, raw, v.text, sizeof(v.text));
#endif
                break;
            case '[':
                DescribeArray(env, raw, v.text, sizeof(v.text));
                break;
            default:
                FormatPointer(raw, v.text, sizeof(v.text));
                break;
        }
        v.has_text = true;
        out->push_back(v);
    }
}

bool JniDecoder::DecodeReturn(void* env, uint64_t x0, char* out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';

    switch (ret_) {
        case 'V':
            return false;  // nothing useful to print
        case 'Z':
            std::snprintf(out, cap, "%s", (x0 & 0xff) ? "true" : "false");
            return true;
        case 'B':
            std::snprintf(out, cap, "%d", static_cast<int>(static_cast<int8_t>(x0)));
            return true;
        case 'C':
            std::snprintf(out, cap, "%u", static_cast<unsigned>(static_cast<uint16_t>(x0)));
            return true;
        case 'S':
            std::snprintf(out, cap, "%d", static_cast<int>(static_cast<int16_t>(x0)));
            return true;
        case 'I':
            std::snprintf(out, cap, "%d", static_cast<int>(static_cast<int32_t>(x0)));
            return true;
        case 'J':
            std::snprintf(out, cap, "%lld", static_cast<long long>(static_cast<int64_t>(x0)));
            return true;
        case 'F':
            // FP returns arrive in q0/v0; the thunk hands the low word over in
            // x0, so only the raw bits are available here.
            std::snprintf(out, cap, "0x%08llx",
                          static_cast<unsigned long long>(x0 & 0xffffffffull));
            return true;
        case 'D':
            std::snprintf(out, cap, "0x%016llx", static_cast<unsigned long long>(x0));
            return true;
        case 'L':
            // A jstring is the common object return; DescribeString tries the
            // string API first and falls back to the raw pointer.
            DescribeString(env, x0, out, cap);
            return true;
        case '[':
            DescribeArray(env, x0, out, cap);
            return true;
        default:
            return false;
    }
}

void JniDecoder::DescribeObject(void* env, uint64_t handle, char* out, size_t cap) {
    (void)env;
    if (!out || cap == 0) return;
    FormatPointer(handle, out, cap);
}

void JniDecoder::DescribeString(void* env, uint64_t handle, char* out, size_t cap) {
    if (!out || cap == 0) return;
    if (handle == 0) {
        FormatPointer(0, out, cap);
        return;
    }
#if defined(__ANDROID__)
    JNIEnv* jenv = static_cast<JNIEnv*>(env);
    if (!jenv) {
        FormatPointer(handle, out, cap);
        return;
    }
    jstring str = reinterpret_cast<jstring>(handle);
    const jsize len = jenv->GetStringLength(str);
    if (jenv->ExceptionCheck()) {
        // Not a string (or a dead handle): drop the pending exception and
        // report the raw pointer instead.
        jenv->ExceptionClear();
        FormatPointer(handle, out, cap);
        return;
    }
    // Refuse an absurd length so a misinterpreted object cannot make us
    // allocate/scan gigabytes.
    if (len < 0 || len > kMaxStringChars) {
        FormatPointer(handle, out, cap);
        return;
    }
    const char* chars = jenv->GetStringUTFChars(str, nullptr);
    if (!chars) {
        if (jenv->ExceptionCheck()) jenv->ExceptionClear();
        FormatPointer(handle, out, cap);
        return;
    }
    char buf[kMaxStringBytes + 1];
    size_t n = 0;
    while (n < kMaxStringBytes && chars[n] != '\0') {
        buf[n] = chars[n];
        ++n;
    }
    buf[n] = '\0';
    jenv->ReleaseStringUTFChars(str, chars);
    EscapeQuoted(buf, n, out, cap);
#else
    (void)env;
    FormatPointer(handle, out, cap);
#endif
}

void JniDecoder::DescribeArray(void* env, uint64_t handle, char* out, size_t cap) {
    if (!out || cap == 0) return;
    if (handle == 0) {
        FormatPointer(0, out, cap);
        return;
    }
#if defined(__ANDROID__)
    JNIEnv* jenv = static_cast<JNIEnv*>(env);
    if (!jenv) {
        FormatPointer(handle, out, cap);
        return;
    }
    const jsize len = jenv->GetArrayLength(reinterpret_cast<jarray>(handle));
    if (jenv->ExceptionCheck()) {
        jenv->ExceptionClear();
        FormatPointer(handle, out, cap);
        return;
    }
    std::snprintf(out, cap, "len=%d ptr=0x%llx", static_cast<int>(len),
                  static_cast<unsigned long long>(handle));
#else
    (void)env;
    FormatPointer(handle, out, cap);
#endif
}

}  // namespace qtrace

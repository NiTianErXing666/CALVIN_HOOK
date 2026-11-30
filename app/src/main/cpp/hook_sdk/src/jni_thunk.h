#pragma once

#include <jni.h>

#include <cstdint>
#include <string_view>

namespace hook {

using Dispatch = void (*)(void *context, JNIEnv *env, jobject thiz, jvalue *frame);

// Machine code standing in for a hooked method's JNI function.
//
//   entry      per hook: loads `context` into x16 and branches to the marshaler
//   marshaler  shared by every method with the same shorty: turns the JNI ABI
//              call (x0 = JNIEnv, x1 = thiz, integers x2..x7, floats d0..d7,
//              the rest on the stack) into frame = { result, args... } of
//              jvalues and calls dispatch(context, env, thiz, frame).
struct JniThunk {
    void *entry = nullptr;
    void *marshaler = nullptr;
};

// Returns an entry of nullptr when the shorty is malformed or has too many parameters.
JniThunk BuildJniThunk(std::string_view shorty, Dispatch dispatch, void *context);

}  // namespace hook

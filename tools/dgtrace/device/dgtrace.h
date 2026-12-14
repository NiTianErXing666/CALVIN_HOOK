#pragma once

#include <jni.h>

#include <cstdint>
#include <string>

#include "util.h"

namespace dgt {

extern Config g_cfg;
extern std::string g_dir;
extern uint64_t g_base;
extern uint64_t g_end;
extern JavaVM* g_vm;  // resolved by agent.cpp before InstallArtHooks

void InitLog();
void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void Event(const std::string& json);

// Installs the single libart hook needed to see DroidGuard's RegisterNatives,
// then swaps the ArtMethod data pointer of initNative/ssNative (no code patch).
bool InstallArtHooks(JNIEnv* env);

}  // namespace dgt

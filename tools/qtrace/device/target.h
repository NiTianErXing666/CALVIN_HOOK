#pragma once

#include <cstdint>
#include <string>

#include "common.h"
#include "config.h"
#include "symbols.h"

namespace qtrace {

struct Target {
    uint64_t addr = 0;
    uint64_t module_base = 0;  // load base of the containing module (0 if unknown)
    std::string module;        // basename of the containing module
    std::string symbol;        // symbol containing `addr` (may be empty)
    uint32_t ret_kind = kRetInt;
};

// Resolves the configured target (module+symbol or addr) and fills in the
// module/symbol names plus the return kind derived from the signature.
bool ResolveTarget(const Config& cfg, Symbolizer* sym, Target* target, std::string* err);

}  // namespace qtrace

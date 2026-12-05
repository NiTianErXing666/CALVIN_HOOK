#include "target.h"

#include <cstdio>

#include "hook_sdk.h"

namespace qtrace {

bool ResolveTarget(const Config& cfg, Symbolizer* sym, Target* target, std::string* err) {
    uint64_t addr = 0;
    if (!cfg.symbol.empty()) {
        const char* module = cfg.module.empty() ? nullptr : cfg.module.c_str();
        void* p = HookResolveSymbol(module, cfg.symbol.c_str());
        if (p == nullptr) {
            *err = "cannot resolve " + (cfg.module.empty() ? std::string("*") : cfg.module) + "!" +
                   cfg.symbol;
            return false;
        }
        addr = reinterpret_cast<uint64_t>(p);
    } else if (cfg.have_offset) {
        if (cfg.module.empty()) {
            *err = "target.offset needs target.module";
            return false;
        }
        uint64_t base = 0, end = 0;
        if (!sym->BaseOf(cfg.module, &base, &end)) {
            *err = "cannot find module '" + cfg.module + "' for target.offset";
            return false;
        }
        addr = base + cfg.offset;
    } else if (cfg.have_addr) {
        addr = cfg.addr;
    } else {
        *err = "no target: set target.symbol, target.offset or target.addr";
        return false;
    }
    if (addr == 0) {
        *err = "target resolved to address 0";
        return false;
    }

    target->addr = addr;
    SymHit hit;
    if (sym->Lookup(addr, &hit)) {
        target->module = hit.module;
        target->module_base = hit.module_base;
        target->symbol = hit.symbol.empty() ? cfg.symbol : hit.symbol;
    } else {
        target->module = cfg.module;
        target->symbol = cfg.symbol;
    }

    char ret = 'I';
    if (!cfg.signature.empty()) {
        const size_t close = cfg.signature.find(')');
        if (close != std::string::npos && close + 1 < cfg.signature.size()) {
            ret = cfg.signature[close + 1];
        }
    }
    switch (ret) {
        case 'V': target->ret_kind = kRetVoid; break;
        case 'F': target->ret_kind = kRetFloat; break;
        case 'D': target->ret_kind = kRetDouble; break;
        case 'L':
        case '[': target->ret_kind = kRetObject; break;
        default: target->ret_kind = kRetInt; break;
    }
    return true;
}

}  // namespace qtrace

#pragma once

#include <QBDI/VM.h>

namespace qtrace {

struct Session;

// Registered as PREINST / POSTINST code callbacks with the Session as data.
QBDI::VMAction PreInstCb(QBDI::VM* vm, QBDI::GPRState* gpr, QBDI::FPRState* fpr, void* data);
QBDI::VMAction PostInstCb(QBDI::VM* vm, QBDI::GPRState* gpr, QBDI::FPRState* fpr, void* data);

// Registered with addVMEventCB(BASIC_BLOCK_ENTRY) for block granularity.
QBDI::VMAction BlockEntryCb(QBDI::VM* vm, const QBDI::VMState* state, QBDI::GPRState* gpr,
                            QBDI::FPRState* fpr, void* data);

// Registered with addMemAccessCB(MEMORY_READ_WRITE); reads
// getInstMemoryAccess() and emits one record per access.
QBDI::VMAction MemAccessCb(QBDI::VM* vm, QBDI::GPRState* gpr, QBDI::FPRState* fpr, void* data);

}  // namespace qtrace

// First object in the blob: the label sits exactly at the blob's .text base,
// so the patcher can subtract that link-time vaddr from its runtime address.
    .text
    .hidden sohook_self
    .global sohook_self
    .type sohook_self, %function
sohook_self:
    adr x0, .
    ret
    .size sohook_self, . - sohook_self

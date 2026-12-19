#include "boot_info.h"
#include "kernel.h"

BootInfoError kmain(const BootInfo *info) {
    return boot_info_validate(info);
}

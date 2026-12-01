#ifndef MINI_OS_PORTABLE_STORAGE_H
#define MINI_OS_PORTABLE_STORAGE_H

#include "block.h"

struct boot_info;

/* Start one configured device after validating the boot memory handoff. */
enum block_status platform_storage_open(const struct boot_info *info, const struct block_device **dev);
enum block_status platform_storage_close(void);

void storage_probe(const struct boot_info *info);

#endif

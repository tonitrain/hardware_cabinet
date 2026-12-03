#pragma once

#include "ffconf.h"
#undef FF_FS_EXFAT
#define FF_FS_EXFAT 1

/* ff.c also evaluates this option in a C expression when exFAT is enabled. */
#ifndef CONFIG_FATFS_USE_LABEL
#undef FF_USE_LABEL
#define FF_USE_LABEL 0
#endif

// SPDX-License-Identifier: GPL-3.0-only
#ifndef AIRPODS_DIAGNOSTIC_REPORT_H
#define AIRPODS_DIAGNOSTIC_REPORT_H

// A report emits one record per main-loop pass. A record may use several writes.
typedef int (*diagnostic_write_t)(const char *format, ...) __attribute__((format(__printf__, 1, 2)));

#endif

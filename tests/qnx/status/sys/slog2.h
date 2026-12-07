/* Stand-in for QNX's <sys/slog2.h>: just what daemon_stats.c uses. slog2f() is defined by the test. */
#ifndef FAKE_STATUS_SYS_SLOG2_H
#define FAKE_STATUS_SYS_SLOG2_H

#include <stdint.h>

typedef void *slog2_buffer_t;

#define SLOG2_WARNING 4
#define SLOG2_INFO 6

int slog2f(slog2_buffer_t buffer, uint16_t code, uint8_t severity, const char *format, ...);

#endif

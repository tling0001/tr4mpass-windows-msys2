/* log.c -- Diagnostic logging with optional ANSI terminal coloring */

#include <stdarg.h>
#include <stdio.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004U
#endif
#else
#include <unistd.h>
#endif

#include "util/log.h"

#define ANSI_RESET  "\033[0m"
#define ANSI_WHITE  "\033[37m"
#define ANSI_GREEN  "\033[32m"
#define ANSI_YELLOW "\033[33m"
#define ANSI_RED    "\033[31m"

static log_level_t g_level     = LOG_INFO;
static int         g_use_color = -1; /* -1 = uninitialized */

#ifdef _WIN32
static void enable_win32_vt_stderr(void)
{
    HANDLE h_err = GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode = 0;

    if (h_err == NULL || h_err == INVALID_HANDLE_VALUE)
        return;
    if (GetConsoleMode(h_err, &mode)) {
        if ((mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) == 0U) {
            (void)SetConsoleMode(h_err, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        }
    }
}
#endif

static int should_use_color(void)
{
    if (g_use_color == -1) {
#ifdef _WIN32
        int fd = _fileno(stderr);
        g_use_color = (fd >= 0 && _isatty(fd)) ? 1 : 0;
        if (g_use_color)
            enable_win32_vt_stderr();
#else
        g_use_color = isatty(STDERR_FILENO) ? 1 : 0;
#endif
    }
    return g_use_color;
}

void log_set_level(log_level_t level)
{
    g_level = level;
}

static void log_vprint(log_level_t level, const char *color,
                       const char *tag, const char *fmt, va_list ap)
{
    int use_color;

    if (level < g_level || !fmt)
        return;

    use_color = should_use_color();

    if (use_color && color)
        fprintf(stderr, "%s%s ", color, tag ? tag : "");
    else
        fprintf(stderr, "%s ", tag ? tag : "");

    vfprintf(stderr, fmt, ap);

    if (use_color && color)
        fprintf(stderr, "%s\n", ANSI_RESET);
    else
        fprintf(stderr, "\n");
}

void log_debug(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_vprint(LOG_DEBUG, ANSI_WHITE, "[DEBUG]", fmt, ap);
    va_end(ap);
}

void log_info(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_vprint(LOG_INFO, ANSI_GREEN, "[INFO]", fmt, ap);
    va_end(ap);
}

void log_warn(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_vprint(LOG_WARN, ANSI_YELLOW, "[WARN]", fmt, ap);
    va_end(ap);
}

void log_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_vprint(LOG_ERROR, ANSI_RED, "[ERROR]", fmt, ap);
    va_end(ap);
}
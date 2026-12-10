/*
 * log.c - event logging for the SurgBot processes.
 *
 * Every event (start-up, fault, hold, release, restart, demo command) goes to
 * three places:
 *
 *   slogger2      the QNX system logger. Each process registers its own
 *                 buffer set, named after the program, so
 *                     slog2info -b safetymon,armctl,devarm
 *                 shows one merged, time-ordered story of a fault. The buffer
 *                 is shared memory: writing to it is not a message to a
 *                 server, so it is safe from the real-time threads.
 *   kernel trace  a user string event (trace_logf), so a tracelogger capture
 *                 opened in the System Profiler shows the event on the same
 *                 timeline as the thread state changes around it.
 *   stdout        the per-process log files under /data/surgbot/log
 *                 (sb_log() only; sb_log_rt() leaves this one out so that it
 *                 never blocks).
 *
 * Only events are logged, never anything per control cycle.
 */
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/slog2.h>
#include <sys/trace.h>

#include "surgbot.h"

static slog2_buffer_t log_buf;          /* NULL until registered */
static const char    *log_name = "surgbot";

void sb_log_init(const char *name)
{
    slog2_buffer_set_config_t cfg;
    slog2_buffer_t h;

    log_name = name;
    memset(&cfg, 0, sizeof(cfg));
    cfg.buffer_set_name = name;
    cfg.num_buffers = 1;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "events";
    cfg.buffer_config[0].num_pages = 4;
    /* Bounded retries: a real-time thread must never spin on the log. */
    cfg.max_retries = 16;
    if (slog2_register(&cfg, &h, SLOG2_LIMIT_RETRIES) == -1) {
        fprintf(stderr, "%s: slog2_register: %s (is slogger2 running? logging to stdout only)\n",
                name, strerror(errno));
        return;
    }
    log_buf = h;
}

/* slogger2 + kernel trace. Neither blocks: the slog2 buffer is shared memory
 * and the trace event is one kernel call. */
static void log_fast(int severity, const char *msg)
{
    if (log_buf != NULL) {
        slog2c(log_buf, 0, (uint8_t)severity, msg);
    }
    /* Dropped by the kernel unless a trace is being captured. */
    trace_logf(SB_TRACE_EVENT, "%s: %s", log_name, msg);
}

void sb_log(int severity, const char *fmt, ...)
{
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    log_fast(severity, msg);

    /* Same streams as before slog2: errors on stderr, the rest (faults and
     * holds included) on stdout. */
    FILE *f = severity <= SLOG2_ERROR ? stderr : stdout;
    fprintf(f, "%s: %s\n", log_name, msg);
    fflush(f);
}

/* For code that a real-time thread is waiting on (the driver's message
 * handlers, the control loop): no stdout, so no write to a file system in the
 * way. Read these with slog2info. */
void sb_log_rt(int severity, const char *fmt, ...)
{
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    log_fast(severity, msg);
}

/* Name the calling thread: pidin, the System Profiler and core dumps then
 * show "control-1khz" instead of a thread number. */
void sb_thread_name(const char *name)
{
    pthread_setname_np(pthread_self(), name);
}

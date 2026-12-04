/*
 * path_a_ramdisk.c -- Ramdisk delivery over iRecovery after bootROM stage.
 *
 * Orchestrates staged image transfer and device reconnection across
 * boot stages, then polls local loopback until the target service port
 * responds.
 *
 * Paths and tunables come from environment variables:
 *
 *   TR4MPASS_IBSS_PATH         -- required
 *   TR4MPASS_IBEC_PATH         -- required
 *   TR4MPASS_DEVICETREE_PATH   -- required
 *   TR4MPASS_RAMDISK_PATH      -- required
 *   TR4MPASS_TRUSTCACHE_PATH   -- optional (iOS 14+)
 *   TR4MPASS_SSH_PORT          -- default 2222
 *   TR4MPASS_RAMDISK_TIMEOUT   -- default 120 (seconds)
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#ifndef R_OK
#define R_OK 4
#endif
#else
#include <unistd.h>
#endif

#include "compat/libirecovery_compat.h"

#include "bypass/path_a_internal.h"
#include "bypass/path_a_ramdisk_internal.h"
#include "device/device.h"
#include "util/log.h"

#define DEFAULT_SSH_PORT        2222
#define DEFAULT_TIMEOUT_SEC     120
#define RECONNECT_POLL_MS       500u
#define POST_CLOSE_MS           200u

/* ------------------------------------------------------------------ */
/* Platform & environment helpers                                     */
/* ------------------------------------------------------------------ */

static void
sleep_ms(unsigned int ms)
{
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec  = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
        ;
#endif
}

static const char *
get_env_var(const char *name)
{
#ifdef _WIN32
    static char buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableA(name, buf, (DWORD)sizeof(buf));
    if (n > 0 && n < (DWORD)sizeof(buf))
        return buf;
    if (n >= (DWORD)sizeof(buf)) {
        log_error("path_a_ramdisk: environment value too long for %s", name);
        return NULL;
    }
#endif
    return getenv(name);
}

static const char *
env_required(const char *name)
{
    const char *val = get_env_var(name);
    if (!val || val[0] == '\0') {
        log_error("path_a_ramdisk: %s is not set", name);
        return NULL;
    }
    return val;
}

static int
env_int(const char *name, int fallback)
{
    const char *val = get_env_var(name);
    long v;
    char *end;

    if (!val || val[0] == '\0')
        return fallback;
    errno = 0;
    v = strtol(val, &end, 10);
    if (errno != 0 || end == val || *end != '\0' || v <= 0 || v > 0x7FFFFFFF)
        return fallback;
    return (int)v;
}

static int
file_readable(const char *path, const char *label)
{
#ifdef _WIN32
    if (_access(path, R_OK) != 0) {
        log_error("path_a_ramdisk: %s file not readable: %s (%s)",
                  label, path, strerror(errno));
        return -1;
    }
#else
    if (access(path, R_OK) != 0) {
        log_error("path_a_ramdisk: %s file not readable: %s (%s)",
                  label, path, strerror(errno));
        return -1;
    }
#endif
    return 0;
}

/* ------------------------------------------------------------------ */
/* irecv helpers                                                      */
/* ------------------------------------------------------------------ */

static int
reconnect_device(irecv_client_t *client, uint64_t ecid,
                 int timeout_sec, const char *stage_label)
{
    time_t start, now;
    irecv_error_t err;

    if (!client)
        return -1;

    if (*client) {
        irecv_close(*client);
        *client = NULL;
    }
    sleep_ms(POST_CLOSE_MS);

    log_info("path_a_ramdisk: waiting for device to reappear (%s)",
             stage_label ? stage_label : "reconnect");

    start = time(NULL);
    for (;;) {
        err = irecv_open_with_ecid(client, ecid);
        if (err == IRECV_E_SUCCESS && *client)
            return 0;

        now = time(NULL);
        if ((long)(now - start) >= (long)timeout_sec) {
            log_error("path_a_ramdisk: reconnect timeout (%s) after %ds:"
                      " %s", stage_label ? stage_label : "reconnect",
                      timeout_sec, irecv_strerror(err));
            return -1;
        }
        sleep_ms(RECONNECT_POLL_MS);
    }
}

static int
send_staged_image(irecv_client_t client, const char *path,
                  const char *label)
{
    irecv_error_t err;

    if (!client || !path || !label) {
        log_error("path_a_ramdisk: send_staged_image received NULL argument");
        return -1;
    }

    log_info("path_a_ramdisk: sending %s (%s)", label, path);
    err = irecv_send_file(client, path, IRECV_SEND_OPT_DFU_NOTIFY_FINISH);
    if (err != IRECV_E_SUCCESS) {
        log_error("path_a_ramdisk: failed to send %s: %s",
                  label, irecv_strerror(err));
        return -1;
    }
#if TP_IRECV_NEEDS_MANUAL_ZLP
    /* Older libirecovery cannot request the DFU notify-finish ZLP via
     * the send flag, so emit one by hand to mark end-of-transfer. */
    {
        unsigned char zlp = 0;
        (void)irecv_send_buffer(client, &zlp, 0, 0);
    }
#endif
    return 0;
}

static int
send_command(irecv_client_t client, const char *cmd)
{
    irecv_error_t err;

    if (!client || !cmd) {
        log_error("path_a_ramdisk: send_command received NULL argument");
        return -1;
    }
    log_info("path_a_ramdisk: issuing boot command: %s", cmd);
    err = irecv_send_command(client, cmd);
    if (err != IRECV_E_SUCCESS) {
        log_error("path_a_ramdisk: command '%s' failed: %s",
                  cmd, irecv_strerror(err));
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public entry point                                                 */
/* ------------------------------------------------------------------ */

int
path_a_load_ramdisk(device_info_t *dev)
{
    const char *ibss, *ibec, *devtree, *ramdisk, *trustcache;
    int ssh_port, rd_timeout;
    uint64_t ecid = 0;
    irecv_client_t client = NULL;
    irecv_error_t err;
    int rc = -1;

    if (!dev) {
        log_error("path_a_ramdisk: called with NULL device");
        return -1;
    }

    ibss    = env_required("TR4MPASS_IBSS_PATH");
    ibec    = env_required("TR4MPASS_IBEC_PATH");
    devtree = env_required("TR4MPASS_DEVICETREE_PATH");
    ramdisk = env_required("TR4MPASS_RAMDISK_PATH");
    if (!ibss || !ibec || !devtree || !ramdisk)
        return -1;

    trustcache = get_env_var("TR4MPASS_TRUSTCACHE_PATH");
    if (trustcache && trustcache[0] == '\0')
        trustcache = NULL;

    ssh_port   = env_int("TR4MPASS_SSH_PORT",        DEFAULT_SSH_PORT);
    rd_timeout = env_int("TR4MPASS_RAMDISK_TIMEOUT", DEFAULT_TIMEOUT_SEC);

    if (file_readable(ibss,    "iBSS")       != 0) return -1;
    if (file_readable(ibec,    "iBEC")       != 0) return -1;
    if (file_readable(devtree, "devicetree") != 0) return -1;
    if (file_readable(ramdisk, "ramdisk")    != 0) return -1;
    if (trustcache && file_readable(trustcache, "trustcache") != 0)
        return -1;

    ecid = dev->ecid;

    /* Stage 1: initial stage -> iBSS upload */
    log_info("path_a_ramdisk: opening device stage (ecid=0x%llx)",
             (unsigned long long)ecid);
    err = irecv_open_with_ecid(&client, ecid);
    if (err != IRECV_E_SUCCESS || !client) {
        log_error("path_a_ramdisk: failed to open device stage: %s",
                  irecv_strerror(err));
        return -1;
    }

    if (send_staged_image(client, ibss, "iBSS") != 0)
        goto cleanup;

    /* Stage 2: reconnect in recovery mode for iBEC upload */
    if (reconnect_device(&client, ecid, rd_timeout, "after iBSS") != 0)
        goto cleanup;

    if (send_staged_image(client, ibec, "iBEC") != 0)
        goto cleanup;

    if (send_command(client, "go") != 0)
        goto cleanup;

    /* Stage 3: reconnect in iBEC context */
    if (reconnect_device(&client, ecid, rd_timeout, "after iBEC go") != 0)
        goto cleanup;

    /* Stage 4: devicetree / trustcache / ramdisk uploads */
    if (send_staged_image(client, devtree, "devicetree") != 0)
        goto cleanup;

    if (trustcache) {
        if (send_staged_image(client, trustcache, "trustcache") != 0)
            goto cleanup;
    } else {
        log_info("path_a_ramdisk: no trustcache configured (pre-iOS 14)");
    }

    if (send_staged_image(client, ramdisk, "ramdisk") != 0)
        goto cleanup;

    /* Stage 5: boot and wait for SSH */
    if (send_command(client, "bootx") != 0)
        goto cleanup;

    irecv_close(client);
    client = NULL;

    if (path_a_ramdisk_poll_ssh(ssh_port, rd_timeout) != 0)
        goto cleanup;

    log_info("path_a_ramdisk: ramdisk booted, SSH reachable on port %d",
             ssh_port);
    rc = 0;

cleanup:
    if (client)
        irecv_close(client);
    return rc;
}
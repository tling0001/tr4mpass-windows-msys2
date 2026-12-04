/*
 * path_b_identity.c -- USB descriptor and recovery-mode serial identifier helpers.
 *
 * Reads USB string descriptors over libusb in raw device mode or queries
 * device info via libirecovery in recovery mode, and updates serial
 * environment values during recovery-mode sessions.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <libusb.h>
#include "compat/libirecovery_compat.h"

#include "bypass/path_b.h"
#include "device/usb_dfu.h"
#include "util/usb_helpers.h"
#include "util/log.h"

/* USB standard request codes (USB 2.0 spec table 9-4) */
#define USB_REQ_GET_DESCRIPTOR  0x06U
#define USB_DT_STRING           0x03U

/* USB language ID: English (United States) */
#define USB_LANGID_EN_US        0x0409U

/* Optional marker suffix appended to serial strings */
#define SERIAL_TAG_SUFFIX       " PWND:[checkm8]"

/* Maximum USB string descriptor length per USB 2.0 spec */
#define USB_DESC_MAX_LEN        255U

/*
 * usb_get_string_descriptor -- GET_DESCRIPTOR control transfer for a
 * USB string descriptor. Returns bytes received, or -1 on error.
 */
static int usb_get_string_descriptor(libusb_device_handle *usb,
                                     uint8_t index,
                                     uint8_t *buf, size_t len)
{
    int rc;
    uint16_t w_length;

    if (!usb || !buf || len == 0) {
        log_error("[path_b_id] Invalid arguments to get_string_descriptor");
        return -1;
    }

    w_length = (uint16_t)(len < USB_DESC_MAX_LEN ? len : USB_DESC_MAX_LEN);

    rc = usb_ctrl_transfer(
        usb,
        0x80U,                                          /* bmRequestType  */
        USB_REQ_GET_DESCRIPTOR,                         /* bRequest       */
        (uint16_t)(((uint16_t)USB_DT_STRING << 8) | index), /* wValue     */
        USB_LANGID_EN_US,                               /* wIndex (lang)  */
        buf,                                            /* data           */
        w_length,                                       /* wLength        */
        DFU_USB_TIMEOUT                                 /* timeout ms     */
    );

    if (rc < 0) {
        log_error("[path_b_id] GET_DESCRIPTOR failed: %s",
                  libusb_error_name(rc));
        usb_print_error(rc);
        return -1;
    }

    /* Validate minimum descriptor header */
    if (rc < 2 || buf[1] != USB_DT_STRING) {
        log_error("[path_b_id] Invalid string descriptor (len=%d, type=0x%02X)",
                  rc, rc >= 2 ? (unsigned)buf[1] : 0U);
        return -1;
    }

    return rc;
}

/*
 * utf16le_to_ascii -- Convert USB string descriptor UTF-16LE to ASCII.
 * Skips the 2-byte header. Non-ASCII characters become '?'.
 */
static int utf16le_to_ascii(const uint8_t *desc, int desc_len,
                            char *out, size_t out_len)
{
    size_t i;
    size_t pos = 0;
    size_t str_bytes;

    if (!desc || desc_len < 2 || !out || out_len == 0)
        return -1;

    /* String data starts at byte 2, each char is 2 bytes (UTF-16LE) */
    str_bytes = (size_t)desc_len - 2U;

    for (i = 0; i + 1U < str_bytes && pos + 1U < out_len; i += 2U) {
        uint8_t lo = desc[2U + i];
        uint8_t hi = desc[2U + i + 1U];

        if (hi == 0U && lo >= 0x20U && lo <= 0x7EU)
            out[pos++] = (char)lo;
        else
            out[pos++] = '?';
    }

    out[pos] = '\0';
    return (int)pos;
}

/*
 * path_b_read_serial -- Read device serial string in raw USB or recovery mode.
 */
int path_b_read_serial(device_info_t *dev, char *buf, size_t len)
{
    if (!dev || !buf || len == 0) {
        log_error("[path_b_id] Invalid arguments to read_serial");
        return -1;
    }

    if (dev->usb) {
        /* Probe runtime-resolved serial index first, then fallback indices. */
        static const uint8_t k_legacy_a = 3U;
        static const uint8_t k_legacy_b = 4U;
        uint8_t probes[3];
        size_t probe_count = 0;
        size_t i, j;
        int has_last = 0;
        char last_ascii[USB_DESC_MAX_LEN + 1U] = {0};

        if (dev->iserial_index != 0U)
            probes[probe_count++] = dev->iserial_index;
        if (k_legacy_a != dev->iserial_index)
            probes[probe_count++] = k_legacy_a;
        if (k_legacy_b != dev->iserial_index && k_legacy_b != k_legacy_a)
            probes[probe_count++] = k_legacy_b;

        for (i = 0; i < probe_count; i++) {
            uint8_t idx = probes[i];
            int already = 0;
            uint8_t desc[USB_DESC_MAX_LEN];
            char decoded[USB_DESC_MAX_LEN + 1U];
            int desc_len;

            for (j = 0; j < i; j++) {
                if (probes[j] == idx) {
                    already = 1;
                    break;
                }
            }
            if (already)
                continue;

            desc_len = usb_get_string_descriptor(dev->usb, idx,
                                                 desc, sizeof(desc));
            if (desc_len < 0) {
                log_debug("[path_b_id] GET_DESCRIPTOR idx %u failed, trying next",
                          (unsigned)idx);
                continue;
            }

            if (utf16le_to_ascii(desc, desc_len, decoded, sizeof(decoded)) < 0) {
                log_debug("[path_b_id] decode failed at idx %u", (unsigned)idx);
                continue;
            }

            snprintf(last_ascii, sizeof(last_ascii), "%s", decoded);
            has_last = (last_ascii[0] != '\0');

            if (strncmp(decoded, "Apple Mobile Device", 19) == 0) {
                log_debug("[path_b_id] idx %u returned product string, probing further",
                          (unsigned)idx);
                continue;
            }

            snprintf(buf, len, "%s", decoded);
            log_debug("[path_b_id] Read serial (USB, idx %u): %s",
                      (unsigned)idx, buf);
            return 0;
        }

        if (has_last) {
            snprintf(buf, len, "%s", last_ascii);
            log_warn("[path_b_id] All probes returned product string; using \"%s\"",
                     buf);
            return 0;
        }

        log_error("[path_b_id] Failed to read serial descriptor at any probed index");
        return -1;
    }

    /* Recovery mode: read serial string via libirecovery */
    {
        irecv_client_t client = NULL;
        irecv_error_t err;
        const struct irecv_device_info *info;

        err = irecv_open_with_ecid_and_attempts(&client,
                                                (uint64_t)dev->ecid, 5);
        if (err != IRECV_E_SUCCESS || !client) {
            log_error("[path_b_id] iRecovery open failed for serial read: %s",
                      irecv_strerror(err));
            return -1;
        }

        info = irecv_get_device_info(client);
        if (!info || !info->serial_string || info->serial_string[0] == '\0') {
            log_error("[path_b_id] iRecovery: no serial string available");
            irecv_close(client);
            return -1;
        }

        snprintf(buf, len, "%s", info->serial_string);
        log_debug("[path_b_id] Read serial (recovery): %s", buf);
        irecv_close(client);
        return 0;
    }
}

/*
 * path_b_write_serial_irecovery -- Set serial-number env var in recovery mode.
 */
int path_b_write_serial_irecovery(device_info_t *dev, const char *new_serial)
{
    irecv_client_t client = NULL;
    irecv_error_t err;
    int mode = 0;
    int rc = -1;

    if (!dev || !new_serial) {
        log_error("[path_b_id] Invalid arguments to write_serial_irecovery");
        return -1;
    }

    err = irecv_open_with_ecid_and_attempts(&client, (uint64_t)dev->ecid, 5);
    if (err != IRECV_E_SUCCESS || !client) {
        log_error("[path_b_id] Could not open device in recovery mode: %s",
                  irecv_strerror(err));
        return -1;
    }

    err = irecv_get_mode(client, &mode);
    if (err != IRECV_E_SUCCESS ||
        mode < IRECV_K_RECOVERY_MODE_1 || mode > IRECV_K_RECOVERY_MODE_4) {
        log_error("[path_b_id] Device is not in recovery mode (mode=0x%04X, err=%s)",
                  (unsigned)mode, irecv_strerror(err));
        irecv_close(client);
        return -1;
    }

    err = irecv_setenv(client, "serial-number", new_serial);
    if (err != IRECV_E_SUCCESS) {
        log_error("[path_b_id] irecv_setenv serial-number failed: %s",
                  irecv_strerror(err));
        goto done;
    }
    log_info("[path_b_id] setenv serial-number succeeded");

    err = irecv_saveenv(client);
    if (err != IRECV_E_SUCCESS)
        log_warn("[path_b_id] saveenv failed (%s), continuing (in-session only)",
                 irecv_strerror(err));
    else
        log_info("[path_b_id] Serial persisted to NVRAM via saveenv");

    log_info("[path_b_id] Serial set via iRecovery: %s", new_serial);
    rc = 0;

done:
    irecv_close(client);
    return rc;
}

/*
 * path_b_write_serial -- Update serial identifier via iRecovery in recovery mode.
 */
int path_b_write_serial(device_info_t *dev, const char *new_serial)
{
    if (!dev || !new_serial) {
        log_error("[path_b_id] Invalid arguments to write_serial");
        return -1;
    }

    log_info("[path_b_id] Writing serial via iRecovery (recovery mode)...");
    return path_b_write_serial_irecovery(dev, new_serial);
}

/* path_b_manipulate_identity -- Read serial, append suffix tag if absent, update, verify. */
int path_b_manipulate_identity(device_info_t *dev)
{
    char current[DFU_SERIAL_MAX];
    char modified[DFU_SERIAL_MAX];
    char verify[DFU_SERIAL_MAX];
    int rc;

    if (!dev) {
        log_error("[path_b_id] NULL device");
        return -1;
    }

    log_info("[path_b_id] Reading current serial descriptor...");
    rc = path_b_read_serial(dev, current, sizeof(current));
    if (rc != 0) {
        log_error("[path_b_id] Cannot read serial descriptor");
        return -1;
    }
    log_info("[path_b_id] Current serial: %s", current);

    if (strstr(current, "PWND:") != NULL) {
        log_info("[path_b_id] Serial tag already present -- skipping");
        return 0;
    }

    rc = snprintf(modified, sizeof(modified), "%s%s", current, SERIAL_TAG_SUFFIX);
    if (rc < 0 || (size_t)rc >= sizeof(modified)) {
        log_error("[path_b_id] Modified serial exceeds buffer size");
        return -1;
    }
    log_info("[path_b_id] Modified serial: %s", modified);

    log_info("[path_b_id] Writing modified serial descriptor...");
    rc = path_b_write_serial(dev, modified);
    if (rc != 0) {
        log_error("[path_b_id] Failed to write modified serial");
        return -1;
    }

    log_info("[path_b_id] Verifying serial descriptor...");
    rc = path_b_read_serial(dev, verify, sizeof(verify));
    if (rc != 0) {
        log_warn("[path_b_id] Could not verify serial (read-back failed)");
        return 0;
    }

    if (strstr(verify, "PWND:") == NULL) {
        log_error("[path_b_id] Verification failed: tag not found");
        log_error("[path_b_id] Read-back serial: %s", verify);
        return -1;
    }

    log_info("[path_b_id] Serial update verified");
    return 0;
}
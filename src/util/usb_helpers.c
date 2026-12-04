/* usb_helpers.c -- Retrying control-transfer wrappers and USB diagnostics */

#include <stdint.h>
#include <stdio.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <libusb.h>

#include "util/usb_helpers.h"
#include "util/log.h"

/* Maximum retry attempts for transient USB PIPE/STALL responses */
#define USB_PIPE_MAX_RETRIES   3

/* Delay between retries in milliseconds (50 ms) */
#define USB_PIPE_RETRY_DELAY_MS 50U

static void usb_sleep_ms(unsigned int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000U);
#endif
}

/*
 * is_transient_usb_error -- Returns 1 if the libusb error code
 * represents a PIPE/STALL condition that may succeed on retry.
 */
static int is_transient_usb_error(int err)
{
    return (err == LIBUSB_ERROR_PIPE);
}

int usb_ctrl_transfer(libusb_device_handle *dev,
                      uint8_t bmRequestType,
                      uint8_t bRequest,
                      uint16_t wValue,
                      uint16_t wIndex,
                      unsigned char *data,
                      uint16_t wLength,
                      unsigned int timeout)
{
    int ret = LIBUSB_ERROR_INVALID_PARAM;
    int attempt;

    if (!dev)
        return LIBUSB_ERROR_INVALID_PARAM;

    for (attempt = 0; attempt < USB_PIPE_MAX_RETRIES; attempt++) {
        ret = libusb_control_transfer(dev, bmRequestType, bRequest,
                                      wValue, wIndex, data, wLength, timeout);
        if (ret >= 0)
            return ret;

        if (!is_transient_usb_error(ret))
            return ret;

        if (attempt < USB_PIPE_MAX_RETRIES - 1) {
            log_warn("[usb] transient error %s on attempt %d/%d, retrying...",
                     libusb_strerror(ret), attempt + 1, USB_PIPE_MAX_RETRIES);
            usb_sleep_ms(USB_PIPE_RETRY_DELAY_MS);
        }
    }

    return ret;
}

int usb_ctrl_transfer_no_data(libusb_device_handle *dev,
                              uint8_t bmRequestType,
                              uint8_t bRequest,
                              uint16_t wValue,
                              uint16_t wIndex,
                              unsigned int timeout)
{
    int ret = LIBUSB_ERROR_INVALID_PARAM;
    int attempt;

    if (!dev)
        return LIBUSB_ERROR_INVALID_PARAM;

    for (attempt = 0; attempt < USB_PIPE_MAX_RETRIES; attempt++) {
        ret = libusb_control_transfer(dev, bmRequestType, bRequest,
                                      wValue, wIndex, NULL, 0U, timeout);
        if (ret >= 0)
            return 0;

        if (!is_transient_usb_error(ret))
            return ret;

        if (attempt < USB_PIPE_MAX_RETRIES - 1) {
            log_warn("[usb] transient error %s on attempt %d/%d, retrying...",
                     libusb_strerror(ret), attempt + 1, USB_PIPE_MAX_RETRIES);
            usb_sleep_ms(USB_PIPE_RETRY_DELAY_MS);
        }
    }

    return ret;
}

void usb_print_error(int libusb_error)
{
    fprintf(stderr, "[usb] error %d: %s\n",
            libusb_error, libusb_strerror((enum libusb_error)libusb_error));

    if (libusb_error == LIBUSB_ERROR_PIPE) {
        fprintf(stderr, "[usb] PIPE error: the device STALLed the transfer.\n"
                "[usb] Troubleshooting:\n"
                "[usb]   1. Re-enter DFU mode and try again\n"
                "[usb]   2. Try a different USB port (prefer direct, "
                "not a hub)\n"
                "[usb]   3. Try a different USB cable (original Apple "
                "cable recommended)\n"
                "[usb]   4. On WSL/Linux: ensure usbipd or usbmuxd is "
                "running\n"
                "[usb]   5. On macOS: native USB tends to be more "
                "reliable\n");
    }
}
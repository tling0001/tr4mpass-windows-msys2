/*
 * path_a_ramdisk_poll.c -- SSH readiness polling for the Path A ramdisk.
 *
 * Split out of path_a_ramdisk.c to keep each translation unit under the
 * 300-line project cap. Provides path_a_ramdisk_poll_ssh(), which waits
 * for 127.0.0.1:<port> to accept a TCP connection after bootx.
 *
 * A test hook (TR4MPASS_TEST_SSH_READY) lets the unit tests exercise
 * success and timeout paths without opening real sockets.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include "bypass/path_a_ramdisk_internal.h"
#include "util/log.h"

#define SSH_POLL_INTERVAL_SEC 2

static void
sleep_seconds(unsigned int sec)
{
#ifdef _WIN32
    Sleep(sec * 1000u);
#else
    sleep(sec);
#endif
}

static int
poll_ssh_once(int port)
{
#ifdef _WIN32
    SOCKET fd;
    struct sockaddr_in addr;

    fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET)
        return -1;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        closesocket(fd);
        return 0;
    }
    closesocket(fd);
    return -1;
#else
    int fd;
    struct sockaddr_in addr;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        close(fd);
        return 0;
    }
    close(fd);
    return -1;
#endif
}

int
path_a_ramdisk_poll_ssh(int port, int timeout_sec)
{
    const char *test_hook;
    time_t start, now;
#ifdef _WIN32
    WSADATA wsa_data;
    int wsa_inited = 0;
#endif

    test_hook = getenv("TR4MPASS_TEST_SSH_READY");
    if (test_hook && test_hook[0] != '\0') {
        if (strcmp(test_hook, "1") == 0) {
            log_info("path_a_ramdisk: test hook reports SSH ready");
            return 0;
        }
        log_error("path_a_ramdisk: test hook reports SSH timeout");
        return -1;
    }

#ifdef _WIN32
    if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
        log_error("path_a_ramdisk: WSAStartup failed");
        return -1;
    }
    wsa_inited = 1;
#endif

    log_info("path_a_ramdisk: polling SSH on port %d (timeout %ds)",
             port, timeout_sec);

    start = time(NULL);
    for (;;) {
        if (poll_ssh_once(port) == 0) {
            log_info("path_a_ramdisk: SSH port %d is up", port);
#ifdef _WIN32
            if (wsa_inited)
                WSACleanup();
#endif
            return 0;
        }
        now = time(NULL);
        if ((long)(now - start) >= (long)timeout_sec) {
            log_error("path_a_ramdisk: SSH on port %d did not come up"
                      " within %ds", port, timeout_sec);
#ifdef _WIN32
            if (wsa_inited)
                WSACleanup();
#endif
            return -1;
        }
        sleep_seconds(SSH_POLL_INTERVAL_SEC);
    }
}
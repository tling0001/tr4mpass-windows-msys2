/*
 * path_a_ssh_helpers.c -- Thin libssh2 wrappers used by path_a_ssh.c.
 *
 * Encapsulates socket setup, handshake, password auth, command exec,
 * and SCP uploads.  ssh_sess_t is opaque to callers.
 */

#include "bypass/path_a_ssh_internal.h"
#include "util/log.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <io.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <libssh2.h>

#ifdef _WIN32
typedef SOCKET ssh_sock_t;
#define SSH_INVALID_SOCK INVALID_SOCKET
#define ssh_close_sock(s) closesocket(s)
#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#else
typedef int ssh_sock_t;
#define SSH_INVALID_SOCK (-1)
#define ssh_close_sock(s) close(s)
#endif

struct ssh_sess {
    ssh_sock_t       sock;
    LIBSSH2_SESSION *session;
};

/* Reference-counted global init so multiple ssh_open calls are safe. */
static int g_ssh_init_refcount;

#ifdef _WIN32
static int g_wsa_refcount;

static int
wsa_acquire(void)
{
    if (g_wsa_refcount == 0) {
        WSADATA wsa_data;
        int rc = WSAStartup(MAKEWORD(2, 2), &wsa_data);
        if (rc != 0) {
            log_error("path_a_ssh: WSAStartup failed (rc=%d)", rc);
            return -1;
        }
    }
    g_wsa_refcount++;
    return 0;
}

static void
wsa_release(void)
{
    if (g_wsa_refcount <= 0)
        return;
    g_wsa_refcount--;
    if (g_wsa_refcount == 0)
        WSACleanup();
}
#endif

int
ssh_global_init(void)
{
    if (g_ssh_init_refcount == 0) {
#ifdef _WIN32
        if (wsa_acquire() != 0)
            return -1;
#endif
        int rc = libssh2_init(0);
        if (rc != 0) {
            log_error("path_a_ssh: libssh2_init failed (rc=%d)", rc);
#ifdef _WIN32
            wsa_release();
#endif
            return -1;
        }
    }
    g_ssh_init_refcount++;
    return 0;
}

void
ssh_global_exit(void)
{
    if (g_ssh_init_refcount <= 0)
        return;
    g_ssh_init_refcount--;
    if (g_ssh_init_refcount == 0) {
        libssh2_exit();
#ifdef _WIN32
        wsa_release();
#endif
    }
}

static ssh_sock_t
ssh_tcp_connect(const char *host, int port)
{
#ifdef TEST_MODE
    /* In-process libssh2 mock: no real sshd on the other end.  Hand
     * back a harmless descriptor/socket the mock never touches. */
    (void)host;
    (void)port;
#ifdef _WIN32
    return (ssh_sock_t)GetStdHandle(STD_INPUT_HANDLE);
#else
    {
        int sock = dup(0);
        return (sock >= 0) ? sock : 0;
    }
#endif
#else
    struct sockaddr_in sa;
    ssh_sock_t sock = socket(AF_INET, SOCK_STREAM,
#ifdef _WIN32
                             IPPROTO_TCP
#else
                             0
#endif
    );
    if (sock == SSH_INVALID_SOCK) {
#ifdef _WIN32
        log_error("path_a_ssh: socket() failed (wsa=%d)", WSAGetLastError());
#else
        log_error("path_a_ssh: socket() failed: %s", strerror(errno));
#endif
        return SSH_INVALID_SOCK;
    }

    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port   = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
        log_error("path_a_ssh: invalid host '%s'", host);
        ssh_close_sock(sock);
        return SSH_INVALID_SOCK;
    }
    if (connect(sock, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
#ifdef _WIN32
        log_error("path_a_ssh: connect(%s:%d) failed (wsa=%d)",
                  host, port, WSAGetLastError());
#else
        log_error("path_a_ssh: connect(%s:%d) failed: %s",
                  host, port, strerror(errno));
#endif
        ssh_close_sock(sock);
        return SSH_INVALID_SOCK;
    }
    return sock;
#endif
}

int
ssh_open(ssh_sess_t **sess_out, const char *host, int port,
         const char *user, const char *password)
{
    ssh_sess_t *s;

    if (!sess_out || !host || !user || !password) {
        log_error("path_a_ssh: ssh_open: NULL argument");
        return -1;
    }
    *sess_out = NULL;

    if (ssh_global_init() != 0)
        return -1;

    s = calloc(1, sizeof(*s));
    if (!s) {
        ssh_global_exit();
        return -1;
    }
    s->sock = SSH_INVALID_SOCK;

    s->sock = ssh_tcp_connect(host, port);
    if (s->sock == SSH_INVALID_SOCK)
        goto fail;

    s->session = libssh2_session_init();
    if (!s->session) {
        log_error("path_a_ssh: libssh2_session_init failed");
        goto fail;
    }

    libssh2_session_set_blocking(s->session, 1);

    if (libssh2_session_handshake(s->session, (libssh2_socket_t)s->sock) != 0) {
        log_error("path_a_ssh: handshake failed on %s:%d", host, port);
        goto fail;
    }

    if (libssh2_userauth_password(s->session, user, password) != 0) {
        log_error("path_a_ssh: password auth failed for user '%s'", user);
        goto fail;
    }

    *sess_out = s;
    return 0;

fail:
    if (s->session) {
        libssh2_session_disconnect(s->session, "open-fail");
        libssh2_session_free(s->session);
    }
    if (s->sock != SSH_INVALID_SOCK)
        ssh_close_sock(s->sock);
    free(s);
    ssh_global_exit();
    return -1;
}

static int
ssh_drain(LIBSSH2_CHANNEL *ch, char *stdout_buf, size_t stdout_cap)
{
    size_t total = 0;

    if (stdout_buf && stdout_cap > 0) {
        char chunk[512];
        ssize_t n;
        while ((n = libssh2_channel_read(ch, chunk, sizeof(chunk))) > 0) {
            if (total + (size_t)n >= stdout_cap)
                n = (ssize_t)(stdout_cap - total - 1);
            if (n <= 0) break;
            memcpy(stdout_buf + total, chunk, (size_t)n);
            total += (size_t)n;
            if (total + 1 >= stdout_cap) break;
        }
        if (n < 0) return -1;
        stdout_buf[total] = '\0';
    } else {
        char drain[256];
        while (libssh2_channel_read(ch, drain, sizeof(drain)) > 0)
            ;
    }
    return 0;
}

int
ssh_exec(ssh_sess_t *sess, const char *cmd, int *exit_code_out,
         char *stdout_buf, size_t stdout_cap)
{
    LIBSSH2_CHANNEL *ch;

    if (!sess || !sess->session || !cmd) {
        log_error("path_a_ssh: ssh_exec: invalid arguments");
        return -1;
    }

    ch = libssh2_channel_open_session(sess->session);
    if (!ch) {
        log_error("path_a_ssh: channel_open_session failed");
        return -1;
    }
    if (libssh2_channel_exec(ch, cmd) != 0) {
        log_error("path_a_ssh: channel_exec failed for '%s'", cmd);
        libssh2_channel_free(ch);
        return -1;
    }

    if (ssh_drain(ch, stdout_buf, stdout_cap) != 0) {
        log_error("path_a_ssh: channel_read failed");
        libssh2_channel_close(ch);
        libssh2_channel_free(ch);
        return -1;
    }

    libssh2_channel_close(ch);
    if (exit_code_out)
        *exit_code_out = libssh2_channel_get_exit_status(ch);
    libssh2_channel_free(ch);
    return 0;
}

static int
ssh_scp_stream(LIBSSH2_CHANNEL *ch, int fd)
{
    unsigned char buf[4096];
    for (;;) {
#ifdef _WIN32
        int n = _read(fd, buf, (unsigned int)sizeof(buf));
#else
        ssize_t n = read(fd, buf, sizeof(buf));
#endif
        if (n < 0) {
            log_error("path_a_ssh: read failed: %s", strerror(errno));
            return -1;
        }
        if (n == 0)
            return 0;
        {
            unsigned char *p = buf;
            size_t left = (size_t)n;
            while (left > 0) {
                ssize_t w = libssh2_channel_write(ch, (char *)p, left);
                if (w < 0) {
                    log_error("path_a_ssh: channel_write failed (%zd)", w);
                    return -1;
                }
                p    += (size_t)w;
                left -= (size_t)w;
            }
        }
    }
}

int
ssh_scp_upload(ssh_sess_t *sess, const char *local_path,
               const char *remote_path, mode_t mode)
{
    LIBSSH2_CHANNEL *ch;
    struct stat st;
    int fd = -1;
    int ok = -1;

    if (!sess || !sess->session || !local_path || !remote_path) {
        log_error("path_a_ssh: ssh_scp_upload: invalid arguments");
        return -1;
    }
    if (stat(local_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        log_error("path_a_ssh: cannot stat regular file '%s'", local_path);
        return -1;
    }
#ifdef _WIN32
    fd = _open(local_path, _O_RDONLY | _O_BINARY);
#else
    fd = open(local_path, O_RDONLY);
#endif
    if (fd < 0) {
        log_error("path_a_ssh: open('%s') failed: %s",
                  local_path, strerror(errno));
        return -1;
    }

    ch = libssh2_scp_send64(sess->session, remote_path, (int)(mode & 0777),
                            (libssh2_int64_t)st.st_size, 0, 0);
    if (!ch) {
        log_error("path_a_ssh: scp_send64('%s') failed", remote_path);
#ifdef _WIN32
        _close(fd);
#else
        close(fd);
#endif
        return -1;
    }

    ok = ssh_scp_stream(ch, fd);

    libssh2_channel_send_eof(ch);
    libssh2_channel_wait_eof(ch);
    libssh2_channel_wait_closed(ch);
    libssh2_channel_free(ch);
#ifdef _WIN32
    _close(fd);
#else
    close(fd);
#endif
    return ok;
}

void
ssh_close(ssh_sess_t *sess)
{
    if (!sess)
        return;
    if (sess->session) {
        libssh2_session_disconnect(sess->session, "goodbye");
        libssh2_session_free(sess->session);
    }
    if (sess->sock != SSH_INVALID_SOCK)
        ssh_close_sock(sess->sock);
    free(sess);
    ssh_global_exit();
}
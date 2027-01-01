// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#define _POSIX_C_SOURCE 200809L

#include "tls_boringssl.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/mem.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

static const char *const APEX_CA_DIR = "/apex/com.android.conscrypt/cacerts";
static const char *const CARRIER_CA_DIR = "/vendor/etc/ipsec/ipsec.d/carrier_cacerts";
static const char *const VENDOR_CA_DIR = "/vendor/etc/security/cacerts";
static const char *const SYSTEM_CA_DIR = "/system/etc/security/cacerts";

#define HTTP_FRAMING_NEED_MORE 0
#define HTTP_FRAMING_COMPLETE 1
#define HTTP_FRAMING_CLOSE_DELIMITED 2
#define MAX_INTERIM_RESPONSES 16
#define MAX_CERT_FILE_BYTES 65536L

typedef int (*set_network_for_socket_fn)(unsigned int netid, int fd);
typedef int (*getaddrinfo_for_network_fn)(
    unsigned int netid,
    const char *node,
    const char *service,
    const struct addrinfo *hints,
    struct addrinfo **res);

static pthread_once_t g_netd_once = PTHREAD_ONCE_INIT;
static set_network_for_socket_fn g_set_network_for_socket = NULL;
static getaddrinfo_for_network_fn g_getaddrinfo_for_network = NULL;

static void init_netd_symbols(void) {
    void *netd_handle = dlopen("libnetd_client.so", RTLD_LAZY);
    if (netd_handle != NULL) {
        void *sym = dlsym(netd_handle, "setNetworkForSocket");
        if (sym != NULL) {
            memcpy(&g_set_network_for_socket, &sym, sizeof(g_set_network_for_socket));
        }
        void *dns_sym = dlsym(netd_handle, "android_getaddrinfofornetwork");
        if (dns_sym != NULL) {
            memcpy(&g_getaddrinfo_for_network, &dns_sym, sizeof(g_getaddrinfo_for_network));
        }
    }
    if (g_getaddrinfo_for_network == NULL) {
        void *self_handle = dlopen(NULL, RTLD_LAZY);
        if (self_handle != NULL) {
            void *dns_sym = dlsym(self_handle, "android_getaddrinfofornetwork");
            if (dns_sym != NULL) {
                memcpy(&g_getaddrinfo_for_network, &dns_sym, sizeof(g_getaddrinfo_for_network));
            }
        }
    }
}

static int64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static int remaining_ms(int64_t deadline_ms) {
    int64_t now = monotonic_ms();
    if (now >= deadline_ms) {
        return 0;
    }
    int64_t diff = deadline_ms - now;
    if (diff > 2147483647LL) {
        return 2147483647;
    }
    return (int)diff;
}

static int wait_fd(int fd, short events, int64_t deadline_ms) {
    for (;;) {
        int timeout = remaining_ms(deadline_ms);
        if (timeout <= 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, timeout);
        if (rc > 0) {
            return 0;
        }
        if (rc == 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        if (errno != EINTR) {
            return -1;
        }
    }
}

static int is_ip_literal(const char *host) {
    struct in_addr v4;
    struct in6_addr v6;
    if (inet_pton(AF_INET, host, &v4) == 1) {
        return 1;
    }
    if (inet_pton(AF_INET6, host, &v6) == 1) {
        return 1;
    }
    return 0;
}

static int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return -1;
    }
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void bind_socket_network(int fd, uint32_t netid) {
    if (netid == 0) {
        return;
    }
    if (g_set_network_for_socket != NULL && g_set_network_for_socket(netid, fd) == 0) {
        return;
    }
#ifdef SO_MARK
    uint32_t fwmark = (netid & 0xffffU) | (1U << 16);
    int mark = (int)fwmark;
    (void)setsockopt(fd, SOL_SOCKET, SO_MARK, &mark, (socklen_t)sizeof(mark));
#else
    (void)fd;
#endif
}

static int is_allowed_ipv4_bytes(const uint8_t b[4], uint32_t netid) {
    if (b[0] == 0 || b[0] == 127 || (b[0] & 0xf0) == 0xe0) {
        return 0;
    }
    if (b[0] == 255 && b[1] == 255 && b[2] == 255 && b[3] == 255) {
        return 0;
    }
    if (b[0] == 169 && b[1] == 254) {
        return 0;
    }
    if (netid == 0) {
        if (b[0] == 10 || (b[0] == 172 && (b[1] & 0xf0) == 16) ||
            (b[0] == 192 && b[1] == 168)) {
            return 0;
        }
    }
    return 1;
}

static int is_allowed_xcap_sockaddr(const struct sockaddr *sa, uint32_t netid) {
    if (sa == NULL) {
        return 0;
    }
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)sa;
        uint8_t b[4];
        memcpy(b, &v4->sin_addr.s_addr, 4);
        return is_allowed_ipv4_bytes(b, netid);
    }
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)sa;
        const uint8_t *b = v6->sin6_addr.s6_addr;
        static const uint8_t V4_MAPPED_PREFIX[12] = {
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff
        };
        if (memcmp(b, V4_MAPPED_PREFIX, 12) == 0) {
            return is_allowed_ipv4_bytes(b + 12, netid);
        }
        int all_zero = 1;
        for (int i = 0; i < 16; ++i) {
            if (b[i] != 0) {
                all_zero = 0;
                break;
            }
        }
        if (all_zero) {
            return 0;
        }
        int is_loopback = 1;
        for (int i = 0; i < 15; ++i) {
            if (b[i] != 0) {
                is_loopback = 0;
                break;
            }
        }
        if (is_loopback && b[15] == 1) {
            return 0;
        }
        if (b[0] == 0xff) {
            return 0;
        }
        if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) {
            return 0;
        }
        if (netid == 0 && (b[0] & 0xfe) == 0xfc) {
            return 0;
        }
        return 1;
    }
    return 0;
}

static int connect_tcp(
    const char *host,
    uint16_t port,
    uint32_t netid,
    uint8_t ip_select,
    int64_t deadline_ms,
    uint32_t *out_err) {
    pthread_once(&g_netd_once, init_netd_symbols);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    if (ip_select == MINDONE_TLS_IP_V4) {
        hints.ai_family = AF_INET;
    } else if (ip_select == MINDONE_TLS_IP_V6) {
        hints.ai_family = AF_INET6;
    } else {
        hints.ai_family = AF_UNSPEC;
    }

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo *res = NULL;
    int gai_rc = 0;
    if (netid != 0 && g_getaddrinfo_for_network != NULL) {
        gai_rc = g_getaddrinfo_for_network(netid, host, port_str, &hints, &res);
    } else {
        gai_rc = getaddrinfo(host, port_str, &hints, &res);
    }
    if (gai_rc != 0 || res == NULL) {
        *out_err = MINDONE_TLS_ERR_RESOLVE;
        return -1;
    }

    size_t remaining_addrs = 0;
    for (struct addrinfo *it = res; it != NULL; it = it->ai_next) {
        ++remaining_addrs;
    }

    int connected_fd = -1;
    uint32_t last_err = MINDONE_TLS_ERR_CONNECT;

    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next, --remaining_addrs) {
        if (!is_allowed_xcap_sockaddr(ai->ai_addr, netid)) {
            continue;
        }
        int rem_total = remaining_ms(deadline_ms);
        if (rem_total <= 0) {
            last_err = MINDONE_TLS_ERR_TIMEOUT;
            break;
        }
        int slice_ms = rem_total / (int)(remaining_addrs > 0 ? remaining_addrs : 1);
        if (slice_ms < 1) {
            slice_ms = 1;
        }
        int64_t attempt_deadline = monotonic_ms() + (int64_t)slice_ms;
        if (attempt_deadline > deadline_ms) {
            attempt_deadline = deadline_ms;
        }

        int sock_type = ai->ai_socktype;
#ifdef SOCK_CLOEXEC
        sock_type |= SOCK_CLOEXEC;
#endif
        int fd = socket(ai->ai_family, sock_type, ai->ai_protocol);
        if (fd < 0) {
            continue;
        }
#ifndef SOCK_CLOEXEC
        (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif

        if (set_nonblocking(fd) != 0) {
            close(fd);
            continue;
        }

        bind_socket_network(fd, netid);

        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) {
            connected_fd = fd;
            break;
        }
        if (errno == EINPROGRESS) {
            if (wait_fd(fd, POLLOUT, attempt_deadline) == 0) {
                int so_err = 0;
                socklen_t so_len = (socklen_t)sizeof(so_err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) == 0 && so_err == 0) {
                    connected_fd = fd;
                    break;
                }
            } else if (errno == ETIMEDOUT) {
                last_err = MINDONE_TLS_ERR_TIMEOUT;
            }
        }
        close(fd);
    }

    freeaddrinfo(res);
    if (connected_fd < 0) {
        *out_err = last_err;
    }
    return connected_fd;
}

static int ascii_tolower(int c) {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A' + 'a';
    }
    return c;
}

static int has_cert_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (dot == NULL) {
        return 0;
    }
    static const char *const EXTS[] = {".der", ".cer", ".crt", ".pem"};
    for (size_t i = 0; i < sizeof(EXTS) / sizeof(EXTS[0]); ++i) {
        const char *a = dot;
        const char *b = EXTS[i];
        while (*a != '\0' && *b != '\0' &&
               ascii_tolower((unsigned char)*a) == (unsigned char)*b) {
            ++a;
            ++b;
        }
        if (*a == '\0' && *b == '\0') {
            return 1;
        }
    }
    return 0;
}

static int add_cert_to_store(X509_STORE *store, X509 *cert) {
    if (X509_STORE_add_cert(store, cert) == 1) {
        return 1;
    }
    unsigned long err = ERR_peek_last_error();
    ERR_clear_error();
    if (ERR_GET_REASON(err) == X509_R_CERT_ALREADY_IN_HASH_TABLE) {
        return 1;
    }
    return 0;
}

static int load_cert_file(X509_STORE *store, const char *path) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return 0;
    }
    int added = 0;
    for (;;) {
        X509 *cert = PEM_read_X509(fp, NULL, NULL, NULL);
        if (cert == NULL) {
            ERR_clear_error();
            break;
        }
        if (add_cert_to_store(store, cert)) {
            added = 1;
        }
        X509_free(cert);
    }

    if (!added) {
        if (fseek(fp, 0, SEEK_END) == 0) {
            long sz = ftell(fp);
            if (sz > 0 && sz <= MAX_CERT_FILE_BYTES && fseek(fp, 0, SEEK_SET) == 0) {
                unsigned char *buf = (unsigned char *)malloc((size_t)sz);
                if (buf != NULL) {
                    size_t n = fread(buf, 1, (size_t)sz, fp);
                    if (n == (size_t)sz) {
                        const unsigned char *p = buf;
                        X509 *cert = d2i_X509(NULL, &p, (long)n);
                        if (cert != NULL) {
                            if (add_cert_to_store(store, cert)) {
                                added = 1;
                            }
                            X509_free(cert);
                        } else {
                            ERR_clear_error();
                        }
                    }
                    free(buf);
                }
            }
        }
    }

    fclose(fp);
    return added;
}

static int load_carrier_ca_files(SSL_CTX *ctx, const char *dir_path) {
    X509_STORE *store = SSL_CTX_get_cert_store(ctx);
    if (store == NULL) {
        return 0;
    }
    DIR *dir = opendir(dir_path);
    if (dir == NULL) {
        return 0;
    }
    int loaded = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        if (!has_cert_ext(ent->d_name)) {
            continue;
        }
        char full[512];
        int n = snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) {
            continue;
        }
        if (load_cert_file(store, full)) {
            loaded = 1;
        }
    }
    closedir(dir);
    return loaded;
}

static void load_trust_dirs(SSL_CTX *ctx) {
    int loaded = 0;
    if (load_carrier_ca_files(ctx, CARRIER_CA_DIR)) {
        loaded = 1;
    }
    if (SSL_CTX_load_verify_locations(ctx, NULL, CARRIER_CA_DIR) == 1) {
        loaded = 1;
    }
    if (SSL_CTX_load_verify_locations(ctx, NULL, APEX_CA_DIR) == 1) {
        loaded = 1;
    }
    if (SSL_CTX_load_verify_locations(ctx, NULL, VENDOR_CA_DIR) == 1) {
        loaded = 1;
    }
    if (SSL_CTX_load_verify_locations(ctx, NULL, SYSTEM_CA_DIR) == 1) {
        loaded = 1;
    }
    if (!loaded) {
        (void)SSL_CTX_set_default_verify_paths(ctx);
    }
    ERR_clear_error();
}

static size_t find_subseq(const uint8_t *buf, size_t len, const char *pat, size_t pat_len) {
    if (pat_len == 0 || len < pat_len) {
        return (size_t)-1;
    }
    for (size_t i = 0; i <= len - pat_len; ++i) {
        if (memcmp(buf + i, pat, pat_len) == 0) {
            return i;
        }
    }
    return (size_t)-1;
}

static int ieq_slice(const uint8_t *buf, size_t len, const char *lit) {
    size_t lit_len = strlen(lit);
    if (len != lit_len) {
        return 0;
    }
    for (size_t i = 0; i < len; ++i) {
        if (ascii_tolower(buf[i]) != ascii_tolower((unsigned char)lit[i])) {
            return 0;
        }
    }
    return 1;
}

static int inspect_chunked_complete(const uint8_t *buf, size_t len) {
    size_t pos = 0;
    for (;;) {
        size_t rel = find_subseq(buf + pos, len - pos, "\r\n", 2);
        if (rel == (size_t)-1) {
            return HTTP_FRAMING_NEED_MORE;
        }
        size_t hex_end = rel;
        for (size_t i = 0; i < rel; ++i) {
            if (buf[pos + i] == ';') {
                hex_end = i;
                break;
            }
        }
        size_t hs = 0;
        while (hs < hex_end && (buf[pos + hs] == ' ' || buf[pos + hs] == '\t')) {
            ++hs;
        }
        while (hex_end > hs && (buf[pos + hex_end - 1] == ' ' || buf[pos + hex_end - 1] == '\t')) {
            --hex_end;
        }
        if (hs == hex_end) {
            return HTTP_FRAMING_COMPLETE;
        }
        size_t chunk_len = 0;
        for (size_t i = hs; i < hex_end; ++i) {
            uint8_t c = buf[pos + i];
            size_t digit = 0;
            if (c >= '0' && c <= '9') {
                digit = (size_t)(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                digit = (size_t)(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                digit = (size_t)(c - 'A' + 10);
            } else {
                return HTTP_FRAMING_COMPLETE;
            }
            if (chunk_len > (((size_t)-1) >> 4)) {
                return HTTP_FRAMING_COMPLETE;
            }
            chunk_len = (chunk_len << 4) | digit;
        }
        pos += rel + 2;

        if (chunk_len == 0) {
            for (;;) {
                if (len - pos >= 2 && buf[pos] == '\r' && buf[pos + 1] == '\n') {
                    return HTTP_FRAMING_COMPLETE;
                }
                size_t tr = find_subseq(buf + pos, len - pos, "\r\n", 2);
                if (tr == (size_t)-1) {
                    return HTTP_FRAMING_NEED_MORE;
                }
                if (tr == 0) {
                    return HTTP_FRAMING_COMPLETE;
                }
                pos += tr + 2;
            }
        }

        if (chunk_len > len - pos || (len - pos - chunk_len) < 2) {
            return HTTP_FRAMING_NEED_MORE;
        }
        if (buf[pos + chunk_len] != '\r' || buf[pos + chunk_len + 1] != '\n') {
            return HTTP_FRAMING_COMPLETE;
        }
        pos += chunk_len + 2;
    }
}

static int inspect_http_framing(const uint8_t *buf, size_t len) {
    size_t offset = 0;
    for (int interim = 0; interim < MAX_INTERIM_RESPONSES; ++interim) {
        size_t rel_end = find_subseq(buf + offset, len - offset, "\r\n\r\n", 4);
        if (rel_end == (size_t)-1) {
            return HTTP_FRAMING_NEED_MORE;
        }
        const uint8_t *hdr = buf + offset;
        size_t status_end = find_subseq(hdr, rel_end, "\r\n", 2);
        size_t status_len = (status_end == (size_t)-1) ? rel_end : status_end;
        if (status_len < 12 || memcmp(hdr, "HTTP/1.", 7) != 0 ||
            (hdr[7] != '0' && hdr[7] != '1') || hdr[8] != ' ' ||
            hdr[9] < '0' || hdr[9] > '9' ||
            hdr[10] < '0' || hdr[10] > '9' ||
            hdr[11] < '0' || hdr[11] > '9') {
            return HTTP_FRAMING_COMPLETE;
        }
        int status = (hdr[9] - '0') * 100 + (hdr[10] - '0') * 10 + (hdr[11] - '0');
        if (status >= 100 && status < 200 && status != 101) {
            offset += rel_end + 4;
            continue;
        }
        if (status == 101 || status == 204 || status == 304) {
            return HTTP_FRAMING_COMPLETE;
        }

        int has_cl = 0;
        uint64_t content_length = 0;
        int has_te = 0;
        int is_chunked = 0;
        int te_count = 0;

        if (status_end != (size_t)-1) {
            size_t line_pos = status_end + 2;
            while (line_pos < rel_end) {
                size_t next_crlf = find_subseq(hdr + line_pos, rel_end - line_pos, "\r\n", 2);
                size_t line_len = (next_crlf == (size_t)-1) ? (rel_end - line_pos) : next_crlf;
                const uint8_t *line = hdr + line_pos;
                const uint8_t *colon = (const uint8_t *)memchr(line, ':', line_len);
                if (colon == NULL) {
                    return HTTP_FRAMING_COMPLETE;
                }
                size_t name_len = (size_t)(colon - line);
                if (name_len == 0) {
                    return HTTP_FRAMING_COMPLETE;
                }
                for (size_t i = 0; i < name_len; ++i) {
                    if (line[i] == ' ' || line[i] == '\t') {
                        return HTTP_FRAMING_COMPLETE;
                    }
                }
                {
                    const uint8_t *val = colon + 1;
                    size_t val_len = line_len - name_len - 1;
                    while (val_len > 0 && (*val == ' ' || *val == '\t')) {
                        ++val;
                        --val_len;
                    }
                    while (val_len > 0 && (val[val_len - 1] == ' ' || val[val_len - 1] == '\t')) {
                        --val_len;
                    }
                    if (ieq_slice(line, name_len, "content-length")) {
                        if (val_len == 0) {
                            return HTTP_FRAMING_COMPLETE;
                        }
                        uint64_t parsed = 0;
                        for (size_t i = 0; i < val_len; ++i) {
                            if (val[i] < '0' || val[i] > '9') {
                                return HTTP_FRAMING_COMPLETE;
                            }
                            if (parsed > (UINT64_MAX - 9U) / 10U) {
                                return HTTP_FRAMING_COMPLETE;
                            }
                            parsed = parsed * 10U + (uint64_t)(val[i] - '0');
                        }
                        if (has_cl && content_length != parsed) {
                            return HTTP_FRAMING_COMPLETE;
                        }
                        has_cl = 1;
                        content_length = parsed;
                    } else if (ieq_slice(line, name_len, "transfer-encoding")) {
                        has_te = 1;
                        ++te_count;
                        if (te_count == 1 && ieq_slice(val, val_len, "chunked")) {
                            is_chunked = 1;
                        } else {
                            is_chunked = 0;
                        }
                    }
                }
                if (next_crlf == (size_t)-1) {
                    break;
                }
                line_pos += next_crlf + 2;
            }
        }

        size_t body_start = offset + rel_end + 4;
        size_t body_avail = len - body_start;
        if (has_te && has_cl) {
            return HTTP_FRAMING_COMPLETE;
        }
        if (has_te) {
            if (!is_chunked) {
                return HTTP_FRAMING_COMPLETE;
            }
            return inspect_chunked_complete(buf + body_start, body_avail);
        }
        if (has_cl) {
            if ((uint64_t)body_avail >= content_length) {
                return HTTP_FRAMING_COMPLETE;
            }
            return HTTP_FRAMING_NEED_MORE;
        }
        return HTTP_FRAMING_CLOSE_DELIMITED;
    }
    return HTTP_FRAMING_COMPLETE;
}

static int drive_ssl_step(SSL *ssl, int fd, int ret, int64_t deadline_ms, uint32_t *out_err) {
    int ssl_err = SSL_get_error(ssl, ret);
    if (ssl_err == SSL_ERROR_WANT_READ) {
        if (wait_fd(fd, POLLIN, deadline_ms) == 0) {
            return 1;
        }
        *out_err = (errno == ETIMEDOUT) ? MINDONE_TLS_ERR_TIMEOUT : MINDONE_TLS_ERR_HANDSHAKE;
        return -1;
    }
    if (ssl_err == SSL_ERROR_WANT_WRITE) {
        if (wait_fd(fd, POLLOUT, deadline_ms) == 0) {
            return 1;
        }
        *out_err = (errno == ETIMEDOUT) ? MINDONE_TLS_ERR_TIMEOUT : MINDONE_TLS_ERR_HANDSHAKE;
        return -1;
    }
    return 0;
}

static void capture_tls_metadata(SSL *ssl, uint8_t is_gba, struct mindone_tls_response *resp) {
    const SSL_CIPHER *cipher = SSL_get_current_cipher(ssl);
    if (cipher != NULL) {
        resp->tls_cipher_id = SSL_CIPHER_get_id(cipher) & 0xffffU;
    }

    size_t rand_len = SSL_get_client_random(ssl, resp->client_random, sizeof(resp->client_random));
    if (rand_len > sizeof(resp->client_random)) {
        rand_len = sizeof(resp->client_random);
    }
    resp->client_random_len = (uint32_t)rand_len;

    const SSL_SESSION *session = SSL_get_session(ssl);
    if (session != NULL) {
        unsigned int sid_len = 0;
        const uint8_t *sid = SSL_SESSION_get_id(session, &sid_len);
        if (sid != NULL && sid_len > 0) {
            if (sid_len > sizeof(resp->session_id)) {
                sid_len = (unsigned int)sizeof(resp->session_id);
            }
            memcpy(resp->session_id, sid, sid_len);
            resp->session_id_len = sid_len;
        }
        if (is_gba != 0) {
            size_t mk_len = SSL_SESSION_get_master_key(
                session,
                resp->master_key,
                sizeof(resp->master_key));
            if (mk_len > sizeof(resp->master_key)) {
                mk_len = sizeof(resp->master_key);
            }
            resp->master_key_len = (uint32_t)mk_len;
        }
    }
}

int mindone_xcap_tls_exchange(
    const struct mindone_tls_request *req,
    struct mindone_tls_response *resp) {
    if (req == NULL || resp == NULL || req->host == NULL || req->host[0] == '\0' ||
        req->request_buf == NULL || req->request_len == 0 ||
        resp->response_buf == NULL || resp->response_cap == 0) {
        if (resp != NULL) {
            resp->error_code = MINDONE_TLS_ERR_INTERNAL;
        }
        return MINDONE_TLS_ERR_INTERNAL;
    }

    resp->response_len = 0;
    resp->error_code = MINDONE_TLS_OK;
    resp->tls_cipher_id = 0;
    resp->master_key_len = 0;
    resp->session_id_len = 0;
    resp->client_random_len = 0;
    memset(resp->master_key, 0, sizeof(resp->master_key));
    memset(resp->session_id, 0, sizeof(resp->session_id));
    memset(resp->client_random, 0, sizeof(resp->client_random));

    uint32_t timeout_ms = req->timeout_ms > 0 ? req->timeout_ms : 30000U;
    int64_t deadline_ms = monotonic_ms() + (int64_t)timeout_ms;

    uint32_t err_code = MINDONE_TLS_OK;
    int fd = connect_tcp(req->host, req->port, req->netid, req->ip_select, deadline_ms, &err_code);
    if (fd < 0) {
        resp->error_code = err_code;
        return (int)err_code;
    }

    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (ctx == NULL) {
        close(fd);
        resp->error_code = MINDONE_TLS_ERR_INTERNAL;
        return MINDONE_TLS_ERR_INTERNAL;
    }

    if (SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) != 1) {
        SSL_CTX_free(ctx);
        close(fd);
        resp->error_code = MINDONE_TLS_ERR_INTERNAL;
        return MINDONE_TLS_ERR_INTERNAL;
    }

    if (req->is_gba != 0) {
        if (SSL_CTX_set_max_proto_version(ctx, TLS1_2_VERSION) != 1) {
            SSL_CTX_free(ctx);
            close(fd);
            resp->error_code = MINDONE_TLS_ERR_INTERNAL;
            return MINDONE_TLS_ERR_INTERNAL;
        }
    }

    (void)req->always_trust;
    load_trust_dirs(ctx);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);

    SSL *ssl = SSL_new(ctx);
    if (ssl == NULL) {
        SSL_CTX_free(ctx);
        close(fd);
        resp->error_code = MINDONE_TLS_ERR_INTERNAL;
        return MINDONE_TLS_ERR_INTERNAL;
    }

    int host_is_ip = is_ip_literal(req->host);
    if (!host_is_ip) {
        if (SSL_set_tlsext_host_name(ssl, req->host) != 1) {
            SSL_free(ssl);
            SSL_CTX_free(ctx);
            close(fd);
            resp->error_code = MINDONE_TLS_ERR_HANDSHAKE;
            return MINDONE_TLS_ERR_HANDSHAKE;
        }
    }

    X509_VERIFY_PARAM *param = SSL_get0_param(ssl);
    if (param == NULL) {
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        close(fd);
        resp->error_code = MINDONE_TLS_ERR_INTERNAL;
        return MINDONE_TLS_ERR_INTERNAL;
    }
    int set_ok = host_is_ip
        ? X509_VERIFY_PARAM_set1_ip_asc(param, req->host)
        : X509_VERIFY_PARAM_set1_host(param, req->host, strlen(req->host));
    if (set_ok != 1) {
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        close(fd);
        resp->error_code = MINDONE_TLS_ERR_PEER_VERIFY;
        return MINDONE_TLS_ERR_PEER_VERIFY;
    }

    if (SSL_set_fd(ssl, fd) != 1) {
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        close(fd);
        resp->error_code = MINDONE_TLS_ERR_INTERNAL;
        return MINDONE_TLS_ERR_INTERNAL;
    }

    for (;;) {
        int rc = SSL_connect(ssl);
        if (rc == 1) {
            break;
        }
        int step = drive_ssl_step(ssl, fd, rc, deadline_ms, &err_code);
        if (step > 0) {
            continue;
        }
        if (step == 0) {
            long verify_res = SSL_get_verify_result(ssl);
            if (verify_res != X509_V_OK) {
                err_code = MINDONE_TLS_ERR_PEER_VERIFY;
            } else {
                err_code = MINDONE_TLS_ERR_HANDSHAKE;
            }
        }
        OPENSSL_cleanse(resp->master_key, sizeof(resp->master_key));
        resp->master_key_len = 0;
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        close(fd);
        resp->error_code = err_code;
        return (int)err_code;
    }

    capture_tls_metadata(ssl, req->is_gba, resp);

    size_t sent = 0;
    while (sent < req->request_len) {
        size_t chunk = req->request_len - sent;
        if (chunk > 16384U) {
            chunk = 16384U;
        }
        int rc = SSL_write(ssl, req->request_buf + sent, (int)chunk);
        if (rc > 0) {
            sent += (size_t)rc;
            continue;
        }
        int step = drive_ssl_step(ssl, fd, rc, deadline_ms, &err_code);
        if (step > 0) {
            continue;
        }
        if (step == 0) {
            err_code = MINDONE_TLS_ERR_SEND;
        }
        OPENSSL_cleanse(resp->master_key, sizeof(resp->master_key));
        resp->master_key_len = 0;
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        close(fd);
        resp->error_code = err_code;
        return (int)err_code;
    }

    size_t total_read = 0;
    int framing = HTTP_FRAMING_NEED_MORE;
    for (;;) {
        int rc = 0;
        if (total_read == resp->response_cap) {
            uint8_t probe = 0;
            rc = SSL_read(ssl, &probe, 1);
            if (rc > 0) {
                err_code = MINDONE_TLS_ERR_WRITE_OVERFLOW;
                break;
            }
        } else {
            size_t space = resp->response_cap - total_read;
            if (space > 16384U) {
                space = 16384U;
            }
            rc = SSL_read(ssl, resp->response_buf + total_read, (int)space);
            if (rc > 0) {
                total_read += (size_t)rc;
                framing = inspect_http_framing(resp->response_buf, total_read);
                if (framing == HTTP_FRAMING_COMPLETE) {
                    err_code = MINDONE_TLS_OK;
                    break;
                }
                continue;
            }
        }

        int ssl_err = SSL_get_error(ssl, rc);
        if (ssl_err == SSL_ERROR_ZERO_RETURN) {
            err_code = MINDONE_TLS_OK;
            break;
        }
        if (ssl_err == SSL_ERROR_SYSCALL && rc == 0 && errno == 0) {
            if (framing == HTTP_FRAMING_COMPLETE) {
                err_code = MINDONE_TLS_OK;
            } else {
                err_code = MINDONE_TLS_ERR_RECV;
            }
            break;
        }
        int step = drive_ssl_step(ssl, fd, rc, deadline_ms, &err_code);
        if (step > 0) {
            continue;
        }
        if (step == 0) {
            err_code = MINDONE_TLS_ERR_RECV;
        }
        break;
    }

    resp->response_len = total_read;
    resp->error_code = err_code;
    if (err_code != MINDONE_TLS_OK) {
        OPENSSL_cleanse(resp->master_key, sizeof(resp->master_key));
        resp->master_key_len = 0;
    }
    (void)SSL_shutdown(ssl);
    SSL_free(ssl);
    SSL_CTX_free(ctx);
    close(fd);
    return (int)err_code;
}

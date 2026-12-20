#include "runtime64.h"
#include "win64_abi.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static void w_net_ret0(CPU64 *c, void *ud)    { (void)ud; c->rax = 0; }
static void w_net_ret1(CPU64 *c, void *ud)    { (void)ud; c->rax = 1; }
static void w_net_ret_inv(CPU64 *c, void *ud) { (void)ud; c->rax = ~0ULL; }
static void w_net_ret_err2(CPU64 *c, void *ud){ (void)ud; c->rax = 2; }

/* ---- Winsock2 (ws2_32.dll) POSIX socket bridge ---- */
static _Thread_local int g_wsa_err = 0;
static void win_to_bsd_sa(const uint8_t *wsa, int len, struct sockaddr_storage *out) {
    memset(out, 0, sizeof(*out));
    if (!wsa || len < 2) return;
    if (len > (int)sizeof(*out)) len = (int)sizeof(*out);
    memcpy(out, wsa, (size_t)len);
    uint16_t fam = (uint16_t)wsa[0] | ((uint16_t)wsa[1] << 8);
    ((struct sockaddr *)out)->sa_len = (uint8_t)len;
    ((struct sockaddr *)out)->sa_family = (sa_family_t)(fam == 23 ? AF_INET6 : fam);
}
static void bsd_to_win_sa(const struct sockaddr_storage *in, socklen_t len, uint8_t *wsa) {
    if (!wsa || !len) return;
    memcpy(wsa, in, (size_t)len);
    sa_family_t fam = ((const struct sockaddr *)in)->sa_family;
    uint16_t wfam = (fam == AF_INET6) ? 23 : (uint16_t)fam;
    wsa[0] = (uint8_t)(wfam & 0xFF);
    wsa[1] = (uint8_t)(wfam >> 8);
}
static int posix_to_wsa_err(int e) {
    if (e == EAGAIN || e == EWOULDBLOCK) return 10035;
    if (e == EINPROGRESS) return 10036;
    if (e == EADDRINUSE) return 10048;
    if (e == ECONNREFUSED) return 10061;
    return 10000 + e;
}
static void w_wsa_socket(CPU64 *c, void *ud) {
    (void)ud;
    int af = ((int)c->rcx == 23) ? AF_INET6 : (int)c->rcx;
    int fd = socket(af, (int)c->rdx, (int)c->r8);
    if (fd < 0) { g_wsa_err = posix_to_wsa_err(errno); c->rax = (uint64_t)-1LL; return; }
    c->rax = (uint64_t)fd;
}
static void w_wsa_closesocket(CPU64 *c, void *ud) { (void)ud; c->rax = (close((int)c->rcx) == 0) ? 0 : (uint64_t)-1LL; }
static void w_wsa_bind(CPU64 *c, void *ud) {
    (void)ud;
    struct sockaddr_storage ss;
    int len = (int)c->r8;
    win_to_bsd_sa((const uint8_t *)(uintptr_t)c->rdx, len, &ss);
    int r = bind((int)c->rcx, (struct sockaddr *)&ss, (socklen_t)len);
    if (r < 0) g_wsa_err = posix_to_wsa_err(errno);
    c->rax = (uint64_t)(int64_t)r;
}
static void w_wsa_listen(CPU64 *c, void *ud) { (void)ud; c->rax = (uint64_t)(int64_t)listen((int)c->rcx, (int)c->rdx); }
static void w_wsa_accept(CPU64 *c, void *ud) {
    (void)ud;
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    int fd = accept((int)c->rcx, c->rdx ? (struct sockaddr *)&ss : NULL, c->r8 ? &sl : NULL);
    if (fd < 0) { g_wsa_err = posix_to_wsa_err(errno); c->rax = (uint64_t)-1LL; return; }
    if (c->rdx) bsd_to_win_sa(&ss, sl, (uint8_t *)(uintptr_t)c->rdx);
    if (c->r8) W32(c->r8, (uint32_t)sl);
    c->rax = (uint64_t)fd;
}
static void w_wsa_recv(CPU64 *c, void *ud) {
    (void)ud;
    ssize_t n = recv((int)c->rcx, (void *)(uintptr_t)c->rdx, (size_t)(int)c->r8, (int)c->r9);
    if (n < 0) g_wsa_err = posix_to_wsa_err(errno);
    c->rax = (uint64_t)(int64_t)n;
}
static void w_wsa_send(CPU64 *c, void *ud) {
    (void)ud;
    ssize_t n = send((int)c->rcx, (const void *)(uintptr_t)c->rdx, (size_t)(int)c->r8, (int)c->r9);
    if (n < 0) g_wsa_err = posix_to_wsa_err(errno);
    c->rax = (uint64_t)(int64_t)n;
}
static void w_wsa_recvfrom(CPU64 *c, void *ud) {
    (void)ud;
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    uint64_t from_p = win64_arg_i(c, 4), fromlen_p = win64_arg_i(c, 5);
    ssize_t n = recvfrom((int)c->rcx, (void *)(uintptr_t)c->rdx, (size_t)(int)c->r8, (int)c->r9,
                         from_p ? (struct sockaddr *)&ss : NULL, fromlen_p ? &sl : NULL);
    if (n < 0) { g_wsa_err = posix_to_wsa_err(errno); c->rax = (uint64_t)-1LL; return; }
    if (from_p) bsd_to_win_sa(&ss, sl, (uint8_t *)(uintptr_t)from_p);
    if (fromlen_p) W32(fromlen_p, (uint32_t)sl);
    c->rax = (uint64_t)(int64_t)n;
}
static void w_wsa_sendto(CPU64 *c, void *ud) {
    (void)ud;
    struct sockaddr_storage ss;
    uint64_t to_p = win64_arg_i(c, 4);
    int tolen = (int)win64_arg_i(c, 5);
    win_to_bsd_sa((const uint8_t *)(uintptr_t)to_p, tolen, &ss);
    ssize_t n = sendto((int)c->rcx, (const void *)(uintptr_t)c->rdx, (size_t)(int)c->r8, (int)c->r9,
                       to_p ? (struct sockaddr *)&ss : NULL, (socklen_t)tolen);
    if (n < 0) g_wsa_err = posix_to_wsa_err(errno);
    c->rax = (uint64_t)(int64_t)n;
}
static void w_wsa_setsockopt(CPU64 *c, void *ud) {
    (void)ud;
    int lvl = ((int)c->rdx == 0xFFFF) ? SOL_SOCKET : (int)c->rdx;
    int opt = (int)c->r8;
    if (lvl == SOL_SOCKET && opt == 0x0004) opt = SO_REUSEADDR;
    else if (lvl == SOL_SOCKET && opt == 0x0020) opt = SO_BROADCAST;
    else if (lvl == SOL_SOCKET && opt == 0x1001) opt = SO_SNDBUF;
    else if (lvl == SOL_SOCKET && opt == 0x1002) opt = SO_RCVBUF;
    int r = setsockopt((int)c->rcx, lvl, opt, (const void *)(uintptr_t)c->r9, (socklen_t)(int)win64_arg_i(c, 4));
    c->rax = (uint64_t)(int64_t)r;
}
static void w_wsa_htons(CPU64 *c, void *ud)     { (void)ud; c->rax = htons((uint16_t)c->rcx); }
static void w_wsa_ntohs(CPU64 *c, void *ud)     { (void)ud; c->rax = ntohs((uint16_t)c->rcx); }
static void w_wsa_inet_addr(CPU64 *c, void *ud) { (void)ud; c->rax = c->rcx ? (uint32_t)inet_addr((const char *)(uintptr_t)c->rcx) : 0xFFFFFFFFU; }
static void w_wsa_gethostname(CPU64 *c, void *ud) {
    (void)ud;
    c->rax = (c->rcx && gethostname((char *)(uintptr_t)c->rcx, (size_t)(int)c->rdx) == 0) ? 0 : (uint64_t)-1LL;
}
static void w_wsa_GetLastError(CPU64 *c, void *ud) { (void)ud; c->rax = (uint32_t)g_wsa_err; }
static void w_wsa_inet_pton(CPU64 *c, void *ud) {
    (void)ud;
    int af = ((int)c->rcx == 23) ? AF_INET6 : (int)c->rcx;
    c->rax = (uint64_t)(int64_t)inet_pton(af, (const char *)(uintptr_t)c->rdx, (void *)(uintptr_t)c->r8);
}
static void w_wsa_select(CPU64 *c, void *ud) { (void)ud; c->rax = 0; }
typedef struct {
    int32_t  ai_flags;
    int32_t  ai_family;
    int32_t  ai_socktype;
    int32_t  ai_protocol;
    uint64_t ai_addrlen;
    uint64_t ai_canonname;
    uint64_t ai_addr;
    uint64_t ai_next;
} WinAddrInfo64;

static void w_wsa_getaddrinfo(CPU64 *c, void *ud) {
    (void)ud;
    const char *node = (const char *)(uintptr_t)c->rcx;
    const char *service = (const char *)(uintptr_t)c->rdx;
    const WinAddrInfo64 *wh = (const WinAddrInfo64 *)(uintptr_t)c->r8;
    uint64_t res_va = c->r9;
    if (res_va) W64(res_va, 0);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    if (wh) {
        hints.ai_flags = wh->ai_flags;
        hints.ai_family = (wh->ai_family == 23) ? AF_INET6 : wh->ai_family;
        hints.ai_socktype = wh->ai_socktype;
        hints.ai_protocol = wh->ai_protocol;
    }
    int rc = getaddrinfo(node, service, wh ? &hints : NULL, &res);
    if (rc != 0 || !res) {
        g_wsa_err = 11001;
        c->rax = 11001;
        return;
    }
    WinAddrInfo64 *head = NULL, *tail = NULL;
    for (struct addrinfo *it = res; it; it = it->ai_next) {
        if (it->ai_family != AF_INET && it->ai_family != AF_INET6) continue;
        WinAddrInfo64 *wn = (WinAddrInfo64 *)calloc(1, sizeof(WinAddrInfo64));
        if (!wn) continue;
        wn->ai_flags = it->ai_flags;
        wn->ai_family = (it->ai_family == AF_INET6) ? 23 : AF_INET;
        wn->ai_socktype = it->ai_socktype;
        wn->ai_protocol = it->ai_protocol;
        if (it->ai_family == AF_INET) {
            uint8_t *sa = (uint8_t *)calloc(1, 16);
            if (sa) {
                const struct sockaddr_in *sin = (const struct sockaddr_in *)it->ai_addr;
                uint16_t fam = 2;
                memcpy(sa, &fam, 2);
                memcpy(sa + 2, &sin->sin_port, 2);
                memcpy(sa + 4, &sin->sin_addr, 4);
                wn->ai_addr = (uint64_t)(uintptr_t)sa;
                wn->ai_addrlen = 16;
            }
        } else {
            uint8_t *sa = (uint8_t *)calloc(1, 28);
            if (sa) {
                const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)it->ai_addr;
                uint16_t fam = 23;
                memcpy(sa, &fam, 2);
                memcpy(sa + 2, &sin6->sin6_port, 2);
                memcpy(sa + 4, &sin6->sin6_flowinfo, 4);
                memcpy(sa + 8, &sin6->sin6_addr, 16);
                memcpy(sa + 24, &sin6->sin6_scope_id, 4);
                wn->ai_addr = (uint64_t)(uintptr_t)sa;
                wn->ai_addrlen = 28;
            }
        }
        if (it->ai_canonname) wn->ai_canonname = (uint64_t)(uintptr_t)strdup(it->ai_canonname);
        if (!head) head = wn;
        else tail->ai_next = (uint64_t)(uintptr_t)wn;
        tail = wn;
    }
    freeaddrinfo(res);
    if (!head) {
        g_wsa_err = 11001;
        c->rax = 11001;
        return;
    }
    if (res_va) W64(res_va, (uint64_t)(uintptr_t)head);
    g_wsa_err = 0;
    c->rax = 0;
}
static void w_wsa_freeaddrinfo(CPU64 *c, void *ud) {
    (void)ud;
    WinAddrInfo64 *cur = (WinAddrInfo64 *)(uintptr_t)c->rcx;
    while (cur) {
        WinAddrInfo64 *next = (WinAddrInfo64 *)(uintptr_t)cur->ai_next;
        free((void *)(uintptr_t)cur->ai_addr);
        free((void *)(uintptr_t)cur->ai_canonname);
        free(cur);
        cur = next;
    }
}


static void w_wsa_htonl(CPU64 *c, void *ud) { (void)ud; c->rax = htonl((uint32_t)c->rcx); }
static void w_wsa_ntohl(CPU64 *c, void *ud) { (void)ud; c->rax = ntohl((uint32_t)c->rcx); }
static void w_wsa_SetLastError(CPU64 *c, void *ud) { (void)ud; g_wsa_err = (int)c->rcx; }
static void w_wsa_shutdown(CPU64 *c, void *ud) { (void)ud; c->rax = (uint64_t)(int64_t)shutdown((int)c->rcx, (int)c->rdx); }
static void w_wsa_getpeername(CPU64 *c, void *ud) {
    (void)ud;
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    int r = getpeername((int)c->rcx, (struct sockaddr *)&ss, &sl);
    if (r == 0) {
        if (c->rdx) bsd_to_win_sa(&ss, sl, (uint8_t *)(uintptr_t)c->rdx);
        if (c->r8) W32(c->r8, (uint32_t)sl);
    }
    c->rax = (uint64_t)(int64_t)r;
}
static void w_wsa_getsockopt(CPU64 *c, void *ud) {
    (void)ud;
    int lvl = ((int)c->rdx == 0xFFFF) ? SOL_SOCKET : (int)c->rdx;
    socklen_t sl = (socklen_t)(win64_arg_i(c, 4) ? R32(win64_arg_i(c, 4)) : 4);
    int r = getsockopt((int)c->rcx, lvl, (int)c->r8, (void *)(uintptr_t)c->r9, &sl);
    if (r == 0 && win64_arg_i(c, 4)) W32(win64_arg_i(c, 4), (uint32_t)sl);
    c->rax = (uint64_t)(int64_t)r;
}

/* Winsock1 extras (connect, ioctlsocket, gethostbyname) */
static void w_wsa_connect(CPU64 *c, void *ud) {
    (void)ud;
    struct sockaddr_storage ss;
    int len = (int)c->r8;
    win_to_bsd_sa((const uint8_t *)(uintptr_t)c->rdx, len, &ss);
    int r = connect((int)c->rcx, (struct sockaddr *)&ss, (socklen_t)len);
    if (r < 0) g_wsa_err = posix_to_wsa_err(errno);
    c->rax = (uint64_t)(int64_t)r;
}
static void w_wsa_ioctlsocket(CPU64 *c, void *ud) {
    (void)ud;
    int fd = (int)c->rcx;
    uint32_t cmd = (uint32_t)c->rdx;
    uint32_t arg = c->r8 ? R32(c->r8) : 0;
    if (cmd == 0x8004667EU /* FIONBIO */) {
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) fcntl(fd, F_SETFL, arg ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
        c->rax = 0;
    } else if (cmd == 0x4004667FU /* FIONREAD */) {
        int n = 0;
        ioctl(fd, FIONREAD, &n);
        if (c->r8) W32(c->r8, (uint32_t)n);
        c->rax = 0;
    } else c->rax = 0;
}
typedef struct {
    uint64_t h_name;
    uint64_t h_aliases;
    int16_t  h_addrtype;
    int16_t  h_length;
    uint32_t _pad;
    uint64_t h_addr_list;
} WinHostent64;

static __thread WinHostent64 tls_hostent;
static __thread char         tls_hostent_name[256];
static __thread uint32_t     tls_hostent_addrs[16];
static __thread uint64_t     tls_hostent_ptrs[17];
static __thread uint64_t     tls_hostent_aliases[1];

static void w_wsa_gethostbyname(CPU64 *c, void *ud) {
    (void)ud;
    const char *name = (const char *)(uintptr_t)c->rcx;
    if (!name || !*name) name = "localhost";
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(name, NULL, &hints, &res) != 0 || !res) {
        g_wsa_err = 11001;
        c->rax = 0;
        return;
    }
    int cnt = 0;
    for (struct addrinfo *it = res; it && cnt < 16; it = it->ai_next) {
        if (it->ai_family == AF_INET && it->ai_addr) {
            const struct sockaddr_in *sin = (const struct sockaddr_in *)it->ai_addr;
            memcpy(&tls_hostent_addrs[cnt], &sin->sin_addr, 4);
            tls_hostent_ptrs[cnt] = (uint64_t)(uintptr_t)&tls_hostent_addrs[cnt];
            cnt++;
        }
    }
    freeaddrinfo(res);
    if (cnt == 0) { g_wsa_err = 11001; c->rax = 0; return; }
    tls_hostent_ptrs[cnt] = 0;
    tls_hostent_aliases[0] = 0;
    snprintf(tls_hostent_name, sizeof(tls_hostent_name), "%s", name);
    tls_hostent.h_name = (uint64_t)(uintptr_t)tls_hostent_name;
    tls_hostent.h_aliases = (uint64_t)(uintptr_t)tls_hostent_aliases;
    tls_hostent.h_addrtype = 2; /* AF_INET */
    tls_hostent.h_length = 4;
    tls_hostent.h_addr_list = (uint64_t)(uintptr_t)tls_hostent_ptrs;
    g_wsa_err = 0;
    c->rax = (uint64_t)(uintptr_t)&tls_hostent;
}

static void w_wsa_getsockname(CPU64 *c, void *ud) {
    (void)ud;
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    int r = getsockname((int)c->rcx, (struct sockaddr *)&ss, &sl);
    if (r == 0) {
        if (c->rdx) bsd_to_win_sa(&ss, sl, (uint8_t *)(uintptr_t)c->rdx);
        if (c->r8) W32(c->r8, (uint32_t)sl);
    } else g_wsa_err = posix_to_wsa_err(errno);
    c->rax = (uint64_t)(int64_t)r;
}
static void w_wsa_fdisset(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t s = c->rcx, set = c->rdx;
    if (!set) { c->rax = 0; return; }
    uint32_t cnt = R32(set);
    if (cnt > 64) cnt = 64;
    for (uint32_t i = 0; i < cnt; i++) {
        if (R64(set + 8 + i * 8ULL) == s) { c->rax = 1; return; }
    }
    c->rax = 0;
}
static void w_wsa_getnameinfo(CPU64 *c, void *ud) {
    (void)ud;
    struct sockaddr_storage ss;
    int slen = (int)c->rdx;
    win_to_bsd_sa((const uint8_t *)(uintptr_t)c->rcx, slen, &ss);
    char *host = (char *)(uintptr_t)c->r8;
    uint32_t hlen = (uint32_t)c->r9;
    char *serv = (char *)(uintptr_t)win64_arg_i(c, 4);
    uint32_t svlen = (uint32_t)win64_arg_i(c, 5);
    int flags = (int)win64_arg_i(c, 6);
    int r = getnameinfo((const struct sockaddr *)&ss, (socklen_t)slen,
                        host, (socklen_t)hlen, serv, (socklen_t)svlen, flags);
    c->rax = (uint64_t)(int64_t)r;
}
static void w_wsa_inet_ntoa(CPU64 *c, void *ud) {
    (void)ud;
    static _Thread_local char buf[32];
    struct in_addr a;
    a.s_addr = (uint32_t)c->rcx;
    inet_ntop(AF_INET, &a, buf, sizeof(buf));
    c->rax = (uint64_t)(uintptr_t)buf;
}
static void w_wsa_getprotobyname(CPU64 *c, void *ud) {
    (void)ud;
    const char *name = (const char *)(uintptr_t)c->rcx;
    struct protoent *pe = name ? getprotobyname(name) : NULL;
    if (!pe) { c->rax = 0; return; }
    static _Thread_local struct { uint64_t p_name; uint64_t p_aliases; int16_t p_proto; int16_t pad[3]; } wpe;
    static _Thread_local char pname[32];
    static _Thread_local uint64_t aliases[1] = {0};
    snprintf(pname, sizeof(pname), "%s", pe->p_name ? pe->p_name : "");
    wpe.p_name = (uint64_t)(uintptr_t)pname;
    wpe.p_aliases = (uint64_t)(uintptr_t)aliases;
    wpe.p_proto = (int16_t)pe->p_proto;
    c->rax = (uint64_t)(uintptr_t)&wpe;
}
static void w_wsa_poll(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t fds_va = c->rcx;
    uint32_t nfds = (uint32_t)c->rdx;
    int timeout = (int)(int32_t)c->r8;
    if (!fds_va || nfds == 0) { c->rax = 0; return; }
    if (nfds > 256) nfds = 256;
    /* Win32 WSAPOLLFD (16 bytes): SOCKET fd (8B), SHORT events (2B), SHORT revents (2B), pad (4B) */
    struct pollfd pfds[256];
    for (uint32_t i = 0; i < nfds; i++) {
        uint64_t b = fds_va + (uint64_t)i * 16ULL;
        pfds[i].fd = (int)R64(b);
        uint16_t we = R16(b + 8);
        short ev = 0;
        if (we & 0x0300) ev |= POLLIN;
        if (we & 0x0010) ev |= POLLOUT;
        if (we & 0x0200) ev |= POLLPRI;
        pfds[i].events = ev;
        pfds[i].revents = 0;
    }
    int r = poll(pfds, (nfds_t)nfds, timeout);
    if (r < 0) { g_wsa_err = posix_to_wsa_err(errno); c->rax = (uint64_t)-1LL; return; }
    for (uint32_t i = 0; i < nfds; i++) {
        uint64_t b = fds_va + (uint64_t)i * 16ULL;
        short rv = pfds[i].revents;
        uint16_t wr = 0;
        if (rv & POLLIN)  wr |= 0x0100;
        if (rv & POLLOUT) wr |= 0x0010;
        if (rv & POLLERR) wr |= 0x0001;
        if (rv & POLLHUP) wr |= 0x0002;
        if (rv & POLLNVAL) wr |= 0x0004;
        W16(b + 10, wr);
    }
    c->rax = (uint64_t)(int64_t)r;
}
static void w_wsa_ioctl(CPU64 *c, void *ud) {
    (void)ud;
    int fd = (int)c->rcx;
    uint32_t code = (uint32_t)c->rdx;
    uint64_t in_va = c->r8, out_va = win64_arg_i(c, 4), cb_va = win64_arg_i(c, 6);
    if (code == 0x8004667E /* FIONBIO */ && in_va) {
        int nb = R32(in_va) ? 1 : 0;
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl >= 0) fcntl(fd, F_SETFL, nb ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
        if (cb_va) W32(cb_va, 0);
        c->rax = 0; return;
    }
    if (code == 0x4004667F /* FIONREAD */ && out_va) {
        int avail = 0;
        ioctl(fd, FIONREAD, &avail);
        W32(out_va, (uint32_t)avail);
        if (cb_va) W32(cb_va, 4);
        c->rax = 0; return;
    }
    g_wsa_err = 10045; /* WSAEOPNOTSUPP */
    c->rax = (uint64_t)-1LL;
}
static void w_wsa_string_to_addr_common(CPU64 *c, const char *str) {
    int af = ((int)c->rdx == 23) ? AF_INET6 : (int)c->rdx;
    uint64_t sa_va = win64_arg_i(c, 3);
    uint64_t len_va = win64_arg_i(c, 4);
    if (!str || !sa_va || !len_va) { g_wsa_err = 10022; c->rax = (uint64_t)-1LL; return; }
    struct sockaddr_storage ss;
    memset(&ss, 0, sizeof(ss));
    if (af == AF_INET) {
        struct sockaddr_in *sin = (struct sockaddr_in *)&ss;
        sin->sin_family = AF_INET;
        if (inet_pton(AF_INET, str, &sin->sin_addr) != 1) { g_wsa_err = 10022; c->rax = (uint64_t)-1LL; return; }
        bsd_to_win_sa(&ss, sizeof(struct sockaddr_in), (uint8_t *)(uintptr_t)sa_va);
        W32(len_va, sizeof(struct sockaddr_in));
        c->rax = 0; return;
    }
    if (af == AF_INET6) {
        struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)&ss;
        sin6->sin6_family = AF_INET6;
        if (inet_pton(AF_INET6, str, &sin6->sin6_addr) != 1) { g_wsa_err = 10022; c->rax = (uint64_t)-1LL; return; }
        bsd_to_win_sa(&ss, sizeof(struct sockaddr_in6), (uint8_t *)(uintptr_t)sa_va);
        W32(len_va, sizeof(struct sockaddr_in6));
        c->rax = 0; return;
    }
    g_wsa_err = 10047;
    c->rax = (uint64_t)-1LL;
}
static void w_wsa_inet_ntop(CPU64 *c, void *ud) {
    (void)ud;
    int af = ((int)c->rcx == 23) ? AF_INET6 : (int)c->rcx;
    const void *src = (const void *)(uintptr_t)c->rdx;
    char *dst = (char *)(uintptr_t)c->r8;
    socklen_t sz = (socklen_t)c->r9;
    if (!src || !dst || sz == 0) { g_wsa_err = 10022; c->rax = 0; return; }
    const char *r = inet_ntop(af, src, dst, sz);
    if (!r) { g_wsa_err = posix_to_wsa_err(errno); c->rax = 0; return; }
    c->rax = (uint64_t)(uintptr_t)r;
}
static void w_wsa_getaddrinfo_w(CPU64 *c, void *ud) {
    (void)ud;
    char node_u8[512], svc_u8[128];
    const char *node = NULL, *svc = NULL;
    if (c->rcx) { win32_w16_to_u8((const uint16_t *)(uintptr_t)c->rcx, node_u8, sizeof(node_u8)); node = node_u8; }
    if (c->rdx) { win32_w16_to_u8((const uint16_t *)(uintptr_t)c->rdx, svc_u8, sizeof(svc_u8)); svc = svc_u8; }
    const WinAddrInfo64 *wh = (const WinAddrInfo64 *)(uintptr_t)c->r8;
    uint64_t res_va = c->r9;
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    if (wh) {
        hints.ai_flags = wh->ai_flags;
        hints.ai_family = (wh->ai_family == 23) ? AF_INET6 : wh->ai_family;
        hints.ai_socktype = wh->ai_socktype;
        hints.ai_protocol = wh->ai_protocol;
    }
    int rc = getaddrinfo(node, svc, wh ? &hints : NULL, &res);
    if (rc != 0 || !res) { g_wsa_err = 11001; c->rax = 11001; return; }
    WinAddrInfo64 *head = NULL, *tail = NULL;
    for (struct addrinfo *it = res; it; it = it->ai_next) {
        if (it->ai_family != AF_INET && it->ai_family != AF_INET6) continue;
        WinAddrInfo64 *wn = (WinAddrInfo64 *)calloc(1, sizeof(WinAddrInfo64));
        if (!wn) continue;
        wn->ai_flags = it->ai_flags;
        wn->ai_family = (it->ai_family == AF_INET6) ? 23 : AF_INET;
        wn->ai_socktype = it->ai_socktype;
        wn->ai_protocol = it->ai_protocol;
        if (it->ai_family == AF_INET) {
            uint8_t *sa = (uint8_t *)calloc(1, 16);
            if (sa) {
                const struct sockaddr_in *sin = (const struct sockaddr_in *)it->ai_addr;
                uint16_t fam = 2;
                memcpy(sa, &fam, 2); memcpy(sa + 2, &sin->sin_port, 2); memcpy(sa + 4, &sin->sin_addr, 4);
                wn->ai_addr = (uint64_t)(uintptr_t)sa; wn->ai_addrlen = 16;
            }
        } else {
            uint8_t *sa = (uint8_t *)calloc(1, 28);
            if (sa) {
                const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)it->ai_addr;
                uint16_t fam = 23;
                memcpy(sa, &fam, 2); memcpy(sa + 2, &sin6->sin6_port, 2);
                memcpy(sa + 4, &sin6->sin6_flowinfo, 4); memcpy(sa + 8, &sin6->sin6_addr, 16);
                memcpy(sa + 24, &sin6->sin6_scope_id, 4);
                wn->ai_addr = (uint64_t)(uintptr_t)sa; wn->ai_addrlen = 28;
            }
        }
        if (it->ai_canonname) {
            size_t cap = strlen(it->ai_canonname) + 2;
            uint16_t *wcanon = (uint16_t *)calloc(cap, sizeof(uint16_t));
            if (wcanon) { win32_u8_to_w16(it->ai_canonname, wcanon, cap); wn->ai_canonname = (uint64_t)(uintptr_t)wcanon; }
        }
        if (!head) head = wn; else tail->ai_next = (uint64_t)(uintptr_t)wn;
        tail = wn;
    }
    freeaddrinfo(res);
    if (!head) { g_wsa_err = 11001; c->rax = 11001; return; }
    if (res_va) W64(res_va, (uint64_t)(uintptr_t)head);
    g_wsa_err = 0;
    c->rax = 0;
}
static void w_wsa_getnameinfo_w(CPU64 *c, void *ud) {
    (void)ud;
    struct sockaddr_storage ss;
    int sl = (int)c->rdx;
    win_to_bsd_sa((const uint8_t *)(uintptr_t)c->rcx, sl, &ss);
    uint64_t host_va = c->r8, host_cap = c->r9;
    uint64_t serv_va = win64_arg_i(c, 4), serv_cap = win64_arg_i(c, 5);
    int flags = (int)win64_arg_i(c, 6);
    char host_u8[512], serv_u8[128];
    int r = getnameinfo((struct sockaddr *)&ss, (socklen_t)sl,
                        host_va ? host_u8 : NULL, host_va ? sizeof(host_u8) : 0,
                        serv_va ? serv_u8 : NULL, serv_va ? sizeof(serv_u8) : 0, flags);
    if (r != 0) { g_wsa_err = 11001; c->rax = 11001; return; }
    if (host_va && host_cap) win32_u8_to_w16(host_u8, (uint16_t *)(uintptr_t)host_va, (size_t)host_cap);
    if (serv_va && serv_cap) win32_u8_to_w16(serv_u8, (uint16_t *)(uintptr_t)serv_va, (size_t)serv_cap);
    c->rax = 0;
}
static void w_wsa_sendto_ex(CPU64 *c, void *ud) {
    (void)ud;
    int fd = (int)c->rcx;
    uint64_t bufs_va = c->rdx;
    uint32_t cnt = (uint32_t)c->r8;
    uint64_t sent_va = c->r9;
    int flags = (int)win64_arg_i(c, 4);
    uint64_t to_va = win64_arg_i(c, 5);
    int to_len = (int)win64_arg_i(c, 6);
    if (!bufs_va || cnt == 0) { c->rax = (uint64_t)-1LL; return; }
    /* Win64 WSABUF (16B): ULONG len (4B), pad (4B), CHAR* buf (8B) */
    uint32_t blen = R32(bufs_va);
    const void *bptr = (const void *)(uintptr_t)R64(bufs_va + 8);
    struct sockaddr_storage ss;
    ssize_t n;
    if (to_va && to_len > 0) {
        win_to_bsd_sa((const uint8_t *)(uintptr_t)to_va, to_len, &ss);
        n = sendto(fd, bptr, blen, flags, (struct sockaddr *)&ss, (socklen_t)to_len);
    } else {
        n = send(fd, bptr, blen, flags);
    }
    if (n < 0) { g_wsa_err = posix_to_wsa_err(errno); c->rax = (uint64_t)-1LL; return; }
    if (sent_va) W32(sent_va, (uint32_t)n);
    c->rax = 0;
}
static void w_wsa_recvfrom_ex(CPU64 *c, void *ud) {
    (void)ud;
    int fd = (int)c->rcx;
    uint64_t bufs_va = c->rdx;
    uint32_t cnt = (uint32_t)c->r8;
    uint64_t recvd_va = c->r9;
    uint64_t flags_va = win64_arg_i(c, 4);
    uint64_t from_va = win64_arg_i(c, 5);
    uint64_t fromlen_va = win64_arg_i(c, 6);
    if (!bufs_va || cnt == 0) { c->rax = (uint64_t)-1LL; return; }
    uint32_t blen = R32(bufs_va);
    void *bptr = (void *)(uintptr_t)R64(bufs_va + 8);
    int flags = flags_va ? (int)R32(flags_va) : 0;
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    ssize_t n = recvfrom(fd, bptr, blen, flags,
                         from_va ? (struct sockaddr *)&ss : NULL,
                         from_va ? &sl : NULL);
    if (n < 0) { g_wsa_err = posix_to_wsa_err(errno); c->rax = (uint64_t)-1LL; return; }
    if (recvd_va) W32(recvd_va, (uint32_t)n);
    if (from_va) bsd_to_win_sa(&ss, sl, (uint8_t *)(uintptr_t)from_va);
    if (fromlen_va) W32(fromlen_va, (uint32_t)sl);
    c->rax = 0;
}
static void w_wsa_string_to_addr_a(CPU64 *c, void *ud) {
    (void)ud;
    w_wsa_string_to_addr_common(c, (const char *)(uintptr_t)c->rcx);
}
static void w_wsa_string_to_addr_w(CPU64 *c, void *ud) {
    (void)ud;
    char buf[128];
    win32_w16_to_u8((const uint16_t *)(uintptr_t)c->rcx, buf, sizeof(buf));
    w_wsa_string_to_addr_common(c, buf);
}

static void w_wsa_startup(CPU64 *c, void *ud) {
    (void)ud;
    uint16_t req = (uint16_t)c->rcx;
    uint64_t dst = c->rdx;
    if (dst) {
        memset((void *)(uintptr_t)dst, 0, 408);
        W16(dst + 0, req ? req : 0x0202U); /* wVersion */
        W16(dst + 2, 0x0202U);             /* wHighVersion */
        memcpy((void *)(uintptr_t)(dst + 4), "WinSock 2.0", 12);
        memcpy((void *)(uintptr_t)(dst + 261), "Running", 8);
    }
    c->rax = 0;
}

void rt_register_win32_net(void) {
    #define REG(name, fn) rt_register_shim(name, fn, NULL)
    /* Winsock2 (ws2_32.dll) — full standard ordinal + name coverage */
    REG("ws2_32.dll!#1", w_wsa_accept); REG("accept", w_wsa_accept);
    REG("ws2_32.dll!#2", w_wsa_bind); REG("bind", w_wsa_bind);
    REG("ws2_32.dll!#3", w_wsa_closesocket); REG("closesocket", w_wsa_closesocket);
    REG("ws2_32.dll!#4", w_wsa_connect);
    REG("ws2_32.dll!#5", w_wsa_getpeername); REG("getpeername", w_wsa_getpeername);
    REG("ws2_32.dll!#6", w_wsa_getsockname);
    REG("ws2_32.dll!#7", w_wsa_getsockopt); REG("getsockopt", w_wsa_getsockopt);
    REG("ws2_32.dll!#8", w_wsa_htonl);
    REG("ws2_32.dll!#9", w_wsa_htons); REG("htons", w_wsa_htons);
    REG("ws2_32.dll!#10", w_wsa_ioctlsocket);
    REG("ws2_32.dll!#11", w_wsa_inet_addr); REG("inet_addr", w_wsa_inet_addr);
    REG("ws2_32.dll!#12", w_wsa_inet_ntoa); REG("inet_ntoa", w_wsa_inet_ntoa);
    REG("ws2_32.dll!#13", w_wsa_listen); REG("listen", w_wsa_listen);
    REG("ws2_32.dll!#14", w_wsa_ntohl);
    REG("ws2_32.dll!#15", w_wsa_ntohs); REG("ntohs", w_wsa_ntohs);
    REG("ws2_32.dll!#16", w_wsa_recv); REG("recv", w_wsa_recv);
    REG("ws2_32.dll!#17", w_wsa_recvfrom); REG("recvfrom", w_wsa_recvfrom);
    REG("ws2_32.dll!#18", w_wsa_select); REG("select", w_wsa_select);
    REG("ws2_32.dll!#19", w_wsa_send); REG("send", w_wsa_send);
    REG("ws2_32.dll!#20", w_wsa_sendto); REG("sendto", w_wsa_sendto);
    REG("ws2_32.dll!#21", w_wsa_setsockopt); REG("setsockopt", w_wsa_setsockopt);
    REG("ws2_32.dll!#22", w_wsa_shutdown); REG("shutdown", w_wsa_shutdown); REG("WSASendDisconnect", w_wsa_shutdown);
    REG("ws2_32.dll!#23", w_wsa_socket); REG("socket", w_wsa_socket); REG("WSASocketA", w_wsa_socket);
    REG("ws2_32.dll!#51", w_net_ret0); REG("gethostbyaddr", w_net_ret0);
    REG("ws2_32.dll!#52", w_wsa_gethostbyname);
    REG("ws2_32.dll!#53", w_wsa_getprotobyname); REG("getprotobyname", w_wsa_getprotobyname);
    REG("ws2_32.dll!#57", w_wsa_gethostname); REG("gethostname", w_wsa_gethostname);
    REG("ws2_32.dll!#103", w_net_ret0); REG("ws2_32.dll!#108", w_net_ret0);
    REG("ws2_32.dll!#111", w_wsa_GetLastError); REG("WSAGetLastError", w_wsa_GetLastError);
    REG("ws2_32.dll!#112", w_wsa_SetLastError); REG("WSASetLastError", w_wsa_SetLastError);
    REG("ws2_32.dll!#115", w_wsa_startup); REG("WSAStartup", w_wsa_startup);
    REG("ws2_32.dll!#116", w_net_ret0); REG("WSACleanup", w_net_ret0);
    REG("ws2_32.dll!#151", w_wsa_fdisset);
    REG("WSAPoll", w_wsa_poll); REG("WSAIoctl", w_wsa_ioctl);
    REG("WSAStringToAddressA", w_wsa_string_to_addr_a);
    REG("WSAStringToAddressW", w_wsa_string_to_addr_w);
    REG("WSACreateEvent", w_net_ret1); REG("WSACloseEvent", w_net_ret1); REG("WSASetEvent", w_net_ret1);
    REG("WSAResetEvent", w_net_ret1); REG("WSAGetOverlappedResult", w_net_ret0);
    REG("WSADuplicateSocketW", w_net_ret_inv);
    REG("WSALookupServiceBeginW", w_net_ret_inv); REG("WSALookupServiceNextW", w_net_ret_inv);
    REG("WSALookupServiceEnd", w_net_ret0); REG("WSASetServiceW", w_net_ret_inv);
    REG("WSAEventSelect", w_net_ret0); REG("WSAEnumNetworkEvents", w_net_ret0); REG("WSAWaitForMultipleEvents", w_net_ret0);
    REG("WSASocketW", w_wsa_socket); REG("WSARecv", w_net_ret_inv); REG("WSASend", w_net_ret_inv);
    REG("WSARecvFrom", w_wsa_recvfrom_ex); REG("WSASendTo", w_wsa_sendto_ex);
    REG("WSAAddressToStringW", w_net_ret_inv);
    REG("AcceptEx", w_net_ret0); REG("GetAcceptExSockaddrs", w_net_ret0);
    REG("getaddrinfo", w_wsa_getaddrinfo); REG("freeaddrinfo", w_wsa_freeaddrinfo); REG("inet_pton", w_wsa_inet_pton);
    REG("GetAddrInfoW", w_wsa_getaddrinfo_w); REG("FreeAddrInfoW", w_wsa_freeaddrinfo);
    REG("GetNameInfoW", w_wsa_getnameinfo_w); REG("inet_ntop", w_wsa_inet_ntop);
    /* Winsock1 (wsock32.dll) */
    REG("wsock32.dll!#1", w_wsa_accept); REG("wsock32.dll!#2", w_wsa_bind);
    REG("wsock32.dll!#3", w_wsa_closesocket); REG("wsock32.dll!#4", w_wsa_connect);
    REG("wsock32.dll!#6", w_wsa_getsockname);
    REG("wsock32.dll!#7", w_wsa_getsockopt); REG("wsock32.dll!#8", w_wsa_htonl);
    REG("wsock32.dll!#9", w_wsa_htons); REG("wsock32.dll!#10", w_wsa_ioctlsocket);
    REG("wsock32.dll!#11", w_wsa_inet_addr); REG("wsock32.dll!#12", w_wsa_inet_ntoa);
    REG("wsock32.dll!#13", w_wsa_listen);
    REG("wsock32.dll!#14", w_wsa_ntohl); REG("wsock32.dll!#15", w_wsa_ntohs);
    REG("wsock32.dll!#16", w_wsa_recv); REG("wsock32.dll!#17", w_wsa_recvfrom);
    REG("wsock32.dll!#18", w_wsa_select);
    REG("wsock32.dll!#19", w_wsa_send); REG("wsock32.dll!#20", w_wsa_sendto);
    REG("wsock32.dll!#21", w_wsa_setsockopt); REG("wsock32.dll!#23", w_wsa_socket);
    REG("wsock32.dll!#52", w_wsa_gethostbyname); REG("gethostbyname", w_wsa_gethostbyname);
    REG("wsock32.dll!#57", w_wsa_gethostname); REG("wsock32.dll!#111", w_wsa_GetLastError);
    REG("wsock32.dll!#115", w_net_ret0); REG("wsock32.dll!#116", w_net_ret0);
    REG("wsock32.dll!#151", w_net_ret0);
    REG("connect", w_wsa_connect); REG("WSAConnect", w_wsa_connect);
    REG("getsockname", w_wsa_getsockname); REG("__WSAFDIsSet", w_wsa_fdisset);
    REG("htonl", w_wsa_htonl); REG("ntohl", w_wsa_ntohl);
    REG("ioctlsocket", w_wsa_ioctlsocket); REG("getnameinfo", w_wsa_getnameinfo);
    /* IPHlpApi / WinHTTP / WinINet / DHCP */
    REG("GetAdaptersInfo", w_net_ret_err2);
    REG("GetAdaptersAddresses", w_net_ret_err2); REG("GetBestInterfaceEx", w_net_ret_err2);
    REG("GetInterfaceInfo", w_net_ret_err2); REG("CancelIPChangeNotify", w_net_ret0);
    REG("NotifyAddrChange", w_net_ret_err2); REG("IpReleaseAddress", w_net_ret_err2);
    REG("IpRenewAddress", w_net_ret_err2);
    REG("ConvertInterfaceIndexToLuid", w_net_ret_err2); REG("ConvertInterfaceLuidToNameW", w_net_ret_err2);
    REG("DhcpCApiInitialize", w_net_ret0); REG("DhcpRequestParams", w_net_ret_err2);
    REG("WinHttpOpen", w_net_ret0); REG("WinHttpConnect", w_net_ret0); REG("WinHttpOpenRequest", w_net_ret0);
    REG("WinHttpSendRequest", w_net_ret0); REG("WinHttpReceiveResponse", w_net_ret0);
    REG("WinHttpQueryHeaders", w_net_ret0); REG("WinHttpCrackUrl", w_net_ret0); REG("WinHttpCloseHandle", w_net_ret1);
    REG("WinHttpAddRequestHeaders", w_net_ret0); REG("WinHttpReadData", w_net_ret0);
    REG("WinHttpWriteData", w_net_ret0); REG("WinHttpSetTimeouts", w_net_ret1);
    REG("WinHttpGetIEProxyConfigForCurrentUser", w_net_ret0); REG("WinHttpGetProxyForUrl", w_net_ret0);
    REG("InternetOpenA", w_net_ret0); REG("InternetOpenUrlA", w_net_ret0); REG("InternetReadFile", w_net_ret0);
    REG("InternetCloseHandle", w_net_ret1); REG("InternetCrackUrlA", w_net_ret0);
    REG("HttpQueryInfoA", w_net_ret0); REG("InternetSetStatusCallback", w_net_ret0);
    #undef REG
}

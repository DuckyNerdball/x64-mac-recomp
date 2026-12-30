/* secur32.dll: the SSPI entry points of the Schannel package (TLS client side), on SecureTransport.
 *
 * SSPI hands TLS records back and forth in memory, so SecureTransport runs over two byte queues instead
 * of a socket. Certificates are checked by macOS against the system roots and the target name, exactly
 * where Schannel would check them: automatically, unless the caller asks for ISC_REQ_MANUAL_CRED_VALIDATION
 * and then reads the peer certificate itself (SECPKG_ATTR_REMOTE_CERT_CONTEXT). */
#include "win32_common.h"
#include "win64_abi.h"
#include <Security/SecureTransport.h>
#include <Security/Security.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

/* win32_compat.c */
uint64_t win32_cert_context_from_chain(CFArrayRef chain);

#define SEC_E_OK                   0x00000000U
#define SEC_I_CONTINUE_NEEDED      0x00090312U
#define SEC_I_CONTEXT_EXPIRED      0x00090317U
#define SEC_E_INSUFFICIENT_MEMORY  0x80090300U
#define SEC_E_INVALID_HANDLE       0x80090301U
#define SEC_E_UNSUPPORTED_FUNCTION 0x80090302U
#define SEC_E_SECPKG_NOT_FOUND     0x80090305U
#define SEC_E_INVALID_TOKEN        0x80090308U
#define SEC_E_INCOMPLETE_MESSAGE   0x80090318U
#define SEC_E_BUFFER_TOO_SMALL     0x80090321U
#define SEC_E_WRONG_PRINCIPAL      0x80090322U
#define SEC_E_UNTRUSTED_ROOT       0x80090325U
#define SEC_E_ILLEGAL_MESSAGE      0x80090326U
#define SEC_E_CERT_EXPIRED         0x80090328U

enum { SECBUFFER_EMPTY, SECBUFFER_DATA, SECBUFFER_TOKEN, SECBUFFER_MISSING = 4, SECBUFFER_EXTRA,
       SECBUFFER_STREAM_TRAILER, SECBUFFER_STREAM_HEADER };

#define ISC_REQ_ALLOCATE_MEMORY         0x00000100U
#define ISC_REQ_MANUAL_CRED_VALIDATION  0x00080000U
#define SCH_CRED_MANUAL_CRED_VALIDATION 0x00000008U

#define TLS_HEADER  5U     /* record header: the part every cipher suite has in front of the data */
#define TLS_TRAILER 384U   /* room for explicit IV, MAC/tag and padding of any TLS 1.2 suite (incl. CBC) */
#define TLS_MAX     16384U

typedef struct { uint8_t *p; size_t len, cap; } Bytes;
typedef struct { uint32_t magic, manual; } Cred;
typedef struct {
    uint32_t magic;
    pthread_mutex_t mu;
    SSLContextRef ssl;
    Bytes in, out;
    bool manual, done, closing;
} Ctx;
#define CRED_MAGIC 0x44524353U
#define CTX_MAGIC  0x58544353U

static bool bytes_add(Bytes *b, const void *d, size_t n) {
    if (b->len + n > b->cap) {
        size_t cap = (b->len + n) * 2 + 1024;
        uint8_t *p = (uint8_t *)realloc(b->p, cap);
        if (!p) return false;
        b->p = p; b->cap = cap;
    }
    memcpy(b->p + b->len, d, n);
    b->len += n;
    return true;
}
static void bytes_take(Bytes *b, size_t n) {
    b->len -= n;
    if (b->len) memmove(b->p, b->p + n, b->len);
}
static OSStatus io_read(SSLConnectionRef conn, void *data, size_t *len) {
    Ctx *x = (Ctx *)(uintptr_t)conn;
    size_t want = *len, n = want < x->in.len ? want : x->in.len;
    if (n) { memcpy(data, x->in.p, n); bytes_take(&x->in, n); }
    *len = n;
    return n < want ? errSSLWouldBlock : noErr;
}
static OSStatus io_write(SSLConnectionRef conn, const void *data, size_t *len) {
    Ctx *x = (Ctx *)(uintptr_t)conn;
    if (bytes_add(&x->out, data, *len)) return noErr;
    *len = 0;
    return errSSLInternal;
}
static uint32_t map_status(OSStatus s) {
    switch (s) {
    case noErr:                   return SEC_E_OK;
    case errSSLWouldBlock:        return SEC_I_CONTINUE_NEEDED;
    case errSSLClosedGraceful:
    case errSSLClosedNoNotify:    return SEC_I_CONTEXT_EXPIRED;
    case errSSLHostNameMismatch:  return SEC_E_WRONG_PRINCIPAL;
    case errSSLCertExpired:
    case errSSLCertNotYetValid:   return SEC_E_CERT_EXPIRED;
    case errSSLXCertChainInvalid:
    case errSSLBadCert:
    case errSSLUnknownRootCert:
    case errSSLNoRootCert:        return SEC_E_UNTRUSTED_ROOT;
    default:                      return SEC_E_ILLEGAL_MESSAGE;
    }
}
/* SecureTransport reports any refused chain alike; ask the trust object why. */
static uint32_t chain_status(Ctx *x) {
    uint32_t res = SEC_E_UNTRUSTED_ROOT;
    SecTrustRef tr = NULL;
    CFErrorRef err = NULL;
    if (SSLCopyPeerTrust(x->ssl, &tr) == noErr && tr && !SecTrustEvaluateWithError(tr, &err) && err) {
        CFIndex e = CFErrorGetCode(err);
        if (e == errSecHostNameMismatch) res = SEC_E_WRONG_PRINCIPAL;
        else if (e == errSecCertificateExpired || e == errSecCertificateNotValidYet) res = SEC_E_CERT_EXPIRED;
    }
    if (err) CFRelease(err);
    if (tr) CFRelease(tr);
    return res;
}
/* Length of the first TLS record in p, 0 while incomplete. */
static size_t record_len(const uint8_t *p, size_t n) {
    if (n < TLS_HEADER) return 0;
    size_t l = TLS_HEADER + (((size_t)p[3] << 8) | p[4]);
    return l <= n ? l : 0;
}

/* SecBufferDesc: ulVersion, cBuffers, pBuffers; SecBuffer: cbBuffer, BufferType, pvBuffer. */
static uint64_t desc_buf(uint64_t desc, uint32_t i) {
    return desc && i < R32(desc + 4) ? R64(desc + 8) + 16ULL * i : 0;
}
static uint64_t desc_find(uint64_t desc, uint32_t type) {
    for (uint32_t i = 0; desc && i < R32(desc + 4); i++) {
        uint64_t b = desc_buf(desc, i);
        if ((R32(b + 4) & 0x0FFFFFFFU) == type) return b;
    }
    return 0;
}
static void buf_set(uint64_t b, uint32_t type, uint32_t len, uint64_t p) {
    if (!b) return;
    W32(b, len); W32(b + 4, type); W64(b + 8, p);
}

static Ctx *ctx_of(uint64_t h) {
    Ctx *x = h ? (Ctx *)(uintptr_t)R64(h) : NULL;
    return x && (uint64_t)(uintptr_t)x != ~0ULL && x->magic == CTX_MAGIC ? x : NULL;
}
static void ctx_free(Ctx *x) {
    x->magic = 0;
    if (x->ssl) CFRelease(x->ssl);
    free(x->in.p); free(x->out.p);
    pthread_mutex_destroy(&x->mu);
    free(x);
}
static Ctx *ctx_new(const char *host, bool manual) {
    Ctx *x = (Ctx *)calloc(1, sizeof(*x));
    if (!x) return NULL;
    pthread_mutex_init(&x->mu, NULL);
    x->magic = CTX_MAGIC; x->manual = manual;
    x->ssl = SSLCreateContext(NULL, kSSLClientSide, kSSLStreamType);
    if (!x->ssl || SSLSetIOFuncs(x->ssl, io_read, io_write) || SSLSetConnection(x->ssl, x)
        || SSLSetProtocolVersionMin(x->ssl, kTLSProtocol12)
        || (host[0] && SSLSetPeerDomainName(x->ssl, host, strlen(host)))
        || (manual && SSLSetSessionOption(x->ssl, kSSLSessionOptionBreakOnServerAuth, true))) {
        ctx_free(x);
        return NULL;
    }
    return x;
}

static bool is_schannel(const char *n) {
    return !strcasecmp(n, "Microsoft Unified Security Protocol Provider") || !strcasecmp(n, "Schannel")
        || !strcasecmp(n, "Microsoft TLS 1.0") || !strcasecmp(n, "Microsoft SSL 3.0");
}
/* ud: non-NULL for the wide-character variant. */
static void sec_str(uint64_t p, void *ud, char *out, size_t cap) {
    out[0] = 0;
    if (!p) return;
    if (ud) win32_w16_to_u8((const uint16_t *)(uintptr_t)p, out, cap);
    else snprintf(out, cap, "%s", (const char *)(uintptr_t)p);
}

static void w_AcquireCredentialsHandle(CPU64 *c, void *ud) {
    char pkg[128];
    sec_str(c->rdx, ud, pkg, sizeof(pkg));
    uint64_t auth = win64_arg_i(c, 4), out = win64_arg_i(c, 7), expiry = win64_arg_i(c, 8);
    if (!is_schannel(pkg)) { c->rax = SEC_E_SECPKG_NOT_FOUND; return; }
    if (!out) { c->rax = SEC_E_INVALID_HANDLE; return; }
    if ((uint32_t)c->r8 & 1U) { c->rax = SEC_E_UNSUPPORTED_FUNCTION; return; } /* SECPKG_CRED_INBOUND */
    Cred *k = (Cred *)calloc(1, sizeof(*k));
    if (!k) { c->rax = SEC_E_INSUFFICIENT_MEMORY; return; }
    k->magic = CRED_MAGIC;
    /* SCHANNEL_CRED (version 4): dwFlags at 72; SCH_CREDENTIALS (version 5): dwFlags at 52 */
    if (auth) {
        uint32_t v = R32(auth), f = v == 4U ? R32(auth + 72) : v == 5U ? R32(auth + 52) : 0;
        k->manual = f & SCH_CRED_MANUAL_CRED_VALIDATION;
    }
    W64(out, (uint64_t)(uintptr_t)k); W64(out + 8, 0);
    if (expiry) W64(expiry, 0x7FFFFFFFFFFFFFFFULL);
    c->rax = SEC_E_OK;
}
static void w_FreeCredentialsHandle(CPU64 *c, void *ud) {
    (void)ud;
    Cred *k = c->rcx ? (Cred *)(uintptr_t)R64(c->rcx) : NULL;
    if (!k || (uint64_t)(uintptr_t)k == ~0ULL || k->magic != CRED_MAGIC) { c->rax = SEC_E_INVALID_HANDLE; return; }
    k->magic = 0;
    free(k);
    W64(c->rcx, 0);
    c->rax = SEC_E_OK;
}

static void w_InitializeSecurityContext(CPU64 *c, void *ud) {
    uint32_t req = (uint32_t)c->r9;
    uint64_t input = win64_arg_i(c, 6), newh = win64_arg_i(c, 8), output = win64_arg_i(c, 9);
    uint64_t attr = win64_arg_i(c, 10), expiry = win64_arg_i(c, 11);
    Ctx *x = ctx_of(c->rdx);
    bool fresh = false;
    if (!x) {
        Cred *k = c->rcx ? (Cred *)(uintptr_t)R64(c->rcx) : NULL;
        if (c->rdx || !newh || !k || (uint64_t)(uintptr_t)k == ~0ULL || k->magic != CRED_MAGIC) {
            c->rax = SEC_E_INVALID_HANDLE;
            return;
        }
        char host[512];
        sec_str(c->r8, ud, host, sizeof(host));
        x = ctx_new(host, k->manual || (req & ISC_REQ_MANUAL_CRED_VALIDATION));
        if (!x) { c->rax = SEC_E_INSUFFICIENT_MEMORY; return; }
        fresh = true;
    }
    pthread_mutex_lock(&x->mu);
    uint64_t tok = desc_find(input, SECBUFFER_TOKEN), extra = desc_find(input, SECBUFFER_EMPTY);
    const uint8_t *p = tok ? (const uint8_t *)(uintptr_t)R64(tok + 8) : NULL;
    size_t left = p ? R32(tok) : 0;
    OSStatus s = errSSLWouldBlock;
    uint32_t res;
    if (x->closing) {
        SSLClose(x->ssl);
        res = SEC_E_OK;
    } else if (!fresh && x->out.len > 0) {
        /* Drain pending handshake output from a previous SEC_E_BUFFER_TOO_SMALL before re-ingesting input. */
        res = x->done ? SEC_E_OK : SEC_I_CONTINUE_NEEDED;
        if (extra && left) buf_set(extra, SECBUFFER_EXTRA, (uint32_t)left, (uint64_t)(uintptr_t)p);
    } else if (!fresh && left && !record_len(p, left)) {
        pthread_mutex_unlock(&x->mu);
        buf_set(extra, SECBUFFER_MISSING, left < TLS_HEADER ? (uint32_t)(TLS_HEADER - left)
                : (uint32_t)(TLS_HEADER + (((size_t)p[3] << 8) | p[4]) - left), 0);
        c->rax = SEC_E_INCOMPLETE_MESSAGE;
        return;
    } else {
        /* one record at a time: what follows the last handshake record belongs to the caller */
        size_t n = 0;
        do {
            if (!x->done) {
                if (n && !bytes_add(&x->in, p, n)) { s = errSSLInternal; break; }
                p += n; left -= n;
                do s = SSLHandshake(x->ssl); while (s == errSSLServerAuthCompleted && x->manual);
                if (s == noErr) x->done = true;
            } else s = noErr;
        } while (s == errSSLWouldBlock && !fresh && (n = record_len(p, left)) != 0);
        res = map_status(s);
        if (res == SEC_E_UNTRUSTED_ROOT) res = chain_status(x);
        if (res == SEC_I_CONTEXT_EXPIRED) res = SEC_E_ILLEGAL_MESSAGE; /* closed during the handshake */
        if (extra) {
            if (left) buf_set(extra, SECBUFFER_EXTRA, (uint32_t)left, (uint64_t)(uintptr_t)p);
            else W32(extra, 0);
        }
    }
    uint64_t ob = desc_find(output, SECBUFFER_TOKEN);
    if (!ob) ob = desc_buf(output, 0);
    if (ob) {
        uint32_t n = (uint32_t)x->out.len;
        uint64_t dst = R64(ob + 8);
        if (req & ISC_REQ_ALLOCATE_MEMORY) dst = n ? (uint64_t)(uintptr_t)malloc(n) : 0;
        else if (n > R32(ob)) { W32(ob, n); pthread_mutex_unlock(&x->mu); if (fresh) ctx_free(x); c->rax = SEC_E_BUFFER_TOO_SMALL; return; }
        if (n && dst) memcpy((void *)(uintptr_t)dst, x->out.p, n);
        buf_set(ob, SECBUFFER_TOKEN, dst ? n : 0, dst);
        x->out.len = 0;
    }
    pthread_mutex_unlock(&x->mu);
    if (newh) { W64(newh, (uint64_t)(uintptr_t)x); W64(newh + 8, 0); }
    if (attr) W32(attr, req & ~0x1U);
    if (expiry) W64(expiry, 0x7FFFFFFFFFFFFFFFULL);
    c->rax = res;
}
static void w_DeleteSecurityContext(CPU64 *c, void *ud) {
    (void)ud;
    Ctx *x = ctx_of(c->rcx);
    if (!x) { c->rax = SEC_E_INVALID_HANDLE; return; }
    ctx_free(x);
    W64(c->rcx, 0);
    c->rax = SEC_E_OK;
}
static void w_ApplyControlToken(CPU64 *c, void *ud) {
    (void)ud;
    Ctx *x = ctx_of(c->rcx);
    uint64_t b = desc_find(c->rdx, SECBUFFER_TOKEN);
    if (!x) { c->rax = SEC_E_INVALID_HANDLE; return; }
    if (!b || R32(b) < 4 || R32(R64(b + 8)) != 1U) { c->rax = SEC_E_UNSUPPORTED_FUNCTION; return; } /* SCHANNEL_SHUTDOWN */
    x->closing = true;
    c->rax = SEC_E_OK;
}

static void w_QueryContextAttributes(CPU64 *c, void *ud) {
    (void)ud;
    Ctx *x = ctx_of(c->rcx);
    uint64_t out = c->r8;
    if (!x || !out) { c->rax = SEC_E_INVALID_HANDLE; return; }
    switch ((uint32_t)c->rdx) {
    case 0: /* SECPKG_ATTR_SIZES */
        W32(out, 24576U); W32(out + 4, 0); W32(out + 8, 1U); W32(out + 12, TLS_HEADER + TLS_TRAILER);
        break;
    case 4: /* SECPKG_ATTR_STREAM_SIZES */
        W32(out, TLS_HEADER); W32(out + 4, TLS_TRAILER); W32(out + 8, TLS_MAX); W32(out + 12, 4U); W32(out + 16, 1U);
        break;
    case 0x53: { /* SECPKG_ATTR_REMOTE_CERT_CONTEXT */
        SecTrustRef tr = NULL;
        CFArrayRef chain = NULL;
        W64(out, 0);
        pthread_mutex_lock(&x->mu);
        if (SSLCopyPeerTrust(x->ssl, &tr) == noErr && tr) chain = SecTrustCopyCertificateChain(tr);
        pthread_mutex_unlock(&x->mu);
        if (chain && CFArrayGetCount(chain)) W64(out, win32_cert_context_from_chain(chain));
        if (chain) CFRelease(chain);
        if (tr) CFRelease(tr);
        if (!R64(out)) { c->rax = SEC_E_INVALID_HANDLE; return; }
        break;
    }
    default:
        c->rax = SEC_E_UNSUPPORTED_FUNCTION;
        return;
    }
    c->rax = SEC_E_OK;
}

static void w_EncryptMessage(CPU64 *c, void *ud) {
    (void)ud;
    Ctx *x = ctx_of(c->rcx);
    uint64_t h = desc_find(c->r8, SECBUFFER_STREAM_HEADER), d = desc_find(c->r8, SECBUFFER_DATA);
    uint64_t t = desc_find(c->r8, SECBUFFER_STREAM_TRAILER);
    if (!x || !x->done) { c->rax = SEC_E_INVALID_HANDLE; return; }
    if (!h || !d || !t || R32(h) < TLS_HEADER || R32(d) > TLS_MAX) { c->rax = SEC_E_INVALID_TOKEN; return; }
    if (R32(t) < TLS_TRAILER) { c->rax = SEC_E_BUFFER_TOO_SMALL; return; }
    uint32_t n = R32(d);
    size_t done = 0;
    pthread_mutex_lock(&x->mu);
    x->out.len = 0;
    OSStatus s = SSLWrite(x->ssl, (const void *)(uintptr_t)R64(d + 8), n, &done);
    size_t len = x->out.len;
    uint32_t res = s == noErr && done == n ? SEC_E_OK : s == noErr ? SEC_E_ILLEGAL_MESSAGE : map_status(s);
    if (res == SEC_E_OK && (len < TLS_HEADER + (size_t)n || len - TLS_HEADER - n > R32(t))) res = SEC_E_BUFFER_TOO_SMALL;
    if (res == SEC_E_OK) { /* the record is laid over the three buffers in turn */
        memcpy((void *)(uintptr_t)R64(h + 8), x->out.p, TLS_HEADER);
        memcpy((void *)(uintptr_t)R64(d + 8), x->out.p + TLS_HEADER, n);
        memcpy((void *)(uintptr_t)R64(t + 8), x->out.p + TLS_HEADER + n, len - TLS_HEADER - n);
        W32(h, TLS_HEADER);
        W32(t, (uint32_t)(len - TLS_HEADER - n));
    }
    x->out.len = 0;
    pthread_mutex_unlock(&x->mu);
    c->rax = res;
}
static void w_DecryptMessage(CPU64 *c, void *ud) {
    (void)ud;
    Ctx *x = ctx_of(c->rcx);
    uint64_t d = desc_find(c->rdx, SECBUFFER_DATA);
    if (!x || !x->done) { c->rax = SEC_E_INVALID_HANDLE; return; }
    if (!d || R32(c->rdx + 4) < 4) { c->rax = SEC_E_INVALID_TOKEN; return; }
    uint8_t *p = (uint8_t *)(uintptr_t)R64(d + 8);
    size_t left = R32(d), n = record_len(p, left);
    if (!n) {
        uint64_t e = desc_find(c->rdx, SECBUFFER_EMPTY);
        buf_set(e, SECBUFFER_MISSING, left < TLS_HEADER ? (uint32_t)(TLS_HEADER - left)
                : (uint32_t)(TLS_HEADER + (((size_t)p[3] << 8) | p[4]) - left), 0);
        c->rax = SEC_E_INCOMPLETE_MESSAGE;
        return;
    }
    size_t got = 0;
    uint8_t dummy = 0;
    void *rbuf = (n > TLS_HEADER) ? (void *)(p + TLS_HEADER) : (void *)&dummy;
    size_t rlen = (n > TLS_HEADER) ? (n - TLS_HEADER) : 1;
    pthread_mutex_lock(&x->mu);
    OSStatus s = bytes_add(&x->in, p, n) ? SSLRead(x->ssl, rbuf, rlen, &got) : errSSLInternal;
    pthread_mutex_unlock(&x->mu);
    if (n == TLS_HEADER) got = 0;
    if (s == errSSLWouldBlock) s = noErr; /* the record held no more data than this */
    uint32_t res = map_status(s);
    if (res != SEC_E_OK && res != SEC_I_CONTEXT_EXPIRED) { c->rax = res; return; }
    /* documented result: header, data, trailer, then what follows the record */
    uint64_t a = (uint64_t)(uintptr_t)p;
    buf_set(desc_buf(c->rdx, 0), SECBUFFER_STREAM_HEADER, TLS_HEADER, a);
    buf_set(desc_buf(c->rdx, 1), SECBUFFER_DATA, (uint32_t)got, a + TLS_HEADER);
    buf_set(desc_buf(c->rdx, 2), SECBUFFER_STREAM_TRAILER, (uint32_t)(n - TLS_HEADER - got), a + TLS_HEADER + got);
    if (left > n) buf_set(desc_buf(c->rdx, 3), SECBUFFER_EXTRA, (uint32_t)(left - n), a + n);
    else buf_set(desc_buf(c->rdx, 3), SECBUFFER_EMPTY, 0, 0);
    c->rax = res;
}

static void w_FreeContextBuffer(CPU64 *c, void *ud) {
    (void)ud;
    free((void *)(uintptr_t)c->rcx);
    c->rax = SEC_E_OK;
}
static void w_QuerySecurityPackageInfo(CPU64 *c, void *ud) {
    static const char k_name[] = "Schannel", k_desc[] = "Schannel Security Package";
    char pkg[128];
    sec_str(c->rcx, ud, pkg, sizeof(pkg));
    if (!is_schannel(pkg) || !c->rdx) { c->rax = SEC_E_SECPKG_NOT_FOUND; return; }
    /* SecPkgInfo: fCapabilities, wVersion, wRPCID, cbMaxToken, Name, Comment */
    uint8_t *b = (uint8_t *)calloc(1, 32 + 2 * (sizeof(k_name) + sizeof(k_desc)));
    if (!b) { c->rax = SEC_E_INSUFFICIENT_MEMORY; return; }
    uint64_t a = (uint64_t)(uintptr_t)b, nm = a + 32, ds = nm + 2 * sizeof(k_name);
    W32(a, 0x000107B3U); W16(a + 4, 1); W16(a + 6, 14); W32(a + 8, 24576U); W64(a + 16, nm); W64(a + 24, ds);
    if (ud) {
        win32_u8_to_w16(k_name, (uint16_t *)(uintptr_t)nm, sizeof(k_name));
        win32_u8_to_w16(k_desc, (uint16_t *)(uintptr_t)ds, sizeof(k_desc));
    } else {
        memcpy((void *)(uintptr_t)nm, k_name, sizeof(k_name));
        memcpy((void *)(uintptr_t)ds, k_desc, sizeof(k_desc));
    }
    W64(c->rdx, a);
    c->rax = SEC_E_OK;
}
static void w_sec_unsupported(CPU64 *c, void *ud) { (void)ud; c->rax = SEC_E_UNSUPPORTED_FUNCTION; }

/* SecurityFunctionTable: the version, then one pointer per function in the order of sspi.h. */
static uint64_t g_table[2][32];
static pthread_once_t g_table_once = PTHREAD_ONCE_INIT;
static void table_init(void) {
    static const struct { int slot; const char *name; RTShimFn fn; } k_fn[] = {
        { 3, "AcquireCredentialsHandle", w_AcquireCredentialsHandle },
        { 4, "FreeCredentialsHandle", w_FreeCredentialsHandle },
        { 6, "InitializeSecurityContext", w_InitializeSecurityContext },
        { 9, "DeleteSecurityContext", w_DeleteSecurityContext },
        { 10, "ApplyControlToken", w_ApplyControlToken },
        { 11, "QueryContextAttributes", w_QueryContextAttributes },
        { 16, "FreeContextBuffer", w_FreeContextBuffer },
        { 17, "QuerySecurityPackageInfo", w_QuerySecurityPackageInfo },
        { 25, "EncryptMessage", w_EncryptMessage },
        { 26, "DecryptMessage", w_DecryptMessage },
    };
    uint64_t none = rt_alloc_dynamic_thunk("sspi_unsupported", w_sec_unsupported, NULL);
    for (int w = 0; w < 2; w++) {
        g_table[w][0] = 1; /* SECURITY_SUPPORT_PROVIDER_INTERFACE_VERSION */
        for (int i = 1; i < 32; i++) g_table[w][i] = none;
        for (size_t i = 0; i < sizeof(k_fn) / sizeof(k_fn[0]); i++)
            g_table[w][k_fn[i].slot] = rt_alloc_dynamic_thunk(k_fn[i].name, k_fn[i].fn, (void *)(uintptr_t)w);
    }
}
static void w_InitSecurityInterface(CPU64 *c, void *ud) {
    pthread_once(&g_table_once, table_init);
    c->rax = (uint64_t)(uintptr_t)g_table[ud != NULL];
}

void rt_register_win32_schannel(void) {
    static const struct { const char *a, *w; RTShimFn fn; } k_aw[] = {
        { "InitSecurityInterfaceA", "InitSecurityInterfaceW", w_InitSecurityInterface },
        { "AcquireCredentialsHandleA", "AcquireCredentialsHandleW", w_AcquireCredentialsHandle },
        { "InitializeSecurityContextA", "InitializeSecurityContextW", w_InitializeSecurityContext },
        { "QueryContextAttributesA", "QueryContextAttributesW", w_QueryContextAttributes },
        { "QuerySecurityPackageInfoA", "QuerySecurityPackageInfoW", w_QuerySecurityPackageInfo },
    };
    for (size_t i = 0; i < sizeof(k_aw) / sizeof(k_aw[0]); i++) {
        rt_register_shim(k_aw[i].a, k_aw[i].fn, NULL);
        rt_register_shim(k_aw[i].w, k_aw[i].fn, (void *)1);
    }
    rt_register_shim("FreeCredentialsHandle", w_FreeCredentialsHandle, NULL);
    rt_register_shim("DeleteSecurityContext", w_DeleteSecurityContext, NULL);
    rt_register_shim("ApplyControlToken", w_ApplyControlToken, NULL);
    rt_register_shim("FreeContextBuffer", w_FreeContextBuffer, NULL);
    rt_register_shim("EncryptMessage", w_EncryptMessage, NULL);
    rt_register_shim("DecryptMessage", w_DecryptMessage, NULL);
}

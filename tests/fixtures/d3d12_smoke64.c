#include "win64_min.h"

int _fltused = 1;

typedef struct { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; } GUID;
typedef struct { void **vtbl; } ComObj;

typedef struct {
    uint16_t Description[128];
    uint32_t VendorId, DeviceId, SubSysId, Revision;
    size_t   DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory;
    uint32_t LuidLo; int32_t LuidHi;
} DXGI_ADAPTER_DESC;

typedef struct {
    uint32_t Type, Priority, Flags, NodeMask;
} D3D12_COMMAND_QUEUE_DESC;

typedef struct {
    uint32_t Type, NumDescriptors, Flags, NodeMask;
} D3D12_DESCRIPTOR_HEAP_DESC;

typedef struct { uint64_t ptr; } D3D12_CPU_DESCRIPTOR_HANDLE;

typedef struct {
    uint32_t Type, CPUPageProperty, MemoryPoolPreference, CreationNodeMask, VisibleNodeMask;
} D3D12_HEAP_PROPERTIES;

typedef struct {
    uint32_t Dimension, _pad0;
    uint64_t Alignment;
    uint64_t Width;
    uint32_t Height;
    uint16_t DepthOrArraySize, MipLevels;
    uint32_t Format;
    uint32_t SampleCount, SampleQuality;
    uint32_t Layout, Flags, _pad1;
} D3D12_RESOURCE_DESC;

typedef struct {
    const char *SemanticName;
    uint32_t SemanticIndex, Format, InputSlot, AlignedByteOffset, InputSlotClass, InstanceDataStepRate;
} D3D12_INPUT_ELEMENT_DESC;

typedef struct {
    uint64_t Offset;
    uint32_t Format, Width, Height, Depth, RowPitch, _pad;
} D3D12_PLACED_SUBRESOURCE_FOOTPRINT;

typedef struct {
    void    *pResource;
    uint32_t Type, _pad0;
    union {
        uint32_t SubresourceIndex;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT PlacedFootprint;
    };
} D3D12_TEXTURE_COPY_LOCATION;

typedef struct { uint64_t BufferLocation; uint32_t SizeInBytes, StrideInBytes; } D3D12_VERTEX_BUFFER_VIEW;
typedef struct { float x, y, w, h, zmin, zmax; } D3D12_VIEWPORT;
typedef struct { int32_t l, t, r, b; } D3D12_RECT;

typedef struct {
    uint32_t Width, Height, Format, Stereo;
    uint32_t SampleCount, SampleQuality;
    uint32_t BufferUsage, BufferCount, Scaling, SwapEffect, AlphaMode, Flags;
} DXGI_SWAP_CHAIN_DESC1;

__declspec(dllimport) HRESULT CreateDXGIFactory2(uint32_t Flags, const GUID *riid, void **ppFactory);
__declspec(dllimport) HRESULT D3D12CreateDevice(void *pAdapter, uint32_t MinFL, const GUID *riid, void **ppDevice);
__declspec(dllimport) HRESULT D3D12SerializeRootSignature(const void *pDesc, uint32_t Ver, void **ppBlob, void **ppErr);

typedef struct { uint8_t buf[512]; uint32_t len; } DxbcBlob;

static void w32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void w64(uint8_t *p, uint64_t v) {
    w32(p, (uint32_t)v); w32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t build_sig_chunk(uint8_t *dst, const char *fourcc,
                                const char *n0, uint32_t sv0, uint32_t r0,
                                const char *n1, uint32_t sv1, uint32_t r1) {
    uint32_t cnt = n1 ? 2u : 1u;
    uint32_t pos = 8u + cnt * 24u;
    uint8_t *pay = dst + 8;
    memset(pay, 0, 128);
    w32(pay + 0, cnt); w32(pay + 4, 8);
    uint32_t off0 = pos;
    for (int i = 0; n0[i]; i++) pay[pos++] = (uint8_t)n0[i];
    pay[pos++] = 0;
    w32(pay + 8 + 0, off0); w32(pay + 8 + 8, sv0); w32(pay + 8 + 12, 3); w32(pay + 8 + 16, r0);
    pay[8 + 20] = 0xF; pay[8 + 21] = 0xF;
    if (n1) {
        uint32_t off1 = pos;
        for (int i = 0; n1[i]; i++) pay[pos++] = (uint8_t)n1[i];
        pay[pos++] = 0;
        w32(pay + 32 + 0, off1); w32(pay + 32 + 8, sv1); w32(pay + 32 + 12, 3); w32(pay + 32 + 16, r1);
        pay[32 + 20] = 0xF; pay[32 + 21] = 0xF;
    }
    while (pos & 3u) pay[pos++] = 0;
    dst[0] = (uint8_t)fourcc[0]; dst[1] = (uint8_t)fourcc[1];
    dst[2] = (uint8_t)fourcc[2]; dst[3] = (uint8_t)fourcc[3];
    w32(dst + 4, pos);
    return 8u + pos;
}

static void build_dxbc_shader(DxbcBlob *out, int is_pixel) {
    memset(out, 0, sizeof(*out));
    uint8_t *b = out->buf;
    uint32_t c0_off = 32 + 12;
    uint32_t c0_sz = is_pixel
        ? build_sig_chunk(b + c0_off, "ISGN", "SV_POSITION", 1, 0, "COLOR", 0, 1)
        : build_sig_chunk(b + c0_off, "ISGN", "POSITION", 0, 0, "COLOR", 0, 1);
    uint32_t c1_off = c0_off + c0_sz;
    uint32_t c1_sz = is_pixel
        ? build_sig_chunk(b + c1_off, "OSGN", "SV_TARGET", 0, 0, NULL, 0, 0)
        : build_sig_chunk(b + c1_off, "OSGN", "SV_POSITION", 1, 0, "COLOR", 0, 1);
    uint32_t c2_off = c1_off + c1_sz;

    uint32_t toks[16], nt = 0;
    toks[nt++] = is_pixel ? 0x00000050u : 0x00010050u; /* ps_5_0 / vs_5_0 */
    uint32_t len_idx = nt++;
    if (!is_pixel) {
        toks[nt++] = 0x05000036u; toks[nt++] = 0x001020F2u; toks[nt++] = 0; toks[nt++] = 0x00101E46u; toks[nt++] = 0;
        toks[nt++] = 0x05000036u; toks[nt++] = 0x001020F2u; toks[nt++] = 1; toks[nt++] = 0x00101E46u; toks[nt++] = 1;
    } else {
        toks[nt++] = 0x05000036u; toks[nt++] = 0x001020F2u; toks[nt++] = 0; toks[nt++] = 0x00101E46u; toks[nt++] = 1;
    }
    toks[nt++] = 0x0100003Eu;
    toks[len_idx] = nt;

    b[c2_off + 0] = 'S'; b[c2_off + 1] = 'H'; b[c2_off + 2] = 'E'; b[c2_off + 3] = 'X';
    w32(b + c2_off + 4, nt * 4u);
    for (uint32_t i = 0; i < nt; i++) w32(b + c2_off + 8 + i * 4u, toks[i]);
    uint32_t total = c2_off + 8u + nt * 4u;
    b[0] = 'D'; b[1] = 'X'; b[2] = 'B'; b[3] = 'C';
    w32(b + 20, 1); w32(b + 24, total); w32(b + 28, 3);
    w32(b + 32, c0_off); w32(b + 36, c1_off); w32(b + 40, c2_off);
    out->len = total;
}

/* Build genuine cs_5_0 DXBC Compute Shader:
 *   dcl_thread_group 4, 1, 1
 *   dcl_uav_raw u0
 *   dcl_temps 2
 *   ishl r0.x, vThreadID.x, l(2)
 *   ld_raw r1.x, r0.x, u0
 *   imad r1.x, r1.x, l(3), l(7)
 *   store_raw u0.x, r0.x, r1.x
 *   ret
 */
static void build_dxbc_compute(DxbcBlob *out) {
    memset(out, 0, sizeof(*out));
    uint8_t *b = out->buf;
    uint32_t c0_off = 32 + 4;
    uint32_t toks[48], nt = 0;
    toks[nt++] = 0x00050050u; /* cs_5_0 */
    uint32_t len_idx = nt++;
    /* dcl_thread_group 4, 1, 1 (opc 155, len 4) */
    toks[nt++] = (4u << 24) | 155u; toks[nt++] = 4; toks[nt++] = 1; toks[nt++] = 1;
    /* dcl_uav_raw u0 (opc 157, len 3): op u0 = reg_type 30, 1D idx 0 -> 0x0011E000 */
    toks[nt++] = (3u << 24) | 157u; toks[nt++] = 0x0011E000u; toks[nt++] = 0;
    /* dcl_temps 2 (opc 104, len 2) */
    toks[nt++] = (2u << 24) | 104u; toks[nt++] = 2;
    /* ishl r0.x, vThreadID.x, l(2) (opc 41, len 7)
     * dst r0.x: 4-comp(2) | mask(0<<2) | x(1<<4) | TEMP(0<<12) | 1D(1<<20) = 0x00100012
     * src vThreadID.x: 4-comp(2) | sel1(2<<2) | x(0<<4) | RT32(32<<12) | 0D(0<<20) = 0x0002000A
     * src l(2): 1-comp(1) | IMM32(4<<12) = 0x00004001, 2 */
    toks[nt++] = (7u << 24) | 41u;
    toks[nt++] = 0x00100012u; toks[nt++] = 0;
    toks[nt++] = 0x0002000Au;
    toks[nt++] = 0x00004001u; toks[nt++] = 2;
    /* fix len = 6 */
    toks[nt - 6] = (6u << 24) | 41u;
    /* ld_raw r1.x, r0.x, u0 (opc 165, len 7):
     * dst r1.x: 0x00100012, 1
     * src r0.x: 4-comp(2) | sel1(2<<2) | x(0<<4) | TEMP(0<<12) | 1D(1<<20) = 0x0010000A, 0
     * res u0:   0x0011E000, 0 */
    toks[nt++] = (7u << 24) | 165u;
    toks[nt++] = 0x00100012u; toks[nt++] = 1;
    toks[nt++] = 0x0010000Au; toks[nt++] = 0;
    toks[nt++] = 0x0011E000u; toks[nt++] = 0;
    /* imad r1.x, r1.x, l(3), l(7) (opc 35, len 9) */
    toks[nt++] = (9u << 24) | 35u;
    toks[nt++] = 0x00100012u; toks[nt++] = 1;
    toks[nt++] = 0x0010000Au; toks[nt++] = 1;
    toks[nt++] = 0x00004001u; toks[nt++] = 3;
    toks[nt++] = 0x00004001u; toks[nt++] = 7;
    /* store_raw u0.x, r0.x, r1.x (opc 166, len 7):
     * dst u0.x: 4-comp(2) | mask(0<<2) | x(1<<4) | RT30(30<<12) | 1D(1<<20) = 0x0011E012, 0 */
    toks[nt++] = (7u << 24) | 166u;
    toks[nt++] = 0x0011E012u; toks[nt++] = 0;
    toks[nt++] = 0x0010000Au; toks[nt++] = 0;
    toks[nt++] = 0x0010000Au; toks[nt++] = 1;
    /* ret (opc 62, len 1) */
    toks[nt++] = (1u << 24) | 62u;
    toks[len_idx] = nt;

    b[c0_off + 0] = 'S'; b[c0_off + 1] = 'H'; b[c0_off + 2] = 'E'; b[c0_off + 3] = 'X';
    w32(b + c0_off + 4, nt * 4u);
    for (uint32_t i = 0; i < nt; i++) w32(b + c0_off + 8 + i * 4u, toks[i]);
    uint32_t total = c0_off + 8u + nt * 4u;
    b[0] = 'D'; b[1] = 'X'; b[2] = 'B'; b[3] = 'C';
    w32(b + 20, 1); w32(b + 24, total); w32(b + 28, 1);
    w32(b + 32, c0_off);
    out->len = total;
}

typedef struct { float x, y, z, w; float r, g, b, a; } Vertex;

static __attribute__((noinline)) int test_dxr_mesh(
    ComObj *dev, ComObj *queue, ComObj *alloc, ComObj *cl, ComObj *fence, ComObj *vb_res,
    const GUID *iid, uint32_t *out_rt, uint32_t *out_mesh) {
    typedef HRESULT (*FnCheckFeat)(void *, uint32_t, void *, uint32_t);
    typedef HRESULT (*FnCreateRes)(void *, const D3D12_HEAP_PROPERTIES *, uint32_t, const D3D12_RESOURCE_DESC *, uint32_t, const void *, const GUID *, void **);
    typedef uint64_t (*FnGetVA)(void *);
    typedef void (*FnGetPrebuild)(void *, const void *, void *);
    typedef HRESULT (*FnCreateSO)(void *, const void *, const GUID *, void **);
    typedef HRESULT (*FnQI)(void *, const GUID *, void **);
    typedef void *(*FnGetId)(void *, const uint16_t *);
    typedef HRESULT (*FnResetCL)(void *, void *, void *);
    typedef HRESULT (*FnClose)(void *);
    typedef void (*FnExec)(void *, uint32_t, void **);
    typedef HRESULT (*FnSignal)(void *, void *, uint64_t);
    typedef uint64_t (*FnCompleted)(void *);
    typedef void (*FnBuildRTAS)(void *, const void *, uint32_t, const void *);
    typedef void (*FnSetPSO1)(void *, void *);
    typedef void (*FnDispatchRays)(void *, const void *);
    typedef void (*FnDispatchMesh)(void *, uint32_t, uint32_t, uint32_t);

    uint32_t opt5[4] = {0}, opt7[2] = {0};
    ((FnCheckFeat)dev->vtbl[13])(dev, 27 /* OPTIONS5 */, opt5, sizeof(opt5));
    ((FnCheckFeat)dev->vtbl[13])(dev, 32 /* OPTIONS7 */, opt7, sizeof(opt7));
    *out_rt = opt5[2]; *out_mesh = opt7[0];
    /* Real Apple Silicon reports DXR Tier 1.1 (11); Paravirtual CI VMs report 0. */
    int dxr_ok = ((opt5[2] == 0 || opt5[2] >= 10) && opt7[0] >= 10);

    uint8_t geom[56]; memset(geom, 0, sizeof(geom));
    w32(geom + 0, 0); w32(geom + 20, 6); w32(geom + 28, 3);
    w64(geom + 40, ((FnGetVA)vb_res->vtbl[11])(vb_res));
    w64(geom + 48, sizeof(Vertex));
    uint8_t rtas_in[32]; memset(rtas_in, 0, sizeof(rtas_in));
    w32(rtas_in + 0, 1); w32(rtas_in + 8, 1); w64(rtas_in + 16, (uint64_t)(size_t)geom);
    uint64_t prebuild[3] = {0, 0, 0};
    ((FnGetPrebuild)dev->vtbl[63])(dev, rtas_in, prebuild);
    if (prebuild[0] < 256 || prebuild[1] < 256) dxr_ok = 0;

    uint16_t hg_name[] = { 'H','i','t','G','r','p', 0 };
    uint64_t hg_desc[4] = { (uint64_t)(size_t)hg_name, 0, 0, 0 };
    uint64_t subobj[2] = { 11 /* HIT_GROUP */, (uint64_t)(size_t)hg_desc };
    uint64_t so_desc[2] = { 3ULL | (1ULL << 32), (uint64_t)(size_t)subobj };
    ComObj *so = NULL, *soprops = NULL;
    if (((FnCreateSO)dev->vtbl[62])(dev, so_desc, iid, (void **)&so) != 0 || !so) dxr_ok = 0;
    GUID iid_props; memset(&iid_props, 0, sizeof(iid_props));
    w32((uint8_t *)&iid_props, 0xde5fa827U);
    if (!so || ((FnQI)so->vtbl[0])(so, &iid_props, (void **)&soprops) != 0 || !soprops) dxr_ok = 0;
    if (soprops) {
        const uint8_t *sid = (const uint8_t *)((FnGetId)soprops->vtbl[3])(soprops, hg_name);
        if (!sid || sid[0] != 'D' || sid[1] != 'I' || sid[2] != 'T' || sid[3] != 'R') dxr_ok = 0;
    }

    D3D12_HEAP_PROPERTIES hp_def = { 1, 0, 0, 1, 1 };
    ComObj *blas_res = NULL, *scratch_res = NULL;
    D3D12_RESOURCE_DESC as_desc; memset(&as_desc, 0, sizeof(as_desc));
    as_desc.Dimension = 1; as_desc.Width = prebuild[0]; as_desc.Height = 1;
    as_desc.DepthOrArraySize = 1; as_desc.MipLevels = 1; as_desc.SampleCount = 1; as_desc.Layout = 1; as_desc.Flags = 4;
    ((FnCreateRes)dev->vtbl[27])(dev, &hp_def, 0, &as_desc, 0, NULL, iid, (void **)&blas_res);
    as_desc.Width = prebuild[1];
    ((FnCreateRes)dev->vtbl[27])(dev, &hp_def, 0, &as_desc, 0, NULL, iid, (void **)&scratch_res);
    if (blas_res && scratch_res) {
        uint8_t build_desc[56]; memset(build_desc, 0, sizeof(build_desc));
        w64(build_desc + 0, ((FnGetVA)blas_res->vtbl[11])(blas_res));
        for (size_t i = 0; i < 32; i++) build_desc[8 + i] = rtas_in[i];
        w64(build_desc + 48, ((FnGetVA)scratch_res->vtbl[11])(scratch_res));
        uint8_t rays_desc[104]; memset(rays_desc, 0, sizeof(rays_desc));
        w32(rays_desc + 88, 8); w32(rays_desc + 92, 8); w32(rays_desc + 96, 1);
        ((FnResetCL)cl->vtbl[10])(cl, alloc, NULL);
        ((FnBuildRTAS)cl->vtbl[72])(cl, build_desc, 0, NULL);
        ((FnSetPSO1)cl->vtbl[75])(cl, so);
        ((FnDispatchRays)cl->vtbl[76])(cl, rays_desc);
        ((FnDispatchMesh)cl->vtbl[79])(cl, 1, 1, 1);
        ((FnClose)cl->vtbl[9])(cl);
        void *lists[1] = { cl };
        ((FnExec)queue->vtbl[10])(queue, 1, lists);
        ((FnSignal)queue->vtbl[14])(queue, fence, 3);
        if (((FnCompleted)fence->vtbl[8])(fence) < 3) dxr_ok = 0;
    } else {
        dxr_ok = 0;
    }
    return dxr_ok;
}

int main(void) {
    GUID iid; memset(&iid, 0, sizeof(iid));
    ComObj *fac = NULL, *adapter = NULL, *dev = NULL;
    if (CreateDXGIFactory2(0, &iid, (void **)&fac) != 0 || !fac) {
        printf("FAIL: CreateDXGIFactory2\n"); ExitProcess(1);
    }
    typedef HRESULT (*FnEnumAdapters1)(void *, uint32_t, void **);
    typedef HRESULT (*FnGetDesc)(void *, DXGI_ADAPTER_DESC *);
    if (((FnEnumAdapters1)fac->vtbl[12])(fac, 0, (void **)&adapter) != 0 || !adapter) {
        printf("FAIL: EnumAdapters1\n"); ExitProcess(2);
    }
    DXGI_ADAPTER_DESC ad; memset(&ad, 0, sizeof(ad));
    ((FnGetDesc)adapter->vtbl[8])(adapter, &ad);
    char gpu[64];
    int gi = 0;
    while (gi < 63 && ad.Description[gi]) { gpu[gi] = (char)ad.Description[gi]; gi++; }
    gpu[gi] = '\0';

    if (D3D12CreateDevice(adapter, 0xc000, &iid, (void **)&dev) != 0 || !dev) {
        printf("FAIL: D3D12CreateDevice\n"); ExitProcess(3);
    }

    /* CheckFeatureSupport: ARCHITECTURE (UMA=1) & SHADER_MODEL (0x60) */
    typedef HRESULT (*FnCheckFeat)(void *, uint32_t, void *, uint32_t);
    uint32_t arch[4] = {0};
    ((FnCheckFeat)dev->vtbl[13])(dev, 1, arch, sizeof(arch));
    uint32_t sm = 0x60;
    ((FnCheckFeat)dev->vtbl[13])(dev, 7, &sm, sizeof(sm));
    if (arch[2] != 1 || sm != 0x60) {
        printf("FAIL: CheckFeatureSupport uma=%u sm=0x%x\n", arch[2], sm); ExitProcess(4);
    }

    /* CommandQueue, CommandAllocator, RTV DescriptorHeap, Fence */
    ComObj *queue = NULL, *alloc = NULL, *rtv_heap = NULL, *fence = NULL;
    D3D12_COMMAND_QUEUE_DESC qd = { 0, 0, 0, 0 };
    typedef HRESULT (*FnCreateQueue)(void *, const D3D12_COMMAND_QUEUE_DESC *, const GUID *, void **);
    typedef HRESULT (*FnCreateAlloc)(void *, uint32_t, const GUID *, void **);
    typedef HRESULT (*FnCreateHeap)(void *, const D3D12_DESCRIPTOR_HEAP_DESC *, const GUID *, void **);
    typedef HRESULT (*FnCreateFence)(void *, uint64_t, uint32_t, const GUID *, void **);
    if (((FnCreateQueue)dev->vtbl[8])(dev, &qd, &iid, (void **)&queue) != 0 || !queue) ExitProcess(5);
    if (((FnCreateAlloc)dev->vtbl[9])(dev, 0, &iid, (void **)&alloc) != 0 || !alloc) ExitProcess(6);
    D3D12_DESCRIPTOR_HEAP_DESC hd = { 2 /* RTV */, 4, 0, 0 };
    if (((FnCreateHeap)dev->vtbl[14])(dev, &hd, &iid, (void **)&rtv_heap) != 0 || !rtv_heap) ExitProcess(7);
    if (((FnCreateFence)dev->vtbl[36])(dev, 0, 0, &iid, (void **)&fence) != 0 || !fence) ExitProcess(8);

    /* Test DXGI SwapChain3 on D3D12 CommandQueue */
    ComObj *sc = NULL, *sc_bb = NULL;
    DXGI_SWAP_CHAIN_DESC1 scd; memset(&scd, 0, sizeof(scd));
    scd.Width = 64; scd.Height = 64; scd.Format = 28; scd.SampleCount = 1; scd.BufferCount = 2;
    typedef HRESULT (*FnCreateSCForHwnd)(void *, void *, HWND, const DXGI_SWAP_CHAIN_DESC1 *, void *, void *, void **);
    typedef uint32_t (*FnGetBBIdx)(void *);
    typedef HRESULT (*FnGetBuffer)(void *, uint32_t, const GUID *, void **);
    typedef HRESULT (*FnPresent)(void *, uint32_t, uint32_t);
    if (((FnCreateSCForHwnd)fac->vtbl[15])(fac, queue, 0, &scd, NULL, NULL, (void **)&sc) != 0 || !sc) ExitProcess(9);
    uint32_t bb0 = ((FnGetBBIdx)sc->vtbl[36])(sc);
    if (((FnGetBuffer)sc->vtbl[9])(sc, 0, &iid, (void **)&sc_bb) != 0 || !sc_bb) ExitProcess(10);
    ((FnPresent)sc->vtbl[8])(sc, 0, 0);
    uint32_t bb1 = ((FnGetBBIdx)sc->vtbl[36])(sc);
    if (bb0 != 0 || bb1 != 1) { printf("FAIL: SwapChain3 idx %u->%u\n", bb0, bb1); ExitProcess(11); }

    /* RootSignature + Graphics PipelineState (DXBC SM5.0 -> Metal) */
    uint8_t rs_desc[32]; memset(rs_desc, 0, sizeof(rs_desc));
    ComObj *rs_blob = NULL, *root_sig = NULL, *pso = NULL;
    if (D3D12SerializeRootSignature(rs_desc, 1, (void **)&rs_blob, NULL) != 0 || !rs_blob) ExitProcess(12);
    typedef void *(*FnBlobPtr)(void *);
    typedef size_t (*FnBlobSz)(void *);
    typedef HRESULT (*FnCreateRS)(void *, uint32_t, const void *, size_t, const GUID *, void **);
    if (((FnCreateRS)dev->vtbl[16])(dev, 0, ((FnBlobPtr)rs_blob->vtbl[3])(rs_blob),
                                    ((FnBlobSz)rs_blob->vtbl[4])(rs_blob), &iid, (void **)&root_sig) != 0 || !root_sig)
        ExitProcess(13);

    DxbcBlob vs_bc, ps_bc;
    build_dxbc_shader(&vs_bc, 0);
    build_dxbc_shader(&ps_bc, 1);

    D3D12_INPUT_ELEMENT_DESC il[2] = {
        { "POSITION", 0, 2 /* R32G32B32A32_FLOAT */, 0, 0,  0, 0 },
        { "COLOR",    0, 2 /* R32G32B32A32_FLOAT */, 0, 16, 0, 0 },
    };
    uint8_t pso_desc[0x290];
    memset(pso_desc, 0, sizeof(pso_desc));
    w64(pso_desc + 0x000, (uint64_t)(size_t)root_sig);
    w64(pso_desc + 0x008, (uint64_t)(size_t)vs_bc.buf);
    w64(pso_desc + 0x010, vs_bc.len);
    w64(pso_desc + 0x018, (uint64_t)(size_t)ps_bc.buf);
    w64(pso_desc + 0x020, ps_bc.len);
    w32(pso_desc + 0x1C0, 0xFFFFFFFFU); /* SampleMask */
    w32(pso_desc + 0x1C4, 3); /* FillMode SOLID */
    w32(pso_desc + 0x1C8, 1); /* CullMode NONE */
    w64(pso_desc + 0x228, (uint64_t)(size_t)il);
    w32(pso_desc + 0x230, 2); /* InputLayout.NumElements */
    w32(pso_desc + 0x23C, 3); /* TRIANGLE */
    w32(pso_desc + 0x240, 1); /* NumRenderTargets */
    w32(pso_desc + 0x244, 28);/* R8G8B8A8_UNORM */
    w32(pso_desc + 0x268, 1); /* SampleDesc.Count */
    typedef HRESULT (*FnCreatePSO)(void *, const void *, const GUID *, void **);
    if (((FnCreatePSO)dev->vtbl[10])(dev, pso_desc, &iid, (void **)&pso) != 0 || !pso) ExitProcess(14);

    /* Committed resources: 64x64 RenderTarget, UPLOAD VB, READBACK buffer */
    ComObj *rt_tex = NULL, *vb_res = NULL, *rb_res = NULL;
    typedef HRESULT (*FnCreateRes)(void *, const D3D12_HEAP_PROPERTIES *, uint32_t, const D3D12_RESOURCE_DESC *, uint32_t, const void *, const GUID *, void **);
    D3D12_HEAP_PROPERTIES hp_def = { 1, 0, 0, 1, 1 };
    D3D12_HEAP_PROPERTIES hp_up  = { 2, 0, 0, 1, 1 };
    D3D12_HEAP_PROPERTIES hp_rb  = { 3, 0, 0, 1, 1 };

    D3D12_RESOURCE_DESC rt_desc; memset(&rt_desc, 0, sizeof(rt_desc));
    rt_desc.Dimension = 3; rt_desc.Width = 64; rt_desc.Height = 64;
    rt_desc.DepthOrArraySize = 1; rt_desc.MipLevels = 1; rt_desc.Format = 28; rt_desc.SampleCount = 1; rt_desc.Flags = 1;
    if (((FnCreateRes)dev->vtbl[27])(dev, &hp_def, 0, &rt_desc, 4, NULL, &iid, (void **)&rt_tex) != 0 || !rt_tex) ExitProcess(15);

    Vertex verts[3] = {
        {  0.0f,  0.8f, 0.0f, 1.0f,   0.9f, 0.8f, 0.1f, 1.0f },
        {  0.8f, -0.8f, 0.0f, 1.0f,   0.9f, 0.8f, 0.1f, 1.0f },
        { -0.8f, -0.8f, 0.0f, 1.0f,   0.9f, 0.8f, 0.1f, 1.0f },
    };
    D3D12_RESOURCE_DESC vb_desc; memset(&vb_desc, 0, sizeof(vb_desc));
    vb_desc.Dimension = 1; vb_desc.Width = sizeof(verts); vb_desc.Height = 1;
    vb_desc.DepthOrArraySize = 1; vb_desc.MipLevels = 1; vb_desc.SampleCount = 1; vb_desc.Layout = 1;
    if (((FnCreateRes)dev->vtbl[27])(dev, &hp_up, 0, &vb_desc, 0, NULL, &iid, (void **)&vb_res) != 0 || !vb_res) ExitProcess(16);

    typedef HRESULT (*FnMap)(void *, uint32_t, const void *, void **);
    typedef void (*FnUnmap)(void *, uint32_t, const void *);
    typedef uint64_t (*FnGetVA)(void *);
    void *vb_ptr = NULL;
    if (((FnMap)vb_res->vtbl[8])(vb_res, 0, NULL, &vb_ptr) != 0 || !vb_ptr) ExitProcess(17);
    for (size_t i = 0; i < sizeof(verts); i++) ((uint8_t *)vb_ptr)[i] = ((const uint8_t *)verts)[i];
    ((FnUnmap)vb_res->vtbl[9])(vb_res, 0, NULL);

    /* GetCopyableFootprints + READBACK buffer */
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp; memset(&fp, 0, sizeof(fp));
    uint32_t nrows = 0; uint64_t rowsz = 0, total_bytes = 0;
    typedef void (*FnGetFP)(void *, const D3D12_RESOURCE_DESC *, uint32_t, uint32_t, uint64_t, void *, uint32_t *, uint64_t *, uint64_t *);
    ((FnGetFP)dev->vtbl[38])(dev, &rt_desc, 0, 1, 0, &fp, &nrows, &rowsz, &total_bytes);
    if (fp.RowPitch < 256 || total_bytes < 256 * 64) ExitProcess(18);

    D3D12_RESOURCE_DESC rb_desc; memset(&rb_desc, 0, sizeof(rb_desc));
    rb_desc.Dimension = 1; rb_desc.Width = total_bytes; rb_desc.Height = 1;
    rb_desc.DepthOrArraySize = 1; rb_desc.MipLevels = 1; rb_desc.SampleCount = 1; rb_desc.Layout = 1;
    if (((FnCreateRes)dev->vtbl[27])(dev, &hp_rb, 0, &rb_desc, 0, NULL, &iid, (void **)&rb_res) != 0 || !rb_res) ExitProcess(19);

    /* CreateRenderTargetView */
    typedef D3D12_CPU_DESCRIPTOR_HANDLE *(*FnGetCPUStart)(void *, D3D12_CPU_DESCRIPTOR_HANDLE *);
    typedef void (*FnCreateRTV)(void *, void *, const void *, D3D12_CPU_DESCRIPTOR_HANDLE);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_h = {0};
    ((FnGetCPUStart)rtv_heap->vtbl[9])(rtv_heap, &rtv_h);
    ((FnCreateRTV)dev->vtbl[20])(dev, rt_tex, NULL, rtv_h);

    /* Record D3D12 CommandList: Clear blue -> Draw yellow triangle -> CopyTextureRegion to READBACK */
    ComObj *cl = NULL;
    typedef HRESULT (*FnCreateCL)(void *, uint32_t, uint32_t, void *, void *, const GUID *, void **);
    if (((FnCreateCL)dev->vtbl[12])(dev, 0, 0, alloc, pso, &iid, (void **)&cl) != 0 || !cl) ExitProcess(20);

    typedef void (*FnClearRTV)(void *, D3D12_CPU_DESCRIPTOR_HANDLE, const float *, uint32_t, const void *);
    typedef void (*FnSetRS)(void *, void *);
    typedef void (*FnSetVP)(void *, uint32_t, const D3D12_VIEWPORT *);
    typedef void (*FnSetSC)(void *, uint32_t, const D3D12_RECT *);
    typedef void (*FnSetRTs)(void *, uint32_t, const D3D12_CPU_DESCRIPTOR_HANDLE *, int, const void *);
    typedef void (*FnSetTopo)(void *, uint32_t);
    typedef void (*FnSetVBs)(void *, uint32_t, uint32_t, const D3D12_VERTEX_BUFFER_VIEW *);
    typedef void (*FnDraw)(void *, uint32_t, uint32_t, uint32_t, uint32_t);
    typedef void (*FnCopyTex)(void *, const D3D12_TEXTURE_COPY_LOCATION *, uint32_t, uint32_t, uint32_t, const D3D12_TEXTURE_COPY_LOCATION *, const void *);
    typedef HRESULT (*FnClose)(void *);

    float clear_col[4] = { 0.1f, 0.2f, 0.8f, 1.0f };
    ((FnClearRTV)cl->vtbl[48])(cl, rtv_h, clear_col, 0, NULL);
    ((FnSetRS)cl->vtbl[30])(cl, root_sig);
    D3D12_VIEWPORT vp = { 0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f };
    D3D12_RECT sc_rc = { 0, 0, 64, 64 };
    ((FnSetVP)cl->vtbl[21])(cl, 1, &vp);
    ((FnSetSC)cl->vtbl[22])(cl, 1, &sc_rc);
    ((FnSetRTs)cl->vtbl[46])(cl, 1, &rtv_h, 0, NULL);
    ((FnSetTopo)cl->vtbl[20])(cl, 4 /* TRIANGLELIST */);
    D3D12_VERTEX_BUFFER_VIEW vbv = { ((FnGetVA)vb_res->vtbl[11])(vb_res), sizeof(verts), sizeof(Vertex) };
    ((FnSetVBs)cl->vtbl[44])(cl, 0, 1, &vbv);
    ((FnDraw)cl->vtbl[12])(cl, 3, 1, 0, 0);

    D3D12_TEXTURE_COPY_LOCATION dst_loc; memset(&dst_loc, 0, sizeof(dst_loc));
    dst_loc.pResource = rb_res; dst_loc.Type = 1; dst_loc.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION src_loc; memset(&src_loc, 0, sizeof(src_loc));
    src_loc.pResource = rt_tex; src_loc.Type = 0; src_loc.SubresourceIndex = 0;
    ((FnCopyTex)cl->vtbl[16])(cl, &dst_loc, 0, 0, 0, &src_loc, NULL);
    ((FnClose)cl->vtbl[9])(cl);

    /* Submit & Fence sync */
    typedef void (*FnExec)(void *, uint32_t, void **);
    typedef HRESULT (*FnSignal)(void *, void *, uint64_t);
    typedef uint64_t (*FnCompleted)(void *);
    void *lists[1] = { cl };
    ((FnExec)queue->vtbl[10])(queue, 1, lists);
    ((FnSignal)queue->vtbl[14])(queue, fence, 1);
    if (((FnCompleted)fence->vtbl[8])(fence) < 1) { printf("FAIL: fence\n"); ExitProcess(21); }

    /* Read back GPU pixels */
    uint8_t *px = NULL;
    if (((FnMap)rb_res->vtbl[8])(rb_res, 0, NULL, (void **)&px) != 0 || !px) ExitProcess(22);
    const uint8_t *c_px = px + 2 * fp.RowPitch + 2 * 4;
    const uint8_t *t_px = px + 32 * fp.RowPitch + 32 * 4;
    int clear_ok = (c_px[0] >= 20 && c_px[0] <= 32 && c_px[1] >= 45 && c_px[1] <= 58 && c_px[2] >= 195 && c_px[2] <= 212);
    int tri_ok   = (t_px[0] >= 220 && t_px[0] <= 238 && t_px[1] >= 195 && t_px[1] <= 212 && t_px[2] >= 20 && t_px[2] <= 32);
    ((FnUnmap)rb_res->vtbl[9])(rb_res, 0, NULL);

    /* D3D12 Compute Shader (cs_5_0) GPU test: out[i] = in[i] * 3 + 7 for i = 0..15 */
    DxbcBlob cs_bc;
    build_dxbc_compute(&cs_bc);
    uint8_t cs_rp[32]; memset(cs_rp, 0, sizeof(cs_rp));
    w32(cs_rp + 0, 4); /* D3D12_ROOT_PARAMETER_TYPE_UAV */
    uint8_t cs_rs_desc[32]; memset(cs_rs_desc, 0, sizeof(cs_rs_desc));
    w32(cs_rs_desc + 0, 1);
    w64(cs_rs_desc + 8, (uint64_t)(size_t)cs_rp);
    ComObj *cs_blob = NULL, *cs_rs = NULL, *cs_pso = NULL, *uav_res = NULL;
    if (D3D12SerializeRootSignature(cs_rs_desc, 1, (void **)&cs_blob, NULL) != 0 || !cs_blob) ExitProcess(24);
    if (((FnCreateRS)dev->vtbl[16])(dev, 0, ((FnBlobPtr)cs_blob->vtbl[3])(cs_blob),
                                    ((FnBlobSz)cs_blob->vtbl[4])(cs_blob), &iid, (void **)&cs_rs) != 0 || !cs_rs)
        ExitProcess(25);
    uint8_t cpso_desc[32]; memset(cpso_desc, 0, sizeof(cpso_desc));
    w64(cpso_desc + 0x00, (uint64_t)(size_t)cs_rs);
    w64(cpso_desc + 0x08, (uint64_t)(size_t)cs_bc.buf);
    w64(cpso_desc + 0x10, cs_bc.len);
    typedef HRESULT (*FnCreateCPSO)(void *, const void *, const GUID *, void **);
    if (((FnCreateCPSO)dev->vtbl[11])(dev, cpso_desc, &iid, (void **)&cs_pso) != 0 || !cs_pso) ExitProcess(26);

    D3D12_RESOURCE_DESC uav_desc; memset(&uav_desc, 0, sizeof(uav_desc));
    uav_desc.Dimension = 1; uav_desc.Width = 64; uav_desc.Height = 1;
    uav_desc.DepthOrArraySize = 1; uav_desc.MipLevels = 1; uav_desc.SampleCount = 1; uav_desc.Layout = 1; uav_desc.Flags = 4;
    if (((FnCreateRes)dev->vtbl[27])(dev, &hp_def, 0, &uav_desc, 0, NULL, &iid, (void **)&uav_res) != 0 || !uav_res) ExitProcess(27);
    uint32_t *uav_ptr = NULL;
    if (((FnMap)uav_res->vtbl[8])(uav_res, 0, NULL, (void **)&uav_ptr) != 0 || !uav_ptr) ExitProcess(28);
    for (uint32_t i = 0; i < 16; i++) uav_ptr[i] = i;

    typedef HRESULT (*FnResetCL)(void *, void *, void *);
    typedef void (*FnSetCSRS)(void *, void *);
    typedef void (*FnSetCSUAV)(void *, uint32_t, uint64_t);
    typedef void (*FnDispatch)(void *, uint32_t, uint32_t, uint32_t);
    ((FnResetCL)cl->vtbl[10])(cl, alloc, cs_pso);
    ((FnSetCSRS)cl->vtbl[29])(cl, cs_rs);
    ((FnSetCSUAV)cl->vtbl[41])(cl, 0, ((FnGetVA)uav_res->vtbl[11])(uav_res));
    ((FnDispatch)cl->vtbl[14])(cl, 4, 1, 1); /* 4 groups * 4 threads = 16 */
    ((FnClose)cl->vtbl[9])(cl);
    ((FnExec)queue->vtbl[10])(queue, 1, lists);
    ((FnSignal)queue->vtbl[14])(queue, fence, 2);

    int cs_ok = 1;
    for (uint32_t i = 0; i < 16; i++) {
        if (uav_ptr[i] != i * 3u + 7u) cs_ok = 0;
    }

    uint32_t rt_tier = 0, mesh_tier = 0;
    int dxr_ok = test_dxr_mesh(dev, queue, alloc, cl, fence, vb_res, &iid, &rt_tier, &mesh_tier);

    printf("D3D12_SMOKE64 %s gpu='%s' uma=%u sm=0x%x sc=%u->%u clear=(%u,%u,%u) tri=(%u,%u,%u) cs=(%u,%u,%u) dxr=%u mesh=%u\n",
           (clear_ok && tri_ok && cs_ok && dxr_ok) ? "PASS" : "FAIL", gpu, arch[2], sm, bb0, bb1,
           c_px[0], c_px[1], c_px[2], t_px[0], t_px[1], t_px[2], uav_ptr[0], uav_ptr[5], uav_ptr[15],
           rt_tier, mesh_tier);
    ExitProcess((clear_ok && tri_ok && cs_ok && dxr_ok) ? 0 : 23);
    return 0;
}

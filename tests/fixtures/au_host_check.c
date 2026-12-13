#include <AudioToolbox/AudioToolbox.h>
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *(*AUFactoryFn)(const AudioComponentDescription *);
typedef OSStatus (*InitFn)(void *);
typedef OSStatus (*GetPropFn)(void *, AudioUnitPropertyID, AudioUnitScope, AudioUnitElement, void *, UInt32 *);
typedef OSStatus (*GetParamFn)(void *, AudioUnitParameterID, AudioUnitScope, AudioUnitElement, AudioUnitParameterValue *);
typedef OSStatus (*SetParamFn)(void *, AudioUnitParameterID, AudioUnitScope, AudioUnitElement, AudioUnitParameterValue, UInt32);
typedef OSStatus (*RenderFn)(void *, AudioUnitRenderActionFlags *, const AudioTimeStamp *, UInt32, UInt32, AudioBufferList *);

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: au_host_check <component_bin>\n"); return 2; }
    void *dl = dlopen(argv[1], RTLD_NOW);
    if (!dl) { fprintf(stderr, "dlopen failed: %s\n", dlerror()); return 1; }
    AUFactoryFn fac = (AUFactoryFn)dlsym(dl, "RecompVST2AUFactory");
    if (!fac) { fprintf(stderr, "missing RecompVST2AUFactory\n"); return 1; }

    AudioComponentDescription desc = { 'aufx', 'gain', 'Rcmp', 0, 0 };
    AudioComponentPlugInInterface *iface = (AudioComponentPlugInInterface *)fac(&desc);
    AudioComponentInstance dummy = (AudioComponentInstance)(uintptr_t)0x1;
    if (!iface || iface->Open(iface, dummy) != noErr) { fprintf(stderr, "AU Open failed\n"); return 1; }

    InitFn fn_init = (InitFn)iface->Lookup(kAudioUnitInitializeSelect);
    GetPropFn fn_getp = (GetPropFn)iface->Lookup(kAudioUnitGetPropertySelect);
    GetParamFn fn_gp = (GetParamFn)iface->Lookup(kAudioUnitGetParameterSelect);
    SetParamFn fn_sp = (SetParamFn)iface->Lookup(kAudioUnitSetParameterSelect);
    RenderFn fn_ren = (RenderFn)iface->Lookup(kAudioUnitRenderSelect);

    if (!fn_init || fn_init(iface) != noErr) { fprintf(stderr, "AU Initialize failed\n"); return 1; }

    AudioUnitParameterInfo pinfo;
    UInt32 psz = sizeof(pinfo);
    if (fn_getp(iface, kAudioUnitProperty_ParameterInfo, kAudioUnitScope_Global, 0, &pinfo, &psz) != noErr) {
        fprintf(stderr, "GetProperty ParameterInfo failed\n"); return 1;
    }

    fn_sp(iface, 0, kAudioUnitScope_Global, 0, 0.5f, 0);
    float got_gain = 0.0f;
    fn_gp(iface, 0, kAudioUnitScope_Global, 0, &got_gain);

    float bufL[64], bufR[64];
    for (int i = 0; i < 64; i++) { bufL[i] = 0.8f; bufR[i] = -0.4f; }
    struct { UInt32 mNumberBuffers; AudioBuffer mBuffers[2]; } abl;
    abl.mNumberBuffers = 2;
    abl.mBuffers[0].mNumberChannels = 1; abl.mBuffers[0].mDataByteSize = sizeof(bufL); abl.mBuffers[0].mData = bufL;
    abl.mBuffers[1].mNumberChannels = 1; abl.mBuffers[1].mDataByteSize = sizeof(bufR); abl.mBuffers[1].mData = bufR;

    AudioUnitRenderActionFlags flags = 0;
    AudioTimeStamp ts; memset(&ts, 0, sizeof(ts));
    if (fn_ren(iface, &flags, &ts, 0, 64, (AudioBufferList *)&abl) != noErr) {
        fprintf(stderr, "AU Render failed\n"); return 1;
    }

    int ok = (strcmp(pinfo.name, "Gain") == 0) &&
             (fabsf(got_gain - 0.5f) < 1e-5f) &&
             (fabsf(bufL[0] - 0.4f) < 1e-5f) &&
             (fabsf(bufR[63] - (-0.2f)) < 1e-5f);
    printf("VST2_AU_SMOKE %s param='%s' gain=%.2f outL=%.3f outR=%.3f\n",
           ok ? "PASS" : "FAIL", pinfo.name, got_gain, bufL[0], bufR[63]);
    iface->Close(iface);
    return ok ? 0 : 1;
}

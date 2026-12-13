#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct AEffect AEffect;
typedef intptr_t (*AudioMasterCb)(AEffect *effect, int32_t op, int32_t idx, intptr_t val, void *ptr, float opt);

struct AEffect {
    int32_t magic;
    intptr_t (*dispatcher)(AEffect *, int32_t, int32_t, intptr_t, void *, float);
    void (*process)(AEffect *, float **, float **, int32_t);
    void (*setParameter)(AEffect *, int32_t, float);
    float (*getParameter)(AEffect *, int32_t);
    int32_t numPrograms;
    int32_t numParams;
    int32_t numInputs;
    int32_t numOutputs;
    int32_t flags;
    intptr_t res1, res2;
    int32_t initialDelay;
    int32_t realQualities, offQualities;
    float ioRatio;
    void *object;
    void *user;
    int32_t uniqueID;
    int32_t version;
    void (*processReplacing)(AEffect *, float **, float **, int32_t);
    void (*processDoubleReplacing)(AEffect *, double **, double **, int32_t);
    char future[56];
};

typedef struct {
    AEffect eff;
    float gain;
    float sample_rate;
    int32_t block_size;
    int32_t active;
} GainPlug;

static intptr_t plug_dispatcher(AEffect *e, int32_t op, int32_t idx, intptr_t val, void *ptr, float opt) {
    GainPlug *p = (GainPlug *)e->object;
    switch (op) {
        case 0: return 1; /* effOpen */
        case 1: free(p); return 0; /* effClose */
        case 8: /* effGetParamName */
            if (ptr && idx == 0) strcpy((char *)ptr, "Gain");
            return 1;
        case 10: p->sample_rate = opt; return 1; /* effSetSampleRate */
        case 11: p->block_size = (int32_t)val; return 1; /* effSetBlockSize */
        case 12: p->active = (int32_t)val; return 1; /* effMainsChanged */
        case 45: if (ptr) strcpy((char *)ptr, "GainSmoke"); return 1;
        default: return 0;
    }
}

static void plug_set_param(AEffect *e, int32_t idx, float val) {
    GainPlug *p = (GainPlug *)e->object;
    if (idx == 0) p->gain = val;
}

static float plug_get_param(AEffect *e, int32_t idx) {
    GainPlug *p = (GainPlug *)e->object;
    return (idx == 0) ? p->gain : 0.0f;
}

static void plug_process_replacing(AEffect *e, float **ins, float **outs, int32_t frames) {
    GainPlug *p = (GainPlug *)e->object;
    float g = p->gain;
    for (int32_t i = 0; i < frames; i++) {
        outs[0][i] = ins[0][i] * g;
        outs[1][i] = ins[1][i] * g;
    }
}

__attribute__((visibility("default")))
AEffect *VSTPluginMain(AudioMasterCb host) {
    intptr_t ver = host ? host(NULL, 1, 0, 0, NULL, 0.0f) : 0;
    if (ver < 2000) return NULL;
    GainPlug *p = (GainPlug *)calloc(1, sizeof(GainPlug));
    p->gain = 1.0f;
    p->sample_rate = 44100.0f;
    p->block_size = 512;
    p->eff.magic = 0x56737450; /* 'VstP' */
    p->eff.dispatcher = plug_dispatcher;
    p->eff.setParameter = plug_set_param;
    p->eff.getParameter = plug_get_param;
    p->eff.processReplacing = plug_process_replacing;
    p->eff.numPrograms = 1;
    p->eff.numParams = 1;
    p->eff.numInputs = 2;
    p->eff.numOutputs = 2;
    p->eff.flags = 16; /* effFlagsCanReplacing */
    p->eff.object = p;
    p->eff.uniqueID = 0x4761696E;
    p->eff.version = 1000;
    return &p->eff;
}

// Experimental SPIR-V 1.3 pass, based on the algorithm described by
// KingsmanZer0 in Dimi-Sama/OrbitalsPCRecomp#2 (comment 7183991749).
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Input is a translated compute module. NULL leaves the original intact.
static uint32_t *warp_sync(const uint32_t *w, uint64_t n, uint64_t *out_n,
                           unsigned *controls, unsigned *memory) {
    if (!w || n < 6 || w[0] != 0x07230203 || w[1] != 0x10300 ||
        !w[3] || w[3] > 0x3ffffd || n > 16000000) return NULL;
    enum { READ=1, WRITE=2, RESET=3 };
    uint32_t bound=w[3], u32=0, scope=0, sem=0, *out=NULL;
    uint64_t first=0;
    // Per-ID: pointer type, pointer value, pending store on block entry.
    uint8_t *ids=calloc(bound, 3), *access=calloc(n, 1);
    if (!ids || !access) goto done;
    uint8_t *ptr=ids+bound, *pending=ptr+bound;
    int compute=0, seen=0;
    for (uint64_t i=5; i<n; i+=w[i]>>16) {
        const uint32_t *p=w+i;
        unsigned op=*p&65535, len=*p>>16;
        if (!len || i+len>n) goto done;
        if (op==15 && len>=4) compute=p[1]==5;
        if (op==21 && len==4 && p[2]==32 && !p[3]) u32=p[1];
        if (op==43 && len==4 && p[1]==u32) {
            if (p[3]==3) scope=p[2];
            if (p[3]==0x108) sem=p[2];
        }
        if (op==54 && !first) first=i;
        // Leave the translator's explicitly laid-out shared arrays alone
        // (VUID-StandaloneSpirv-None-10684). Reuse pending until CFG analysis.
        if (op==71 && len==4 && p[2]==6 && p[1]<bound) pending[p[1]]=1;
        if (op==32 && len==4 && p[1]<bound && p[2]==4) {
            if (p[3]<bound && pending[p[3]]) goto done;
            ids[p[1]]=1;
        }
        if ((op==59 || op==65 || op==66 || op==67 || op==70 || op==83 || op==245) &&
            len>=3 && p[1]<bound && p[2]<bound && ids[p[1]]) ptr[p[2]]=1;
        if (op==61 && len>=4 && p[3]<bound && ptr[p[3]]) access[i]=READ;
        if (op==62 && len>=3 && p[1]<bound && ptr[p[1]]) access[i]=WRITE;
        seen |= access[i];
        if (op==224 || op==225) access[i]=RESET;
        if (op==248 && (len!=2 || p[1]>=bound)) goto done;
        if (op==249 && (len!=2 || p[1]>=bound)) goto done;
        if (op==250 && (len<4 || p[2]>=bound || p[3]>=bound)) goto done;
        if (op==251) goto done; // unsupported switch operand widths
    }
    if (!compute || !first || !u32 || seen!=(READ|WRITE)) goto done;
    memset(pending,0,bound);

    // Propagate a pending write through empty blocks and loop back edges.
    // The first shared access consumes it; a new write starts another.
    int changed;
    do {
        changed=0;
        int dirty=0;
        for (uint64_t i=first; i<n; i+=w[i]>>16) {
            unsigned op=w[i]&65535;
            if (op==248) dirty=pending[w[i+1]];
            if (access[i]) dirty=access[i]==WRITE;
            if (!dirty || (op!=249 && op!=250)) continue;
            for (unsigned k=op==249?1:2; k<=(op==249?1:3); ++k) {
                uint32_t dst=w[i+k];
                if (!pending[dst]) pending[dst]=changed=1;
            }
        }
    } while (changed);

    unsigned last=0, incoming=0, nc=0, nm=0;
    for (uint64_t i=first; i<n; i+=w[i]>>16) {
        if ((w[i]&65535)==248) last=0, incoming=pending[w[i+1]];
        unsigned a=access[i];
        if (!a) continue;
        access[i]=0;
        if (a!=RESET) {
            if (incoming) access[i]=225, ++nm;
            else if (last && last!=a) access[i]=224, ++nc;
        }
        incoming=0;
        last=a==RESET?0:a;
    }
    if (!nc && !nm) goto done;
    out=malloc((n+8+4ull*nc+3ull*nm)*sizeof *out);
    if (!out) goto done;
    memcpy(out,w,first*sizeof *out);
    uint64_t j=first;
    if (!scope) {
        scope=out[3]++;
        out[j++]=(4u<<16)|43; out[j++]=u32; out[j++]=scope; out[j++]=3;
    }
    if (!sem) {
        sem=out[3]++;
        out[j++]=(4u<<16)|43; out[j++]=u32; out[j++]=sem; out[j++]=0x108;
    }
    for (uint64_t i=first; i<n; i+=w[i]>>16) {
        if (access[i]==224) {
            out[j++]=(4u<<16)|224; out[j++]=scope; out[j++]=scope; out[j++]=sem;
        } else if (access[i]==225) {
            out[j++]=(3u<<16)|225; out[j++]=scope; out[j++]=sem;
        }
        unsigned len=w[i]>>16;
        memcpy(out+j,w+i,len*sizeof *out);
        j+=len;
    }
    *out_n=j; *controls=nc; *memory=nm;
done:
    free(ids); free(access);
    return out;
}

// Road Works 1.1.3: curved road grade. Road-mode grade sticks are a chain (vertex vector + int32 index list at tris+0x48)
// that the game's evaluator (+0x58B540, 6 call sites) reads as straight segments. Every call is hooked: the mod builds a
// smooth curve through the sticks (centripetal Catmull-Rom in plan, monotone cubic through the marks in height, both
// continuous in tangent), samples it every 0.5 m, and adds to the game's own height the difference between the curve and
// the straight chain at that point. The grade grid, the grade hold and the guidance all read the same numbers.
// Nothing is written: sticks and saves stay stock.
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <cmath>
#include "modloader.h"
#include "imgui.h"
#include "mod_controls.h"
#include "mod_settings.h"
#define MOD "road_works"
#define GAME_ID "8bc760ee0dcf"
#define RVA_EVAL 0x58B540u
static const uint32_t kSites[6] = { 0xD2B521, 0xD2B6D9, 0xD2BB47, 0xD2BC0C, 0xD2BCB6, 0xD2BEE4 };

static const MLApi* ml;
static volatile int g_on = 1;
static volatile int g_user = 1;   // the 'curved roads' setting

typedef struct { float x, z, h, pad[3]; } Vtx;      // the game's 0x18-byte area vertex
#define MAXC   512          // sticks in one road
#define MAXRUN 16           // roads in one area
#define STEP   0.5          // metres between curve samples
#define CELL   2.0          // metres, bucket grid
#define RINGS  40           // search up to 80 m from the curve

// ---- one road: its sticks and the dense curve with a bucket grid
typedef struct {
    int ns; double sx[MAXC], sz[MAXC], sh[MAXC];       // the sticks (straight chain)
    int hasEnd; double endSlope[2];                    // slope of the surrounding terrain at the first / last stick (along the road)
    int nq; float *qx, *qz, *qh;                       // the curve samples
    int *head, *next; int gw, gh; double minx, minz, cell;
} Run;
typedef struct { void* key; uint64_t hash; DWORD used; int nr; Run run[MAXRUN]; } Chain;
#define NCACHE 6
#define CURVE_REACH 30.0      // the curves stop this far from the player (metres), about where the game's own lines stop
#define CURVE_FADE 5.0        // and fade out over the last metres
// the colour with its opacity lowered near the limit, in 16 steps so that the line can still be drawn in long pieces; 0 = not drawn
static unsigned int Fade(unsigned int col, double dist) {
    double a = (CURVE_REACH - dist) / CURVE_FADE; if (a >= 1) return col; if (a <= 0) return 0;
    unsigned int step = (unsigned int)(a * 16 + 0.5), al = ((col >> 24) * step) / 16;
    return al ? (col & 0x00FFFFFFu) | (al << 24) : 0;
}
static Chain g_cache[NCACHE];
static CRITICAL_SECTION g_cs;

static void FreeRun(Run* r) { free(r->qx); free(r->qz); free(r->qh); free(r->head); free(r->next); memset(r, 0, sizeof *r); }
static void FreeChain(Chain* c) { for (int i = 0; i < c->nr; i++) FreeRun(&c->run[i]); c->nr = 0; c->key = 0; c->hash = 0; }

// centripetal Catmull-Rom (Barry-Goldman) between P1 and P2, t in 0..1
static void CR(const double* p0, const double* p1, const double* p2, const double* p3, double u, double* out) {
    double t0 = 0, t1 = t0 + sqrt(hypot(p1[0] - p0[0], p1[1] - p0[1])), t2 = t1 + sqrt(hypot(p2[0] - p1[0], p2[1] - p1[1])), t3 = t2 + sqrt(hypot(p3[0] - p2[0], p3[1] - p2[1]));
    const double e = 1e-4;
    if (t1 - t0 < e) t1 = t0 + e; if (t2 - t1 < e) t2 = t1 + e; if (t3 - t2 < e) t3 = t2 + e;
    double t = t1 + (t2 - t1) * u;
    for (int k = 0; k < 2; k++) {
        double a1 = (t1 - t) / (t1 - t0) * p0[k] + (t - t0) / (t1 - t0) * p1[k];
        double a2 = (t2 - t) / (t2 - t1) * p1[k] + (t - t1) / (t2 - t1) * p2[k];
        double a3 = (t3 - t) / (t3 - t2) * p2[k] + (t - t2) / (t3 - t2) * p3[k];
        double b1 = (t2 - t) / (t2 - t0) * a1 + (t - t0) / (t2 - t0) * a2;
        double b2 = (t3 - t) / (t3 - t1) * a2 + (t - t1) / (t3 - t1) * a3;
        out[k] = (t2 - t) / (t2 - t1) * b1 + (t - t1) / (t2 - t1) * b2;
    }
}
// monotone cubic (Fritsch-Carlson / PCHIP) slopes through (s_i, h_i)
static void Slopes(int n, const double* s, const double* h, double* m) {
    double d[MAXC], w[MAXC];
    for (int i = 0; i < n - 1; i++) { w[i] = s[i + 1] - s[i]; if (w[i] < 1e-9) w[i] = 1e-9; d[i] = (h[i + 1] - h[i]) / w[i]; }
    if (n == 2) { m[0] = m[1] = d[0]; return; }
    for (int i = 1; i < n - 1; i++) {
        if (d[i - 1] * d[i] <= 0) m[i] = 0;
        else { double w1 = 2 * w[i] + w[i - 1], w2 = w[i] + 2 * w[i - 1]; m[i] = (w1 + w2) / (w1 / d[i - 1] + w2 / d[i]); }
    }
    for (int e = 0; e < 2; e++) {      // ends: shape-preserving three-point slope
        int i0 = e ? n - 1 : 0, i1 = e ? n - 2 : 1, i2 = e ? n - 3 : 2; double h0 = e ? w[n - 2] : w[0], h1 = e ? w[n - 3] : w[1], d0 = e ? d[n - 2] : d[0], d1 = e ? d[n - 3] : d[1];
        double v = ((2 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
        if (v * d0 <= 0) v = 0; else if (d0 * d1 <= 0 && fabs(v) > 3 * fabs(d0)) v = 3 * d0;
        m[i0] = v; (void)i1; (void)i2;
    }
}

static int Shape(Run* r) {
    int n = r->ns;
    // plan curve
    double P[MAXC + 2][2];
    for (int i = 0; i < n; i++) { P[i + 1][0] = r->sx[i]; P[i + 1][1] = r->sz[i]; }
    P[0][0] = 2 * P[1][0] - P[2][0]; P[0][1] = 2 * P[1][1] - P[2][1];
    P[n + 1][0] = 2 * P[n][0] - P[n - 1][0]; P[n + 1][1] = 2 * P[n][1] - P[n - 1][1];
    int cap = 16; for (int i = 0; i < n - 1; i++) cap += (int)(hypot(r->sx[i + 1] - r->sx[i], r->sz[i + 1] - r->sz[i]) / STEP * 1.6) + 4;
    if (cap > 400000) return 0;
    double* X = (double*)malloc(sizeof(double) * cap * 2); if (!X) return 0;
    double* Z = X + cap; int nq = 0, node[MAXC];
    for (int i = 0; i < n - 1; i++) {
        double L = hypot(r->sx[i + 1] - r->sx[i], r->sz[i + 1] - r->sz[i]);
        int steps = (int)ceil(L * 1.3 / STEP); if (steps < 1) steps = 1;
        node[i] = nq;
        for (int k = 0; k < steps; k++) { double o[2]; CR(P[i], P[i + 1], P[i + 2], P[i + 3], (double)k / steps, o); if (nq < cap - 1) { X[nq] = o[0]; Z[nq] = o[1]; nq++; } }
    }
    node[n - 1] = nq; X[nq] = r->sx[n - 1]; Z[nq] = r->sz[n - 1]; nq++;
    // arclength along the curve, and the height profile along it
    double* S = (double*)malloc(sizeof(double) * nq); if (!S) { free(X); return 0; }
    S[0] = 0; for (int k = 1; k < nq; k++) S[k] = S[k - 1] + hypot(X[k] - X[k - 1], Z[k] - Z[k - 1]);
    double ss[MAXC], m[MAXC]; for (int i = 0; i < n; i++) ss[i] = S[node[i]];
    Slopes(n, ss, r->sh, m);
    if (r->hasEnd) {     // the road leaves and arrives along the ground, within 15 points of grade of the first / last stretch
        double d0 = (r->sh[1] - r->sh[0]) / fmax(ss[1] - ss[0], 1e-6), d1 = (r->sh[n - 1] - r->sh[n - 2]) / fmax(ss[n - 1] - ss[n - 2], 1e-6);
        double a = r->endSlope[0], b = r->endSlope[1];
        if (a > d0 + 0.15) a = d0 + 0.15; if (a < d0 - 0.15) a = d0 - 0.15;
        if (b > d1 + 0.15) b = d1 + 0.15; if (b < d1 - 0.15) b = d1 - 0.15;
        m[0] = a; m[n - 1] = b;
    }
    r->qx = (float*)malloc(4 * nq); r->qz = (float*)malloc(4 * nq); r->qh = (float*)malloc(4 * nq);
    if (!r->qx || !r->qz || !r->qh) { free(S); free(X); return 0; }
    for (int i = 0; i < n - 1; i++) {
        double L = ss[i + 1] - ss[i]; if (L < 1e-9) L = 1e-9;
        for (int k = node[i]; k <= node[i + 1] && k < nq; k++) {
            double u = (S[k] - ss[i]) / L, u2 = u * u, u3 = u2 * u;
            double h = (2 * u3 - 3 * u2 + 1) * r->sh[i] + (u3 - 2 * u2 + u) * L * m[i] + (-2 * u3 + 3 * u2) * r->sh[i + 1] + (u3 - u2) * L * m[i + 1];
            r->qh[k] = (float)h;
        }
    }
    for (int k = 0; k < nq; k++) { r->qx[k] = (float)X[k]; r->qz[k] = (float)Z[k]; }
    r->nq = nq;
    // bucket grid over the curve segments
    double mnx = 1e30, mnz = 1e30, mxx = -1e30, mxz = -1e30;
    for (int k = 0; k < nq; k++) { if (X[k] < mnx) mnx = X[k]; if (X[k] > mxx) mxx = X[k]; if (Z[k] < mnz) mnz = Z[k]; if (Z[k] > mxz) mxz = Z[k]; }
    double cell = CELL; while (((mxx - mnx) / cell + 3) * ((mxz - mnz) / cell + 3) > 4e6) cell *= 2;
    r->cell = cell; r->minx = mnx - cell; r->minz = mnz - cell;
    r->gw = (int)((mxx - mnx) / cell) + 3; r->gh = (int)((mxz - mnz) / cell) + 3;
    r->head = (int*)malloc(sizeof(int) * r->gw * r->gh); r->next = (int*)malloc(sizeof(int) * nq * 6);
    free(S); free(X);
    if (!r->head || !r->next) return 0;
    for (int i = 0; i < r->gw * r->gh; i++) r->head[i] = -1;
    // segment k (k..k+1) goes in every cell its box covers; entries are (cell list) nodes: next[] holds [segment, link] pairs
    int ne = 0, maxe = nq * 3;
    int* ent = r->next;
    for (int k = 0; k < nq - 1; k++) {
        int x0 = (int)((fmin(r->qx[k], r->qx[k + 1]) - r->minx) / cell), x1 = (int)((fmax(r->qx[k], r->qx[k + 1]) - r->minx) / cell);
        int z0 = (int)((fmin(r->qz[k], r->qz[k + 1]) - r->minz) / cell), z1 = (int)((fmax(r->qz[k], r->qz[k + 1]) - r->minz) / cell);
        for (int cz = z0; cz <= z1; cz++) for (int cx = x0; cx <= x1; cx++) {
            if (cx < 0 || cz < 0 || cx >= r->gw || cz >= r->gh || ne >= maxe) continue;
            ent[ne * 2] = k; ent[ne * 2 + 1] = r->head[cz * r->gw + cx]; r->head[cz * r->gw + cx] = ne; ne++;
        }
    }
    return 1;
}

static int BuildRun(Run* r, const Vtx* v, const int* idx, int n) {
    r->ns = n; r->hasEnd = 0;
    for (int i = 0; i < n; i++) { r->sx[i] = v[idx[i]].x; r->sz[i] = v[idx[i]].z; r->sh[i] = v[idx[i]].h; }
    return Shape(r);
}
// nearest point of the curve: returns 1 with the height there and the squared distance
static int CurveAt(const Run* r, double x, double z, double* h, double* d2out) {
    int cx = (int)floor((x - r->minx) / r->cell), cz = (int)floor((z - r->minz) / r->cell);
    if (cx < -RINGS || cz < -RINGS || cx >= r->gw + RINGS || cz >= r->gh + RINGS) return 0;
    double best = 1e30, bh = 0;
    for (int ring = 0; ring <= RINGS; ring++) {
        int xa = cx - ring, xb = cx + ring, za = cz - ring, zb = cz + ring;
        for (int j = za; j <= zb; j++) {
            if (j < 0 || j >= r->gh) continue;
            int edgeRow = (j == za || j == zb);
            for (int i = xa; i <= xb; i += (edgeRow || ring == 0) ? 1 : (xb - xa)) {
                if (i < 0 || i >= r->gw) continue;
                for (int e = r->head[j * r->gw + i]; e >= 0; e = r->next[e * 2 + 1]) {
                    int k = r->next[e * 2];
                    double ax = r->qx[k], az = r->qz[k], dx = r->qx[k + 1] - ax, dz = r->qz[k + 1] - az, L2 = dx * dx + dz * dz;
                    double t = L2 > 1e-12 ? ((x - ax) * dx + (z - az) * dz) / L2 : 0; if (t < 0) t = 0; if (t > 1) t = 1;
                    double px = ax + dx * t - x, pz = az + dz * t - z, d2 = px * px + pz * pz;
                    if (d2 < best) { best = d2; bh = r->qh[k] + (r->qh[k + 1] - r->qh[k]) * t; }
                }
            }
        }
        if (best < 1e29 && sqrt(best) <= ring * r->cell) break;
    }
    if (best > 1e29) return 0;
    *h = bh; *d2out = best; return 1;
}
// nearest point of the straight chain (what the game computes)
static int g_endcap;
static int StraightAt(const Run* r, double x, double z, double* h, double* d2out) {
    double best = 1e30, bh = 0; g_endcap = 0;
    for (int q = 0; q < r->ns - 1; q++) {
        double ax = r->sx[q], az = r->sz[q], dx = r->sx[q + 1] - ax, dz = r->sz[q + 1] - az, L2 = dx * dx + dz * dz;
        double t = L2 > 1e-12 ? ((x - ax) * dx + (z - az) * dz) / L2 : 0; if (t < 0) t = 0; if (t > 1) t = 1;
        double px = ax + dx * t - x, pz = az + dz * t - z, d2 = px * px + pz * pz;
        if (d2 < best) { best = d2; bh = r->sh[q] + (r->sh[q + 1] - r->sh[q]) * t; g_endcap = (q == 0 && t <= 0) || (q == r->ns - 2 && t >= 1); }
    }
    if (best > 1e29) return 0; *h = bh; *d2out = best; return 1;
}
// curve minus straight chain, over every road of the area
static double Delta(const Chain* c, double x, double z, double* straightH, double* straightD2) {
    double bc = 1e30, hc = 0, bs = 1e30, hs = 0;
    for (int i = 0; i < c->nr; i++) {
        double h, d2;
        if (CurveAt(&c->run[i], x, z, &h, &d2) && d2 < bc) { bc = d2; hc = h; }
        if (StraightAt(&c->run[i], x, z, &h, &d2) && d2 < bs) { bs = d2; hs = h; }
    }
    if (straightH) *straightH = hs; if (straightD2) *straightD2 = bs;
    if (bc > 1e29 || bs > 1e29) return 0;
    return hc - hs;
}

// ---- the chain behind a (verts, tris) pair
static int ReadVec(const void* v, size_t elem, uintptr_t* b, int* n) {   // (begin, count) in this build; (begin, end) is accepted too
    uintptr_t p = ((const uintptr_t*)v)[0], q = ((const uintptr_t*)v)[1];
    if (!p) { *b = 0; *n = 0; return 1; }
    if (q < 0x1000000) { *b = p; *n = (int)q; return 1; }
    if (q >= p && q - p < 0x10000000) { *b = p; *n = (int)((q - p) / elem); return 1; }
    return 0;
}
static uint64_t Fnv(uint64_t h, const void* d, size_t n) { const uint8_t* p = (const uint8_t*)d; for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; } return h; }

static int g_logged, g_chainsLogged;
static volatile LONG g_calls, g_used, g_pads;
static double g_maxDiff, g_maxEnd; static LONG g_samples; static double g_wx, g_wz, g_wd, g_wh, g_ws;

static Chain* GetChain(void* verts, void* tris) {
    uintptr_t vb, ib, tb; int nv, ni, nt;
    if (!ReadVec(verts, sizeof(Vtx), &vb, &nv) || !ReadVec((uint8_t*)tris + 0x48, 4, &ib, &ni) || !ReadVec(tris, 12, &tb, &nt)) return 0;
    if (nt != 0) { g_pads++; return 0; }                    // a pad (triangles): stock
    if (nv < 2 || ni < 2 || nv > 100000 || ni > 100000 || !vb || !ib) return 0;
    const Vtx* v = (const Vtx*)vb; const int* idx = (const int*)ib;
    uint64_t hash = 1469598103934665603ULL;
    for (int i = 0; i < ni; i++) { int k = idx[i]; hash = Fnv(hash, &k, 4); if (k >= 0 && k < nv) hash = Fnv(hash, &v[k], 12); }
    int slot = -1, old = 0; DWORD oldest = 0xFFFFFFFF;
    for (int i = 0; i < NCACHE; i++) {
        if (g_cache[i].key == verts && g_cache[i].hash == hash) { g_cache[i].used = GetTickCount(); return &g_cache[i]; }
        if (g_cache[i].used < oldest) { oldest = g_cache[i].used; old = i; }
        if (g_cache[i].key == verts) slot = i;
    }
    if (slot < 0) slot = old;
    Chain* c = &g_cache[slot]; FreeChain(c);
    int i = 0;
    while (i < ni && c->nr < MAXRUN) {
        while (i < ni && (idx[i] < 0 || idx[i] >= nv)) i++;
        int j = i; while (j < ni && idx[j] >= 0 && idx[j] < nv) j++;
        int n = j - i; if (n > MAXC) n = MAXC;
        if (n >= 2 && BuildRun(&c->run[c->nr], v, idx + i, n)) c->nr++;
        i = j;
    }
    c->key = verts; c->hash = hash; c->used = GetTickCount();
    if (g_chainsLogged < 12) {
        g_chainsLogged++;
        for (int r = 0; r < c->nr; r++) {
            const Run* R = &c->run[r]; double dev = 0; double len = 0;
            for (int k = 0; k < R->nq; k += 4) { double h, d2; if (StraightAt(R, R->qx[k], R->qz[k], &h, &d2) && d2 > dev) dev = d2; }
            for (int k = 0; k + 1 < R->nq; k++) len += hypot(R->qx[k + 1] - R->qx[k], R->qz[k + 1] - R->qz[k]);
            double slen = 0; for (int q = 0; q + 1 < R->ns; q++) slen += hypot(R->sx[q + 1] - R->sx[q], R->sz[q + 1] - R->sz[q]);
            ml->Log(MOD, "road %p: %d sticks, curve %d samples, length %.1f m (straight %.1f m), farthest from the straight chain %.2f m", verts, R->ns, R->nq, len, slen, sqrt(dev));
        }
        if (!c->nr) ml->Log(MOD, "chain %p: %d vertices, %d indices, no road with 2 sticks", verts, nv, ni);
    }
    return c;
}

typedef char (*EvalFn)(void*, void*, void*, float, float, float*, float*, float*);
static EvalFn g_orig[6];
static volatile LONG g_faults;
static void Adjust(void* verts, void* tris, float x, float z, float* h, float* dhdx, float* dhdz) {
    Chain* c = GetChain(verts, tris); if (!c || !c->nr) return;
    double sh, sd2; double d = Delta(c, x, z, &sh, &sd2);
    if (sd2 < 4.0 && g_samples < 100000) {                     // check my straight model against the game's own number, within 2 m of a road
        double diff = fabs((double)*h - sh); g_samples++;
        if (g_endcap) { if (diff > g_maxEnd) g_maxEnd = diff; }
        else if (diff > g_maxDiff) { g_maxDiff = diff; g_wx = x; g_wz = z; g_wd = sqrt(sd2); g_wh = *h; g_ws = sh; }
        if (g_samples == 300 || g_samples == 3000 || g_samples == 30000) ml->Log(MOD, "after %ld samples within 2 m of a road: largest gap game vs my straight chain %.4f m along the road (at %.1f, %.1f, %.2f m off, game %.3f mine %.3f), %.4f m past its ends", (long)g_samples, g_maxDiff, g_wx, g_wz, g_wd, g_wh, g_ws, g_maxEnd);
    }
    g_used++;
    *h += (float)d;
    if (dhdx) *dhdx += (float)((Delta(c, x + 0.125, z, 0, 0) - Delta(c, x - 0.125, z, 0, 0)) * 4.0);
    if (dhdz) *dhdz += (float)((Delta(c, x, z + 0.125, 0, 0) - Delta(c, x, z - 0.125, 0, 0)) * 4.0);
}
static char Eval(int k, void* verts, void* tris, void* cfg, float x, float z, float* h, float* dx, float* dz) {
    char r = g_orig[k](verts, tris, cfg, x, z, h, dx, dz);
    g_calls++;
    if (!r || !g_on || !g_user || !verts || !tris || !h) return r;
    EnterCriticalSection(&g_cs);
    __try { Adjust(verts, tris, x, z, h, dx, dz); }
    __except (EXCEPTION_EXECUTE_HANDLER) { if (++g_faults == 1) ml->Log(MOD, "fault reading a road chain; curves off after 20 faults"); if (g_faults >= 20) g_on = 0; }
    LeaveCriticalSection(&g_cs);
    return r;
}
#define E(k) static char E##k(void* v, void* t, void* c, float x, float z, float* h, float* dx, float* dz) { return Eval(k, v, t, c, x, z, h, dx, dz); }
E(0) E(1) E(2) E(3) E(4) E(5)
static void* const kMine[6] = { (void*)E0, (void*)E1, (void*)E2, (void*)E3, (void*)E4, (void*)E5 };

#define RVA_GROUND 0xD19C30u      // float Ground(site, x, z): the terrain surface (same call the C.A.E.G. mod uses)
typedef float (*GroundFn)(uintptr_t, float, float);
static void TerrainEnds(uintptr_t site) {
    GroundFn gnd = (GroundFn)((uint8_t*)ml->game + RVA_GROUND);
    EnterCriticalSection(&g_cs);
    for (int c = 0; c < NCACHE; c++) for (int i = 0; i < g_cache[c].nr; i++) {
        Run* r = &g_cache[c].run[i]; if (r->hasEnd || r->ns < 3) continue;
        double sl[2];
        for (int e = 0; e < 2; e++) {
            int a = e ? r->ns - 1 : 0, b = e ? r->ns - 2 : 1;
            double dx = r->sx[a] - r->sx[b], dz = r->sz[a] - r->sz[b], L = hypot(dx, dz); if (L < 1e-6) { sl[e] = 0; continue; }
            dx /= L; dz /= L;                                   // outward, away from the road
            float g1 = gnd(site, (float)(r->sx[a] + dx * 4), (float)(r->sz[a] + dz * 4)), g2 = gnd(site, (float)(r->sx[a] + dx * 12), (float)(r->sz[a] + dz * 12));
            double so = (isfinite(g1) && isfinite(g2)) ? (g2 - g1) / 8.0 : 0.0;
            if (so > 0.6) so = 0.6; if (so < -0.6) so = -0.6;
            sl[e] = e ? so : -so;                               // slope along the road's direction
        }
        double oh[MAXC];   // keep the sticks, rebuild the curve with the terrain slopes at the ends
        (void)oh;
        r->endSlope[0] = sl[0]; r->endSlope[1] = sl[1]; r->hasEnd = 1;
        free(r->qx); free(r->qz); free(r->qh); free(r->head); free(r->next); r->qx = r->qz = r->qh = 0; r->head = r->next = 0;
        int ok = Shape(r);
        ml->Log(MOD, "road %p stick ends follow the terrain: start slope %+.1f %%, end slope %+.1f %% (%s)", g_cache[c].key, sl[0] * 100, sl[1] * 100, ok ? "curve rebuilt" : "REBUILD FAILED");
        if (!ok) { r->ns = 0; }
    }
    LeaveCriticalSection(&g_cs);
}

// ---- the curved line: the game draws its own string lines straight between the sticks, so ours is drawn over the
// game's Dear ImGui, projected with the game's camera (the camera event: eye +0x4C0 as 3 doubles, yaw / pitch / fov +0x4E0
// as floats; the same numbers the C.A.E.G. mod reads). Sanity checked and logged; off if they look wrong.
static volatile uintptr_t g_cam; static bool g_allocSet; static int g_camState;   // 0 unknown, 1 ok, -1 bad
static void __cdecl OnCamera(uintptr_t cam) { g_cam = cam; }
// colour by the grade over the ground: green on grade, blue = material to add (the grade is above the ground), red = to dig
static ImU32 Shade(int q) {          // q = -10 (dig 0.3 m or more) .. 0 (on grade) .. +10 (fill 0.3 m or more)
    static const float G[3] = { 0.30f, 0.70f, 0.32f }, R[3] = { 0.86f, 0.26f, 0.20f }, B[3] = { 0.25f, 0.45f, 0.95f };
    float t = fabsf((float)q) / 10.0f; const float* E = q < 0 ? R : B; float c[3];
    for (int i = 0; i < 3; i++) c[i] = G[i] + (E[i] - G[i]) * t;
    return IM_COL32((int)(c[0] * 255), (int)(c[1] * 255), (int)(c[2] * 255), 255);
}
static int QOf(double grade, float ground) {
    if (!std::isfinite(ground)) return 0;
    double d = grade - ground, a = fabs(d); if (a < 0.04) return 0;
    double t = (a - 0.04) / 0.26; if (t > 1) t = 1; int q = (int)floor(t * 10 + 0.5); if (q < 1) q = 1;
    return d > 0 ? q : -q;
}
#define RVA_ONFOOT 0xD14640u      // bool OnFoot(site): the local player is on foot
typedef bool (*OnFootFn)(uintptr_t);
#define SITE_KEY 0x1B24u          // site+0x1B24: area index (u32), +0x1B28: stick id
#define RVA_FOLLOW 0x11CA390u      // int Follow(site): the grade group (area 0..7) followed, -1 none
typedef int (*FollowFn)(uintptr_t);
#define SITE_GRID 0x16E60u         // u8: the game has a grade grid to draw this frame
#define RVA_SETTINGS 0xB83820u    // Settings* settings(): the game's settings; int +0x64 = "grade_grid": 0 auto, 1 on, 2 off
typedef const uint8_t* (*SettingsFn)(void);
static int GradeGridOn(void) { const uint8_t* s = ((SettingsFn)((uint8_t*)ml->game + RVA_SETTINGS))(); return s && *(const int32_t*)(s + 0x64) == 1; }

// ---- the game's own lines: its [grade] settings are found in memory by their default values (a run of floats):
//   string lines  string_px 3, string_tie 2, string_half 3, string_run 6, string_buried 0.3  -> string_px = 0 hides them
//   grade grid    grid_reach 30, grid_edge 5, grid_tol 0.03, grid_full 0.3, grid_show 5, grid_fade 1  -> grid_show = 0
static const float kStrP[5] = { 3.0f, 2.0f, 3.0f, 6.0f, 0.3f };
static const float kGridP[6] = { 30.0f, 5.0f, 0.03f, 0.3f, 5.0f, 1.0f };
static float* g_str[8]; static int g_nstr; static float* g_grid[8]; static int g_ngrid;
static volatile LONG g_scanState;      // 0 not started, 1 running, 2 done
static int g_scanTries; static DWORD g_scanAt;
static DWORD WINAPI ScanThread(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    HMODULE self = 0; GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&ScanThread, &self);
    static uint8_t buf[1 << 22];
    MEMORY_BASIC_INFORMATION mbi; uintptr_t a = 0x10000;
    int ns = 0, ng = 0; float* ts[8]; float* tg[8]; LONGLONG t0 = GetTickCount();
    while (a < 0x7FFFFFFE0000ull && VirtualQuery((void*)a, &mbi, sizeof mbi) == sizeof mbi) {
        uintptr_t b = (uintptr_t)mbi.BaseAddress, e = b + mbi.RegionSize;
        bool rw = mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY)) && !(mbi.Protect & PAGE_GUARD) && (mbi.Type == MEM_PRIVATE || mbi.Type == MEM_IMAGE);
        if (rw && !((uintptr_t)self >= b && (uintptr_t)self < e)) {
            for (uintptr_t c = b; c < e; c += sizeof buf - 64) {
                size_t n = (size_t)((e - c) < sizeof buf ? (e - c) : sizeof buf); SIZE_T got = 0;
                if (!ReadProcessMemory(GetCurrentProcess(), (void*)c, buf, n, &got) || got < 24) continue;
                for (size_t i = 0; i + 24 <= got; i += 4) {
                    uint32_t w; memcpy(&w, buf + i, 4);
                    if (w == 0x40400000u && ns < 8 && !memcmp(buf + i, kStrP, sizeof kStrP)) ts[ns++] = (float*)(c + i);
                    else if (w == 0x41F00000u && ng < 8 && !memcmp(buf + i, kGridP, sizeof kGridP)) tg[ng++] = (float*)(c + i);
                }
                if (got < n) break;
            }
        }
        a = e; if (a <= (uintptr_t)mbi.BaseAddress) break;
    }
    for (int i = 0; i < ns; i++) g_str[i] = ts[i]; for (int i = 0; i < ng; i++) g_grid[i] = tg[i];
    g_nstr = ns; g_ngrid = ng;
    ml->Log(MOD, "memory scan for the game's line settings: %d string line sets, %d grade grid sets, %ld ms", ns, ng, (long)(GetTickCount() - t0));
    for (int i = 0; i < ns; i++) ml->Log(MOD, "  string lines at %p (exe+0x%llX)", (void*)ts[i], (unsigned long long)((uintptr_t)ts[i] - (uintptr_t)ml->game));
    for (int i = 0; i < ng; i++) ml->Log(MOD, "  grade grid at %p (exe+0x%llX)", (void*)tg[i], (unsigned long long)((uintptr_t)tg[i] - (uintptr_t)ml->game));
    InterlockedExchange(&g_scanState, 2);
    return 0;
}
static void GameLines(bool hide) {      // hide: zero the width of the string lines and the grid's show distance; else put the game's numbers back
    if (g_scanState == 0) { InterlockedExchange(&g_scanState, 1); CreateThread(0, 0, ScanThread, 0, 0, 0); return; }
    if (g_scanState != 2) return;
    if (!g_nstr && !g_ngrid) { DWORD now = GetTickCount(); if (g_scanTries < 6 && now - g_scanAt > 10000) { g_scanTries++; g_scanAt = now; InterlockedExchange(&g_scanState, 1); CreateThread(0, 0, ScanThread, 0, 0, 0); } return; }
    for (int i = 0; i < g_nstr; i++) { float* f = g_str[i]; __try { f[0] = hide ? 0.0f : 3.0f; } __except (EXCEPTION_EXECUTE_HANDLER) { g_str[i] = g_str[--g_nstr]; i--; } }
    for (int i = 0; i < g_ngrid; i++) { float* f = g_grid[i]; __try { f[4] = hide ? 0.0f : 5.0f; } __except (EXCEPTION_EXECUTE_HANDLER) { g_grid[i] = g_grid[--g_ngrid]; i--; } }
}
static int g_curState = -2;
static bool OverlayDraw(uintptr_t site);
static bool g_ovLocked; static bool g_hideGame;
static void Overlay(uintptr_t site) {
    bool shown = false; g_hideGame = false;
    __try { shown = OverlayDraw(site); } __except (EXCEPTION_EXECUTE_HANDLER) { if (g_ovLocked) { g_ovLocked = false; LeaveCriticalSection(&g_cs); } g_camState = -1; ml->Log(MOD, "fault drawing the curved line: off"); }
    GameLines(shown || g_hideGame);
}
static bool OverlayDraw(uintptr_t site) {
    uintptr_t cam = g_cam; if (!cam || g_camState < 0 || !site) return false;
    MLImGui g; if (!ml->ImGui || !ml->ImGui(&g) || !g.context) return false;
    if (!g_allocSet) { ImGui::SetAllocatorFunctions((ImGuiMemAllocFunc)g.alloc, (ImGuiMemFreeFunc)g.free, g.user); g_allocSet = true; }
    ImGui::SetCurrentContext((ImGuiContext*)g.context);
    double eye[3]; float a[3];
    memcpy(eye, (const void*)(cam + 0x4C0), sizeof eye); memcpy(a, (const void*)(cam + 0x4E0), sizeof a);
    double yaw = a[0], pitch = a[1], fov = a[2];
    if (g_camState == 0) {
        bool ok = std::isfinite(eye[0]) && std::isfinite(eye[1]) && std::isfinite(eye[2]) && fabs(eye[0]) < 1e5 && fabs(eye[1]) < 1e4 && fabs(eye[2]) < 1e5 &&
                  std::isfinite(yaw) && std::isfinite(pitch) && fabs(pitch) < 1.7 && std::isfinite(fov) && fov > 0.3 && fov < 160;
        ml->Log(MOD, "camera %p: eye %.2f %.2f %.2f, yaw %.3f, pitch %.3f, fov %.3f (%s)", (void*)cam, eye[0], eye[1], eye[2], yaw, pitch, fov, ok ? "ok" : "NOT plausible: the curved line is not drawn");
        g_camState = ok ? 1 : -1; if (!ok) return false;
    }
    // the road to show: with a stake in hand (on foot, the stick tool: site+0xA88 == 1), or with a stick selected
    // (site+0x1B24 = its area). The area is the selected stick's, else the one the next stick goes into (site+0x1A58).
    // An area's vectors: verts at site+0x1658 + 0x20 * area, triangles at site+0x1750 + 0x60 * area (0..7).
    bool onFoot = ((OnFootFn)((uint8_t*)ml->game + RVA_ONFOOT))(site) != 0;
    int tool = *(const int32_t*)(site + 0xA88);
    int keyArea = *(const int32_t*)(site + SITE_KEY);
    bool held = tool == 1 || !onFoot;      // in a machine (with its grid shown, checked below) the roads are shown, stake taken before boarding or not
    // In a machine: only with "Grade grid" on, and only if the game really draws its grid for this machine. Its grid builder
    // (exe+0xF08D80) leaves site+0x16E60 at 1 when it has a grid to draw, and at 0 for the machines that have none.
    if (!onFoot && !(GradeGridOn() && *(const uint8_t*)(site + SITE_GRID) != 0)) return false;
    // On foot: the selected stick's group, else the one the next stick goes into. In a machine: the group chosen in its panel, as the game
    // resolves it for its own grid (-1 for "Level", the nearest one for "Nearest", else the colour picked).
    int area = !onFoot ? ((FollowFn)((uint8_t*)ml->game + RVA_FOLLOW))(site) : keyArea >= 0 ? keyArea : *(const int32_t*)(site + 0x1A58);
    static const Run* runs[MAXRUN]; int nruns = 0, state = 0;
    if ((held || keyArea >= 0) && area >= 0 && area < 8) {       // a road group is current: the game's straight lines go, ours replace them (a pad keeps the game's)
        const uint8_t* ar0 = (const uint8_t*)(site + 0x1650 + 0x20 * (uintptr_t)area);
        int nst = *(const int32_t*)(ar0 + 0x10);
        g_hideGame = nst == 0 || (ar0[0] == 1 && *(const uint64_t*)(site + 0x1750 + 0x60 * (uintptr_t)area + 8) == 0 && nst != 1);   // no stick at all: hidden in pad mode too   // exactly one stick: the game's line stays
    }
    EnterCriticalSection(&g_cs); g_ovLocked = true;
    if ((held || keyArea >= 0) && area >= 0 && area < 8) {
        uint8_t* ar = (uint8_t*)(site + 0x1650 + 0x20 * (uintptr_t)area);
        int nstk = *(const int32_t*)(ar + 0x10);
        if (nstk <= 0) state = 3;                                        // nothing placed yet
        else {
            Chain* ch = GetChain((void*)(site + 0x1658 + 0x20 * (uintptr_t)area), (void*)(site + 0x1750 + 0x60 * (uintptr_t)area));
            if (ch && ch->nr) { for (int i = 0; i < (onFoot ? 1 : ch->nr); i++) runs[nruns++] = &ch->run[i]; state = 1; } else state = 2;
        }
    }
    int sig = state * 1000 + (held ? 100 : 0) + (keyArea >= 0 ? 10 : 0) + (onFoot ? 1 : 0) + tool * 10000;
    if (sig != g_curState) { static int n; if (n++ < 60) ml->Log(MOD, "state: %s; stake in hand %d, on foot %d, tool %d, selected stick %d, area %d, mode byte %d, sticks %d", state == 0 ? "no stake in hand, no stick selected: no line" : state == 1 ? "a road: its line is drawn" : state == 2 ? "not a road (a pad, or one stick): no line" : "no stick placed yet: no line", held, onFoot, tool, keyArea >= 0, area, (area >= 0 && area < 8) ? *(const uint8_t*)(site + 0x1650 + 0x20 * (uintptr_t)area) : -1, (area >= 0 && area < 8) ? *(const int32_t*)(site + 0x1660 + 0x20 * (uintptr_t)area) : -1); g_curState = sig; }
    if (!nruns) { g_ovLocked = false; LeaveCriticalSection(&g_cs); return false; }
    double fovDeg = fov < 3.2 ? fov * 180.0 / 3.14159265358979 : fov;             // radians or degrees
    ImVec2 ds = ImGui::GetIO().DisplaySize; if (ds.x < 10 || ds.y < 10) { g_ovLocked = false; LeaveCriticalSection(&g_cs); return false; }
    double cp = cos(pitch), f[3] = { sin(yaw) * cp, sin(pitch), -cos(yaw) * cp };
    double r[3] = { -f[2], 0, f[0] }, rl = sqrt(r[0] * r[0] + r[2] * r[2]); if (rl < 1e-6) { g_ovLocked = false; LeaveCriticalSection(&g_cs); return false; } r[0] /= rl; r[2] /= rl;
    double u[3] = { r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0] };
    double foc = (ds.y * 0.5) / tan(0.5 * fovDeg * 3.14159265358979 / 180.0);
    float k = g.scale > 0 ? g.scale : 1.0f;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();    // under the game's own windows: the pause menu covers it
    GroundFn gnd = (GroundFn)((uint8_t*)ml->game + RVA_GROUND);
    struct Pr { static bool P(const double* eyeP, const double* r_, const double* u_, const double* f_, ImVec2 ds_, double foc_, double x, double y, double z, ImVec2* out) {
        double d[3] = { x - eyeP[0], y - eyeP[1], z - eyeP[2] };
        double px = d[0] * r_[0] + d[1] * r_[1] + d[2] * r_[2], py = d[0] * u_[0] + d[1] * u_[1] + d[2] * u_[2], pz = d[0] * f_[0] + d[1] * f_[1] + d[2] * f_[2];
        if (pz < 0.3 || pz > 160) return false;
        *out = ImVec2((float)(ds_.x * 0.5 + px / pz * foc_), (float)(ds_.y * 0.5 - py / pz * foc_)); return true; } };
    for (int ri = 0; ri < nruns; ri++) {
    const Run* R = runs[ri];
    if (!R->qx) continue;
    double me[3]; if (!ml->PlayerPos(site, me)) { me[0] = eye[0]; me[2] = eye[2]; }      // drawn up to CURVE_REACH metres from the player
    // the road line, coloured along its length
    {
        static ImVec2 pts[4096]; int n = 0; unsigned int cur = 0;
        for (int q = 0; q < R->nq; q++) {
            ImVec2 sp; double d = hypot(R->qx[q] - me[0], R->qz[q] - me[2]); bool vis = d < CURVE_REACH && Pr::P(eye, r, u, f, ds, foc, R->qx[q], R->qh[q] + 0.04, R->qz[q], &sp);
            int qi = QOf(R->qh[q], gnd(site, R->qx[q], R->qz[q]));
            unsigned int col = vis ? Fade(Shade(qi), d) : 0;
            if (col && n < 4095) {
                if (n > 0 && col != cur) { pts[n++] = sp; dl->AddPolyline(pts, n, cur, 0, 4.0f * k); pts[0] = sp; n = 1; }
                else pts[n++] = sp;
                cur = col;
            } else { if (n > 1) dl->AddPolyline(pts, n, cur, 0, 4.0f * k); n = 0; }
        }
        if (n > 1) dl->AddPolyline(pts, n, cur, 0, 4.0f * k);
    }
    // perpendicular lines: at each stick and every 2 m, 3 m each side, coloured along their length
    {
        double nextAt = 0, acc = 0; int stickIdx = 0; double span = 2.0;
        for (int q = 1; q < R->nq; q++) {
            acc += hypot(R->qx[q] - R->qx[q - 1], R->qz[q] - R->qz[q - 1]);
            bool atStick = false;
            for (int s2 = stickIdx; s2 < R->ns; s2++) if (hypot(R->qx[q] - R->sx[s2], R->qz[q] - R->sz[s2]) < 0.26) { atStick = true; stickIdx = s2 + 1; break; }
            if (!atStick && acc < nextAt) continue;
            if (acc >= nextAt) nextAt = acc + span;
            double tx = R->qx[q] - R->qx[q - 1], tz = R->qz[q] - R->qz[q - 1], tl = hypot(tx, tz); if (tl < 1e-6) continue; tx /= tl; tz /= tl;
            double nx = -tz, nz = tx, cx = R->qx[q], cz = R->qz[q], ch = R->qh[q] + 0.04;
            if (hypot(cx - me[0], cz - me[2]) >= CURVE_REACH) continue;
            ImVec2 pa, pb; int qPrev = 99; ImVec2 prev; bool pv = false;
            for (int j = -6; j <= 6; j++) {
                double ox = cx + nx * j * 0.5, oz = cz + nz * j * 0.5; ImVec2 sp; bool vis = Pr::P(eye, r, u, f, ds, foc, ox, ch, oz, &sp);
                int qi = QOf(R->qh[q], gnd(site, (float)ox, (float)oz));
                unsigned int col = Fade(Shade(qi), hypot(ox - me[0], oz - me[2]));
                if (vis && pv && col) dl->AddLine(prev, sp, col, 2.0f * k);
                prev = sp; pv = vis; (void)qPrev; (void)pa; (void)pb;
            }
        }
    }
    }
    g_ovLocked = false; LeaveCriticalSection(&g_cs);
    return true;
}

// ---------------------------------------------------------------- Grade reset: put the selected stick back on its base height
// The game's own path, like the C.A.E.G. snap key: it taps the game's mark-height keys (Up / Down) one step at a time until the stick's
// offset is 0 (mark = base). So the change syncs like any stick edit. Needs the stick's panel to be the current one (stick selected).
#define RVA_HI  0x11C4F70u      // u8* Hi(site, key): the highlighted stick's vertex (+0xC base, +0x10 int offset in steps)
#define RVA_ADJ 0x11C54A0u      // char Adj(site): a mark change is in progress (then the pending offset is site+0x1B2C)
#define SITE_PENDING 0x1B2Cu
typedef uint8_t* (*HiFn)(uintptr_t, uint64_t); typedef char (*AdjFn)(uintptr_t);
static volatile LONG g_wantReset, g_canReset;
static uint8_t* g_rV; static int g_rPhase, g_rLast, g_rDir, g_rTries, g_rSettle, g_rRound, g_rSign = 1; static DWORD g_rUntil;
static void Tap(WORD vk, bool down) {
    INPUT in; memset(&in, 0, sizeof in); in.type = INPUT_KEYBOARD; in.ki.wVk = vk; in.ki.wScan = (WORD)MapVirtualKeyA(vk, 0);
    in.ki.dwFlags = KEYEVENTF_EXTENDEDKEY | (down ? 0 : KEYEVENTF_KEYUP); SendInput(1, &in, sizeof in);
}
static bool StickNow(uintptr_t site, uint8_t** pv, int* cur, int* adj) {
    int32_t area = *(const int32_t*)(site + SITE_KEY); if (area < 0) return false;
    uint64_t key = *(const uint64_t*)(site + SITE_KEY);
    uint8_t* v = ((HiFn)((uint8_t*)ml->game + RVA_HI))(site, key); if (!v) return false;
    *adj = ((AdjFn)((uint8_t*)ml->game + RVA_ADJ))(site) != 0;
    *cur = *adj ? *(const int32_t*)(site + SITE_PENDING) : *(const int32_t*)(v + 0x10);
    *pv = v; return true;
}
static void ResetStart(uintptr_t site) {
    uint8_t* v; int cur, adj;
    if (!StickNow(site, &v, &cur, &adj)) { ml->Toast(MS_Tr(MOD, "toast.pick_stick")); return; }
    ml->Log(MOD, "grade reset: offset %d -> 0 (adjusting %d)", cur, adj);
    if (cur == 0) { ml->Toast(MS_Tr(MOD, "toast.at_base")); return; }
    g_rV = v; g_rPhase = 0; g_rLast = cur; g_rDir = -1; g_rTries = 0; g_rSettle = 0; g_rRound = 0; g_rUntil = GetTickCount() + 8000;
    g_rDir = cur < 0 ? 1 : -1;
}
static void ResetStep(uintptr_t site) {
    if (!g_rV) return;
    uint8_t* v = 0; int cur = 0, adj = 0; bool ok = StickNow(site, &v, &cur, &adj);
    WORD key = (g_rDir * g_rSign) > 0 ? VK_UP : VK_DOWN;
    if (!ok || v != g_rV || (LONG)(GetTickCount() - g_rUntil) > 0) { if (g_rPhase) Tap(key, false); g_rPhase = 0; ml->Toast(MS_Tr(MOD, "toast.stopped")); ml->Log(MOD, "grade reset: stopped"); g_rV = 0; return; }
    if (g_rPhase) { Tap(key, false); g_rPhase = 0; return; }
    if (cur == 0) {
        if (adj) { g_rSettle = 0; return; }
        if (++g_rSettle < 20) return;
        int stored = *(const int32_t*)(g_rV + 0x10);
        if (stored != 0 && g_rRound < 4) { g_rRound++; g_rSettle = 0; ml->Log(MOD, "grade reset: the game kept %d, going again", stored); return; }
        ml->Toast(MS_Tr(MOD, stored == 0 ? "toast.done" : "toast.refused")); ml->Log(MOD, "grade reset: done, kept %d", stored); g_rV = 0; return;
    }
    g_rSettle = 0;
    if (g_rTries > 0 && abs(cur) > abs(g_rLast)) { g_rSign = -g_rSign; ml->Log(MOD, "grade reset: the keys run the other way, flipped"); }
    if (++g_rTries > 4000) { g_rV = 0; return; }
    g_rDir = cur < 0 ? 1 : -1; g_rLast = cur;
    Tap((g_rDir * g_rSign) > 0 ? VK_UP : VK_DOWN, true); g_rPhase = 1;
}
static void ResetPress(void*) { InterlockedExchange(&g_wantReset, 1); }
static int ResetActive(void*) { return g_canReset != 0; }
static MCControl g_resetCtl = { MOD, "grade_reset", "grade_reset.label", "grade_reset.desc", "ON FOOT", "Mouse2", ResetPress, ResetActive, 0, 1, "X (tap)" };
static int g_msOk;   // the toggle is registered with Mod Settings (the Settings window, category ROAD WORKS)
static void ToggleCurves(void*) { int v = !g_user; g_user = v; if (g_msOk) MS_Set(MOD, "curved_roads", (float)v); else ml->SetSetting(MOD, "curved roads", v ? "1" : "0"); ml->Toast(MS_Tr(MOD, v ? "toast.curves_on" : "toast.curves_off")); }
static MCControl g_toggleCtl = { MOD, "toggle_curves", "toggle_curves.label", "toggle_curves.desc", "ON FOOT", "none", ToggleCurves, 0, 0, 1, "none" };
static MSEntry g_curvesEnt = { MOD, "category", "curved_roads", "curved_roads.label", "curved_roads.desc", MS_TOGGLE, 0, 1, 1, 0, 0, 0, 0 };
static DWORD WINAPI RegThread(LPVOID) { int a = 0, b = 0, m = 0;
    { char t[16] = {0}; if (ml->Setting(MOD, "curved roads", t, sizeof t) && t[0] == '0') g_curvesEnt.def = 0; }   // keep a choice made before the Settings window had it
    for (int i = 0; i < 240 && !(a && b && m); i++) { if (!a) a = MC_Register(&g_resetCtl); if (!b) b = MC_Register(&g_toggleCtl); if (!m) { m = MS_Register(&g_curvesEnt); g_msOk = m; } if (!(a && b && m)) Sleep(500); } return 0; }
static void ResetFrame(uintptr_t site) {
    bool tool = *(const int32_t*)(site + 0xA88) == 1, onFoot = ((OnFootFn)((uint8_t*)ml->game + RVA_ONFOOT))(site) != 0;
    InterlockedExchange(&g_canReset, tool && onFoot && *(const int32_t*)(site + SITE_KEY) >= 0 && !g_rV);
    if (InterlockedExchange(&g_wantReset, 0) && !g_rV) ResetStart(site);
    ResetStep(site);
}

static void OnFrame(uintptr_t site) {
    { static bool reg; if (!reg) reg = MC_Register(&g_resetCtl) != 0; }
    static DWORD last; DWORD now = GetTickCount();
    if (site) { __try { ResetFrame(site); } __except (EXCEPTION_EXECUTE_HANDLER) { static int f; if (!f++) ml->Log(MOD, "fault in the grade reset"); g_rV = 0; } }
    static DWORD lastSet; if (now - lastSet > 500) { lastSet = now; char t[16] = {0}; if (g_msOk) g_user = MS_Get(MOD, "curved_roads", 1.0f) > 0.5f; else if (ml->Setting(MOD, "curved roads", t, sizeof t) && t[0]) g_user = (t[0] != '0'); }
    if (!g_user) { static bool was = true; if (was) { was = false; ml->Log(MOD, "curved roads off: the game's own lines"); } GameLines(false); return; }
    { static bool was = false; (void)was; }
    if (site && g_on) { __try { TerrainEnds(site); } __except (EXCEPTION_EXECUTE_HANDLER) { LeaveCriticalSection(&g_cs); if (++g_faults == 1) ml->Log(MOD, "fault in the terrain ends"); } }
    if (g_on && site) Overlay(site);
    if (now - last < 20000) return; last = now;
    if (g_calls) ml->Log(MOD, "calls %ld, curved %ld, pads left stock %ld, faults %ld", (long)g_calls, (long)g_used, (long)g_pads, (long)g_faults);
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r) {
    (void)h; (void)r;
    if (why != DLL_PROCESS_ATTACH) return TRUE;
    if (!(ml = MLBind())) return TRUE;
    if (ml->version < 3 || !ml->game_id || strcmp(ml->game_id, GAME_ID)) { ml->Log(MOD, "game id '%s' is not %s: off", ml->version >= 3 && ml->game_id ? ml->game_id : "?", GAME_ID); return TRUE; }
    InitializeCriticalSection(&g_cs);
    CreateThread(0, 0, RegThread, 0, 0, 0);
    ml->Log(MOD, "1.1.3 on game %s, loader %s (API %d)", ml->game_id, ml->loader_version, ml->version);
    int n = 0;
    for (int i = 0; i < 6; i++) { int ok = ml->HookCall(MOD, kSites[i], RVA_EVAL, kMine[i], (void**)&g_orig[i]) && g_orig[i]; if (!ok) g_orig[i] = 0; n += ok; ml->Log(MOD, "hook %d at +0x%X: %s", i, kSites[i], ok ? "in" : "NOT in"); }
    if (n != 6) { ml->Log(MOD, "only %d of 6 hooks in: curves off", n); g_on = 0; }
    ml->Subscribe(MOD, ML_FRAME, (void*)&OnFrame);
    ml->Subscribe(MOD, ML_CAMERA, (void*)&OnCamera);
    return TRUE;
}

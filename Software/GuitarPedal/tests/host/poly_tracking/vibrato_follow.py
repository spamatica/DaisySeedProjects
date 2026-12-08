#!/usr/bin/env python3
"""Vibrato following, per held note of a bench dump (bench --dump DIR, e.g. guitarfm_vibrato_-37.csv).

For each note, from 0.45 s after its onset: the delay (ms) at which the tracked pitch best matches the true pitch,
that correlation, and the depth of the tracked vibrato as a share of the true one. A tracker that averages the
vibrato away shows a small depth; one that follows late shows a long delay.

    python3 tests/host/poly_tracking/vibrato_follow.py DIR/guitarfm_vibrato_-37.csv
"""
import sys, statistics
def load(p):
    rows=[]
    for l in open(p):
        if l.startswith('#'): continue
        t,tr,ou=l.rstrip('\n').split(';')
        rows.append((float(t),[float(x) for x in tr.split()],[float(x) for x in ou.split()]))
    return rows
for name in sys.argv[1:]:
    rows=load(name); segs=[]; cur=None
    for t,tr,ou in rows:
        key=round(tr[0]) if tr else None
        if cur is None or key!=cur[0]:
            if cur and cur[0] is not None: segs.append(cur)
            cur=(key,[])
        cur[1].append((t,tr[0] if tr else None,ou))
    if cur and cur[0] is not None: segs.append(cur)
    print(name.split('/')[-1])
    for k,fr in segs:
        t0=fr[0][0]
        tru=[];out=[]
        for t,tr,ou in fr:
            if t-t0<0.45: continue
            m=[o for o in ou if abs(o-tr)<0.5]
            tru.append(tr); out.append(min(m,key=lambda o:abs(o-tr)) if m else None)
        if sum(o is not None for o in out)<200: print(f"  midi {k}: too few"); continue
        best=(-2,0)
        for lag in range(0,150,2):
            pa=[(tru[i],out[i+lag]) for i in range(len(tru)-lag) if out[i+lag] is not None]
            if len(pa)<100: continue
            c=statistics.correlation([a for a,_ in pa],[b for _,b in pa])
            if c>best[0]: best=(c,lag)
        c,lag=best
        pa=[(tru[i],out[i+lag]) for i in range(len(tru)-lag) if out[i+lag] is not None]
        amp=statistics.pstdev([b for _,b in pa])/max(1e-9,statistics.pstdev([a for a,_ in pa]))
        print(f"  midi {k:3d}: lag {lag:3d} ms  corr {c:5.2f}  depth {amp*100:4.0f}%")

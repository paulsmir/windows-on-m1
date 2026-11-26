#!/usr/bin/env python3
"""GMCPU (2026-11-26): mean/max of each SMC key per bench window (windows.txt "<epoch> <n> <name>_start|_end").

GravityMark windows are cut to +40 s .. end-5 s (steady part); idle windows are taken whole.
Usage: agx_smc_window_summary.py <evidence/lev dir with windows.txt and smc-log.csv>
"""
import csv,sys,datetime as dt
d=sys.argv[1]
win=[l.split() for l in open(d+'/windows.txt') if l.strip()]
st={};w=[]
for t,_,n in win:
    k,e=n.rsplit('_',1); st.setdefault(k,{})[e]=int(t)
rows=[]
for r in csv.DictReader(open(d+'/smc-log.csv')):
    if 'ok' not in r['status']: continue
    t=dt.datetime.strptime(r['utc'],'%Y-%m-%dT%H:%M:%S.%fZ').replace(tzinfo=dt.timezone.utc).timestamp()
    rows.append((t,r['key'],float(r['value'])))
for k,v in st.items():
    if 'start' not in v or 'end' not in v: continue
    a,b=v['start']+40,v['end']-5
    if k.startswith('idle'): a=v['start']
    agg={}
    for t,key,val in rows:
        if a<=t<=b: agg.setdefault(key,[]).append(val)
    f=lambda key:(sum(agg[key])/len(agg[key]),max(agg[key])) if key in agg else (0,0)
    print(f"{k:10s} PSTR {f('PSTR')[0]:5.2f} PHPC {f('PHPC')[0]:5.2f} Tp4z mean {f('Tp4z')[0]:5.1f} max {f('Tp4z')[1]:5.1f} Tc7z {f('Tc7z')[0]:5.1f} TCMz max {f('TCMz')[1]:5.1f}")

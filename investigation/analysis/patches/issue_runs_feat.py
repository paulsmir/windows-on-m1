import sys,re,collections,os
NORM={'threadgroup_load':'lload','threadgroup_store':'lstore','device_load':'load','device_store':'store','mov_imm':'ldimm','jmp_exec_any':'jmp_any'}
def parse(path):
    ours=not path.endswith('.s'); L=[];on=not ours
    for l in open(path,errors='replace'):
        if ours:
            if 'SELECTED MAIN BEGIN' in l: on=True; continue
            if 'SELECTED MAIN END' in l: break
        if on:
            m=re.match(r'\s*([0-9a-f]+):\s+[0-9a-f]+\s+(\S+)\s*(.*)',l)
            if m: L.append((int(m[1],16),NORM.get(m[2],m[2]),m[3]))
    return L,ours
def loops(L,ours):
    addr={x[0] for x in L}; out=[]
    for i,(a,op,args) in enumerate(L):
        if op!='jmp_any': continue
        if ours:
            off=int(args.split()[0])
            for b in (a,L[i+1][0] if i+1<len(L) else a):
                if b+off in addr and b+off<a: out.append((b+off,a)); break
        else:
            t=int(args.split()[0],16)
            if t<a: out.append((t,a))
    return out
def feat(body):
    cn=collections.Counter(x[1] for x in body)
    runs=0;prev=False;gaps=0;sincefirst=None;slack=0;lastissue=None;groups=0;split=0;runs_in_group=0
    for i,x in enumerate(body):
        o=x[1]; isl=(o=='load')
        if isl:
            if not prev: runs+=1; runs_in_group+=1
            lastissue=i
        if o=='wait':
            if runs_in_group:
                groups+=1; split+=runs_in_group-1; slack+=i-lastissue-1; runs_in_group=0
        prev=isl
    return dict(body=len(body),mov=cn['mov'],load=cn['load'],lload=cn['lload'],store=cn['store'],wait=cn['wait'],issue_runs=runs,groups=groups,split=split,slack=slack)
for p in sys.argv[1:]:
    L,ours=parse(p); lp=loops(L,ours)
    print(os.path.basename(p),'total',len(L))
    for t,a in sorted(lp,key=lambda r:r[0]-r[1])[:2]:
        f=feat([x for x in L if t<=x[0]<=a]); print('   ',' '.join(f'{k} {v}' for k,v in f.items()))
print('--- whole kernel / outside loops')
for p in sys.argv[1:]:
    L,ours=parse(p); lp=loops(L,ours)
    f=feat(L); o=feat([x for x in L if not any(t<=x[0]<=a for t,a in lp)])
    print(f'{os.path.basename(p):22s} whole: instrs {f["body"]} load {f["load"]} wait {f["wait"]} runs {f["issue_runs"]} groups {f["groups"]} split {f["split"]} | outside loops: load {o["load"]} runs {o["issue_runs"]} groups {o["groups"]} split {o["split"]}')

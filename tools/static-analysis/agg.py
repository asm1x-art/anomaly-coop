import sys,re,glob,collections,os
# agg.py <tidy out dir> <proj...> : unique warnings (file:line check) over all logs; V=-v prints the last path notes
ROOT=os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','..'))
W=ROOT+'/src/'
OUT=sys.argv.pop(1)
rx=re.compile(r'^(/\S.*?):(\d+):(\d+): warning: (.*) \[([\w.,-]+)\]$')
seen={}
seenl=set()
NOISE={'bugprone-throwing-static-initialization','bugprone-unchecked-string-to-number-conversion','bugprone-inc-dec-in-conditions'}
for p in sys.argv[1:]:
    for f in glob.glob(OUT+'/%s/*.log'%p):
        lines=open(f,errors='replace').read().splitlines()
        for i,l in enumerate(lines):
            m=rx.match(l)
            if not m: continue
            path,ln,col,msg,chk=m.groups(); path=os.path.normpath(path)
            if chk in NOISE: continue
            if not path.startswith(W) or '3rd party' in path: continue
            k=(path[len(W):],int(ln),chk)
            kk=(k[0].lower(),k[1],k[2])
            if kk in seenl: continue
            seenl.add(kk)
            if k in seen: continue
            # trace = following note lines until next warning
            tr=[]
            for l2 in lines[i+1:i+200]:
                if rx.match(l2): break
                mm=re.match(r'^(/\S.*?):(\d+):\d+: note: (.*)$',l2)
                if mm and mm.group(1).startswith(W): tr.append('%s:%s %s'%(mm.group(1)[len(W):],mm.group(2),mm.group(3)))
            seen[k]=(msg,tr)
for k in sorted(seen):
    msg,tr=seen[k]
    print('%s:%d [%s] %s'%(k[0],k[1],k[2],msg))
    if '-v' in os.environ.get('V',''):
        for t in tr[-8:]: print('     ',t)

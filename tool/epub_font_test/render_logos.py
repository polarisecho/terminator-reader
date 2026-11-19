"""Rasterize the supplied AutoCAD DXF geometry without redesigning the logos."""
from pathlib import Path
import math
from PIL import Image, ImageDraw
HERE=Path(__file__).resolve().parent

def read(name):
    lines=(HERE/'assets'/f'{name}.dxf').read_text(encoding='utf-8').splitlines()
    pairs=[(int(lines[i]),lines[i+1].strip()) for i in range(0,len(lines)-1,2)]
    a=pairs.index((2,'ENTITIES')); b=pairs.index((0,'ENDSEC'),a)
    entities=[]
    for code,value in pairs[a+1:b]:
        if code==0: entities.append([value,[]])
        else: entities[-1][1].append((code,value))
    paths=[]
    for kind,data in entities:
        def vals(k): return [float(v) for c,v in data if c==k]
        def one(k,default=0): return next((float(v) for c,v in data if c==k),default)
        def point(x,y): return one(x),one(y)
        if kind in ('ARC','CIRCLE','ELLIPSE'):
            cx,cy=point(10,20)
            if kind=='ELLIPSE':
                ax,ay=point(11,21); ratio=one(40); start,end=one(41),one(42)
                bx,by=-ay*ratio,ax*ratio
            else:
                ax,ay=one(40),0; bx,by=0,one(40)
                start=math.radians(one(50)) if kind=='ARC' else 0
                end=math.radians(one(51)) if kind=='ARC' else math.tau
            while end<=start: end+=math.tau
            paths.append([(cx+ax*math.cos(t)+bx*math.sin(t),cy+ay*math.cos(t)+by*math.sin(t)) for t in [start+(end-start)*i/720 for i in range(721)]])
        elif kind=='LINE': paths.append([point(10,20),point(11,21)])
        elif kind=='LWPOLYLINE':
            assert not vals(42), 'Bulged polylines need arc conversion'
            assert not any(vals(40)+vals(41)+vals(43)), 'Nonzero polyline width'
            points=list(zip(vals(10),vals(20)))
            if int(one(70))&1: points.append(points[0])
            paths.append(points)
        elif kind=='SPLINE':
            degree=int(one(71)); knots=vals(40); control=list(zip(vals(10),vals(20))); weights=vals(41) or [1]*len(control)
            assert len(control)==len(weights) and len(knots)==len(control)+degree+1
            points=[]
            for i in range(721):
                t=knots[degree]+(knots[len(control)]-knots[degree])*i/720
                k=len(control)-1 if i==720 else next(j for j in range(degree,len(control)) if knots[j]<=t<knots[j+1])
                d=[[control[j][0]*weights[j],control[j][1]*weights[j],weights[j]] for j in range(k-degree,k+1)]
                for r in range(1,degree+1):
                    for j in range(degree,r-1,-1):
                        idx=j+k-degree; den=knots[idx+degree-r+1]-knots[idx]
                        alpha=(t-knots[idx])/den if den else 0
                        d[j]=[(1-alpha)*a+alpha*b for a,b in zip(d[j-1],d[j])]
                x,y,w=d[degree]; points.append((x/w,y/w))
            paths.append(points)
        else: raise ValueError(kind)
    return paths

def render(name, paths=None, suffix=''):
    paths=read(name) if paths is None else paths; xs=[x for p in paths for x,y in p]; ys=[y for p in paths for x,y in p]
    lo,bot,hi,top=min(xs),min(ys),max(xs),max(ys)
    w=1100; scale=(w-100)/(hi-lo); h=round((top-bot)*scale+100); ss=3
    im=Image.new('L',(w*ss,h*ss),255); draw=ImageDraw.Draw(im)
    for path in paths:
        draw.line([((50+(x-lo)*scale)*ss,(50+(top-y)*scale)*ss) for x,y in path],fill=0,width=2*ss,joint='curve')
    im=im.resize((w,h),Image.Resampling.LANCZOS); im.save(HERE/'assets'/f'{name}{suffix}.png')
    print(name,len(paths),'entities',im.size)
    # Small image uses the same vector geometry with a stronger display stroke.
    iw=160; ih=max(32,round(h*iw/w)); small=Image.new('L',(iw*4,ih*4),255); d=ImageDraw.Draw(small)
    for path in paths:
        d.line([((50+(x-lo)*scale)*iw/w*4,(50+(top-y)*scale)*iw/w*4) for x,y in path],fill=0,width=5,joint='curve')
    small.resize((iw,ih),Image.Resampling.LANCZOS).save(HERE/'assets'/f'{name}{suffix}-inline.png')
if __name__=='__main__':
    for name in ('logo','dawn'):
        render(name)
        paths=read(name)
        # Isolate the upper motif at the large vertical gap in the CAD drawing.
        lo=min(y for p in paths for x,y in p); hi=max(y for p in paths for x,y in p)
        cutoff=lo+(hi-lo)*0.75
        motif=[p for p in paths if min(y for x,y in p)>cutoff]
        assert motif
        render(name,motif,'-motif')

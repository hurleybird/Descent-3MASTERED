"""Relief and profile restoration for the original Pyro cockpit.

Input: a retail installation. Output: loose files for a separate preview.
Only the Pyro model references the additional material table entry.
"""
import argparse
import math
import struct
from pathlib import Path

import cv2
import numpy as np
from scipy.spatial import Delaunay

from subdivide_oof import read_hog_member


def pk(fmt,*v):
    return struct.pack('<'+fmt,*v)


def unit(a):
    return a/max(np.linalg.norm(a),1e-13)


def chunks(data):
    p=8
    while p<len(data):
        tag,n=struct.unpack_from('<4sI',data,p)
        yield tag,data[p+8:p+8+n]
        p+=8+n
    assert p==len(data)


class Part:
    def __init__(self,b):
        p=72
        for _ in range(2):p+=4+struct.unpack_from('<i',b,p)[0]
        p+=8;p+=4+4*struct.unpack_from('<i',b,p)[0]
        self.header=b[:p]
        n,=struct.unpack_from('<i',b,p);p+=4
        self.xyz=list(np.frombuffer(b,'<f4',3*n,p).reshape(-1,3).astype(float));p+=12*n
        self.norm=list(np.frombuffer(b,'<f4',3*n,p).reshape(-1,3).astype(float));p+=12*n
        self.alpha=list(np.frombuffer(b,'<f4',n,p));p+=4*n
        self.faces=[];nf,=struct.unpack_from('<i',b,p);p+=4
        for _ in range(nf):
            nx,ny,nz,count,tex=struct.unpack_from('<3fii',b,p);p+=20
            mat=struct.unpack_from('<i',b,p)[0] if tex else b[p:p+3];p+=4 if tex else 3
            c=[struct.unpack_from('<iff',b,p+i*12) for i in range(count)]
            p+=count*12;self.faces.append(((nx,ny,nz),mat,c,b[p:p+8]));p+=8
        assert p==len(b)
        self.lookup={}

    def put(self,p,n,a=1.):
        key=tuple(np.round([*p,*n,a],6))
        if key not in self.lookup:
            self.lookup[key]=len(self.xyz);self.xyz.append(p);self.norm.append(n);self.alpha.append(a)
        return self.lookup[key]

    def face(self,mat,corners,out,tail=bytes(8)):
        p,q,r=[self.xyz[c[0]] for c in corners[:3]]
        normal=np.cross(q-p,r-p)
        if np.linalg.norm(normal)<1e-10:return
        if normal@out<0:corners=corners[::-1];normal=-normal
        self.faces.append((unit(normal),mat,corners,tail))

    def serialize(self):
        assert len(self.xyz)<2500,len(self.xyz)
        b=bytearray(self.header+pk('i',len(self.xyz)))
        for arr in (self.xyz,self.norm,self.alpha):
            b.extend(np.asarray(arr,dtype='<f4').tobytes())
        b.extend(pk('i',len(self.faces)))
        for no,m,c,tail in self.faces:
            tex=isinstance(m,int);b.extend(pk('3fii',*no,len(c),tex))
            b.extend(pk('i',m) if tex else m)
            for v in c:b.extend(pk('iff',*v))
            b.extend(tail)
        return bytes(b)


def unpack_bitmap(b):
    assert b[2]==122
    p=b.index(0,3)+11
    w,h=struct.unpack_from('<HH',b,p);p+=6
    a=[]
    while len(a)<w*h:
        run,v=struct.unpack_from('<BH',b,p);p+=3
        a.extend([v]*(run or 1))
    a=np.array(a).reshape(h,w)
    return np.uint8(np.stack([(a>>j)&31 for j in (10,5,0)],axis=-1)*(255/31))


def bitmap(im,name):
    levels=[im]
    while len(levels[-1])>1:levels.append(cv2.resize(levels[-1],None,fx=.5,fy=.5,interpolation=cv2.INTER_AREA))
    out=bytearray(b'\0\0\x7a'+name+b'\0'+bytes([len(levels)])+bytes(9)+pk('HHBB',im.shape[1],len(im),32,40))
    for a in levels:
        a=a.astype(np.uint16)>>3
        v=(32768|(a[:,:,0]<<10)|(a[:,:,1]<<5)|a[:,:,2]).ravel()
        edges=np.r_[0,np.flatnonzero(v[1:]!=v[:-1])+1,len(v)]
        for i,j in zip(edges,edges[1:]):
            while i<j:
                n=min(250,j-i);out.extend(pk('BH',0 if n==1 else n,v[i]));i+=n
    return out


def artwork(rgb):
    # Coordinates are on the unmirrored 128px retail painting. Use the same
    # continuous height field for the printed finish and the physical surface.
    S=4; N=128*S
    y,x=(np.mgrid[:N,:N]+.5)/S
    rgb=cv2.resize(rgb,(N,N),interpolation=cv2.INTER_LANCZOS4).astype(float)
    # Reinforce the scanned colours locally, not a recolour of the blue enamel.
    rgb+=.42*(rgb-cv2.GaussianBlur(rgb,(0,0),2.6))
    height=np.zeros((N,N));samples=[]
    grain=np.random.default_rng(128).normal(0,2.4,(N,N))
    def path(pts,r,h,metal):
        distance=np.full_like(x,1e3)
        hx=np.zeros_like(x);hy=hx.copy()
        pts=np.asarray(pts,dtype=float)
        for a,b in zip(pts,pts[1:]):
            v=b-a;t=np.clip(((x-a[0])*v[0]+(y-a[1])*v[1])/(v@v),0,1)
            xx=x-a[0]-t*v[0];yy=y-a[1]-t*v[1];d=np.hypot(xx,yy)
            closer=d<distance
            hx[closer]=xx[closer]/r;hy[closer]=yy[closer]/r
            distance=np.minimum(distance,d)
            perp=unit(np.array([-v[1],v[0]]))
            for f in np.linspace(0,1,max(2,math.ceil(np.linalg.norm(v)/8)+1)):
                for off in [-1,0,1]:samples.append(a+v*f+off*r*perp)
        u=np.clip(1-(distance/r)**2,0,1)
        z=np.sqrt(u)*h
        height[:]+=z
        # Preserve variations from the painting under the finish. Reconstruct
        # the cylindrical highlight across (not along) each narrow fitting.
        root=np.sqrt(u); worn=np.clip(rgb.mean(axis=2)-72,-35,45)
        sheen=np.clip(.82*root-.48*hy-.30*hx,0,1)
        value=.42+.46*sheen+.31*sheen**12
        colour=np.array(metal)[None,None,:]*value[:,:,None]+(.36*worn+grain)[:,:,None]
        alpha=.87*np.clip((r+.06-distance)*4,0,1)
        shadow=np.exp(-((distance-r-.25)/.49)**2)
        rgb[:]=rgb*(1-.21*shadow[:,:,None])*(1-alpha[:,:,None])+colour*alpha[:,:,None]
    # Cast bronze corner reinforcement, with a soft roll on its existing lip.
    def plate(pts,h,width):
        mask=np.zeros((N,N),np.uint8)
        cv2.fillPoly(mask,[np.int32(np.array(pts)*S)],1)
        dist=cv2.distanceTransform(mask,cv2.DIST_L2,5)/S
        z=np.clip(dist/width,0,1);height[:]+=h*(1-(1-z)**2)
        for a,b in zip(pts,pts[1:]+pts[:1]):
            a=np.array(a);b=np.array(b)
            for t in np.linspace(0,1,max(2,math.ceil(np.linalg.norm(b-a)/5))):
                samples.append(a*(1-t)+b*t)
    plate([(42,21.4),(52,18.2),(107.5,12.5),(114.3,23.5),(106.4,45.7),
           (103.8,44.6),(103.3,30),(96.1,22.2)],.0055,1.15)
    path([(13.2,121),(8.1,104),(8.8,89),(10.2,69),(11.6,48),(12.5,41)],3.85,.006,(101,68,48))
    for shift in (0,2.55):
        path([(14.1+shift,36.4),(23.2+shift,24.3),(31+shift,17.8),
              (43.8+shift,12.3),(51,10.2+shift),(73,7.8+shift),(99.2,5.2+shift)],
             .92,.0026,(120,108,130))
    # Each of the brass wraps travels diagonally across the original grip.
    for yy in (48.4,52.6,56.8,61.1,76.0,80.5,85.4,90.0):
        xx=11.2-(yy-48)*.071
        path([(xx-4.9,yy-1.35),(xx-.8,yy-.1),(xx+4.1,yy+1.35)],.91,.0021,(178,150,107))
    for xx,yy in [(51,10.6),(75,8),(98.7,5.6)]:
        path([(xx-.1,yy-2),(xx+.25,yy+2.6)],.61,.0018,(160,139,101))
    # Fresnel-like highlight here is painted material relief for the original
    # ambient-lit cockpit; it isn't a light source or an emissive overlay.
    dy,dx=np.gradient(cv2.GaussianBlur(height,(0,0),1.1)*S)
    shade=np.clip(-dx*2800-dy*3500,-16,21)
    rgb+=shade[:,:,None]
    # Flush fasteners on the wedge-shaped bronze retaining plate. A half-turn
    # of the slot between heads avoids a stamped-on/repeating read.
    for xx,yy,angle in [(73.8,19.4,.25),(105.8,18.4,-.8)]:
        u,v=x-xx,y-yy;d=np.hypot(u,v)
        rgb+=(-45*np.exp(-((d-1.04)/.21)**2)+22*np.exp(-((d-.78)/.22)**2)
              -37*np.exp(-((u*math.sin(angle)+v*math.cos(angle))/.17)**2)*(d<.74))[:,:,None]
    return np.uint8(np.clip(rgb,0,255)),height,np.asarray(samples)


def relief(model,field,features):
    src=model.faces;model.faces=[]
    # Always point outward, including the mirrored housing. Using a common
    # displacement vector keeps the skin closed across the stock UV triangles.
    direction=np.array([0.,-.81915,.57358])
    edges={}
    for _,mat,c,_ in src:
        if mat!=6:continue
        for a,b in zip(c,c[1:]+c[:1]):
            key=tuple(sorted((a[0],b[0])))
            edges.setdefault(key,[]).append(np.array([a[1:],b[1:]])*128+[0,128])
    boundary=[v[0] for v in edges.values() if len(v)==1]
    def sample(p):
        q=np.clip(np.rint(p*4-.5).astype(int),0,511)
        h=field[q[:,1],q[:,0]]
        distance=np.full(len(p),3.)
        for a,b in boundary:
            v=b-a;t=np.clip((p-a)@v/max(1e-10,v@v),0,1)
            distance=np.minimum(distance,np.linalg.norm(p-a-t[:,None]*v,axis=1))
        return h*np.clip(distance/2.5,0,1)
    for face in src:
        n,mat,c,tail=face
        if mat!=6:
            model.faces.append(face);continue
        for j in range(1,len(c)-1):
            tri=[c[i] for i in (0,j,j+1)]
            xyz=np.array([model.xyz[v[0]] for v in tri])
            norms=np.array([model.norm[v[0]] for v in tri])
            uv=np.array([v[1:] for v in tri])*128+[0,128]
            # Both houses use the same artwork; the stock OOF mirrors the
            # texture by reversing winding, not by changing material identity.
            A=(uv[1:]-uv[0]).T
            if abs(np.linalg.det(A))<1e-6:
                model.faces.append((n,16,tri,tail));continue
            inv=np.linalg.inv(A)
            edge=[uv]
            # Shared stock edges receive a canonical subdivision; don't
            # create hairline cracks by letting different faces round their
            # independently authored UV lengths up to different counts.
            for a,b in zip(uv,np.roll(uv,-1,axis=0)):
                t=np.linspace(0,1,math.ceil(round(np.linalg.norm(b-a),2)/7)+1)[1:-1,None]
                edge.append(a+(b-a)*t)
            p=np.vstack(edge+[features])
            w=(p-uv[0])@inv.T
            interior=(w.min(axis=1)>1e-5)&(w.sum(axis=1)<1-1e-5)
            interior[:sum(len(v) for v in edge)]=True
            p=np.unique(np.round(p[interior],6),axis=0)
            w=(p-uv[0])@inv.T;w=np.column_stack([1-w.sum(axis=1),w])
            h=sample(p)
            if not h.any():
                model.faces.append((n,16,tri,tail))
                continue
            points=w@xyz+h[:,None]*direction
            co=[(model.put(pt,unit(no)),float(u/128),float(v/128-1))
                for pt,no,(u,v) in zip(points,w@norms,p)]
            for s in Delaunay(p).simplices:
                a,b,d=p[s];det=(b[0]-a[0])*(d[1]-a[1])-(d[0]-a[0])*(b[1]-a[1])
                if abs(det)>1e-4:model.face(16,[co[i] for i in s],np.array(n),tail)


def rail(m,left):
    # Sections copied from the retail pentagonal tube. Preserve its crooked
    # centerline, changing only its harsh section, mitres and the open cut end.
    sg=1 if left else -1
    z=[-.07416,.31691,.69979,1.33504]
    centers=np.array([[-.07203,-.23408,z[0]],[-.18147,.01018,z[1]],
                      [-.00237,.05497,z[2]],[.14721,-.16155,z[3]]])
    radii=[.03568,.01242,.01920,.03568]
    pivot=np.array([-.111,-.15457,-.11572])
    # Stock shaft sweeps into a narrower formed toe and disappears into the
    # rotating casing. No floating cylinder between two unconnected meshes.
    section=[(pivot+[-.047,0,0],.016,-.17),
             (pivot+[-.012,0,0],.016,-.13),
             (pivot+[-.009,0,0],.022,-.12),
             (pivot+[-.004,-.001,.001],.023,-.10),
             (pivot+[.006,-.007,.005],.025,-.08),
             (pivot+[.016,-.024,.016],.027,-.05),
             (centers[0]+[-.002,.033,.007],.033,0)]
    for i in (1,2):
        for t in (-.06,0,.06):
            k=i+(-1 if t<0 else 1);blend=abs(t)
            section.append((centers[i]*(1-blend)+centers[k]*blend,
                            radii[i]*(1-blend)+radii[k]*blend,i+t))
    section.append((centers[3],radii[3],3.))
    m.faces=[];rings=[];N=12
    for k,(center,r,t) in enumerate(section):
        tangent=unit(section[min(k+1,len(section)-1)][0]-section[max(0,k-1)][0])
        # The tube turns INTO its bearing. Section planes follow its tangent;
        # a stack of XY rings would end in a pinched, paper-thin cap here.
        right=unit(np.cross([0,1,0],tangent))
        up=unit(np.cross(tangent,right))
        ring=[]
        for j in range(N):
            a=j*math.tau/N;no=(right*math.cos(a)+up*math.sin(a))*[sg,1,1]
            p=center*[sg,1,1]+no*r
            ring.append(m.put(p,no))
        rings.append(ring)
    for k,(aa,bb) in enumerate(zip(rings,rings[1:])):
        for i in range(N):
            j=(i+1)%N
            cc=[(aa[i],i/N,-section[k][2]),(aa[j],(i+1)/N,-section[k][2]),
                (bb[j],(i+1)/N,-section[k+1][2]),(bb[i],i/N,-section[k+1][2])]
            m.face(18,cc,m.norm[aa[i]]+m.norm[aa[j]])
    for i in range(1,N-1):
        m.face(4,[(rings[0][j],.5,.5) for j in (0,i,i+1)],np.array([-sg,0,0]))


def socket(m,left):
    # The socket emerges from the SIDE RETURN of the stock enclosure; it never
    # crosses the copper face. The case folds about X around the fixed arm toe.
    s=1 if left else -1
    origin=np.array([-.004,.00968,-.00658]) if left else np.array([.00146,.00966,-.00713])
    profile=[(-.071,.030),(-.052,.029),(-.036,.027),(-.025,.024),(-.017,.024),(-.015,.022),(-.015,.017)]
    rings=[];N=12
    for i,(x,r) in enumerate(profile):
        ring=[]
        for j in range(N):
            c=math.cos(j*math.tau/N);z=math.sin(j*math.tau/N)
            normal=np.array([0,c,z]) if i<len(profile)-1 else np.array([s,0,0])
            ring.append(m.put(origin+[s*x,r*c,r*z],normal))
        rings.append(ring)
    for k,(a,b) in enumerate(zip(rings,rings[1:])):
        for j in range(N):
            h=(j+1)%N
            cc=[(a[j],j/N,.10),(a[h],(j+1)/N,.10),(b[h],(j+1)/N,.18),(b[j],j/N,.18)]
            out=m.norm[a[j]]+m.norm[a[h]]+np.array([s,0,0])
            m.face(9 if k in (0,2,4) else 1,cc,out)


def panel_art(original):
    # Keep the black well and worn silver perimeter of Cylinderface. The
    # gradient describes the turned edge of that stamp; not a new panel layout.
    N=256;y,x=(np.mgrid[:N,:N]+.5)/N
    src=cv2.resize(original,(N,N),interpolation=cv2.INTER_CUBIC).astype(float)
    dx=np.abs(x-.5)-.357;dy=np.abs(y-.5)-.357
    d=np.hypot(np.maximum(dx,0),np.maximum(dy,0))+np.minimum(np.maximum(dx,dy),0)-.018
    rolled=np.exp(-((d-.022)/.028)**2)
    dy,dx=np.gradient(rolled)
    detail=10*rolled-106*dx-152*dy-22*np.exp(-((d+.004)/.009)**2)
    rng=np.random.default_rng(3208)
    marks=cv2.GaussianBlur(rng.normal(0,1,(N,N)),(19,1),4,0)*5
    src+=((detail+marks)[:,:,None])
    # Two shallow, slotted heads where the retail highlights already indicate
    # fasteners. Repeating the stamp across the sill preserves its cadence.
    for cx,cy in ((.526,.054),(.954,.341)):
        a,b=x-cx,y-cy;r=np.hypot(a,b)
        src+=(-43*np.exp(-((r-.017)/.004)**2)+22*np.exp(-((r-.012)/.004)**2)
              -40*np.exp(-((a+b*.6)/.0035)**2)*(r<.010))[:,:,None]
    return np.uint8(np.clip(src,0,255))


def rail_art(original):
    N=256;y,x=(np.mgrid[:N,:N]+.5)/N
    src=cv2.resize(original,(N,N),interpolation=cv2.INTER_CUBIC).astype(float)
    # Four knuckles are painted into armtube. Give their shoulders real edge
    # contrast and the land between them the fine brushed finish of the source.
    f=(y*4)%1
    grain=np.random.default_rng(6403).normal(0,1,(N,N))
    brushing=cv2.GaussianBlur(grain,(1,23),0,5)*9
    detail=brushing+6*np.cos(math.tau*(x-.35))-19*np.exp(-((f-.025)/.041)**2)+21*np.exp(-((f-.155)/.046)**2)
    return np.uint8(np.clip(src+detail[:,:,None],0,255))


def sill(m):
    src=m.faces;m.faces=[]
    for n,mat,c,tail in src:
        if mat!=2:m.faces.append((n,mat,c,tail));continue
        if len(c)!=4:m.faces.append((n,17,c,tail));continue
        n=np.array(n);p=np.array([m.xyz[j] for j,u,v in c]);uv=np.array([v[1:] for v in c])
        last=c
        for scl,dep in ((.81,.0016),(.755,.0019),(.712,-.0032)):
            q=p.mean(axis=0)+(p-p.mean(axis=0))*scl+n*dep
            tex=uv.mean(axis=0)+(uv-uv.mean(axis=0))*scl
            ring=[(m.put(a,n),*b) for a,b in zip(q,tex)]
            for j in range(4):
                k=(j+1)%4;m.face(17,[last[j],last[k],ring[k],ring[j]],n,tail)
            last=ring
        m.face(17,last,n,tail)


def round_dial(m):
    # Round between the existing twelve clock positions. Keep the deliberately
    # flattened upper contour, stepped case, aperture, UVs and all gauge planes.
    src=m.faces;m.faces=[];origin=np.array([0.,0.,-.0097])
    def sector(p):
        x,y,z=p-origin
        return round(math.atan2(z/(.82 if z>0 else 1),x)*6/math.pi)%12
    def knot(a,b,t):
        i,u,v=a;j,s,w=b
        pt=m.xyz[i]*(1-t)+m.xyz[j]*t
        # Sagitta correction for a 30-degree chord; zero at every retail vertex.
        gain=(1-2*t*(1-t)*(1-math.cos(math.pi/6)))**-.5
        pt=pt+(pt-origin)*[gain-1,0,gain-1]
        return (m.put(pt,unit(m.norm[i]*(1-t)+m.norm[j]*t)),u*(1-t)+s*t,v*(1-t)+w*t)
    for n,mat,c,tail in src:
        if mat==2:mat=17
        idx=[sector(m.xyz[v[0]]) for v in c]
        s=next((a for a in idx if all(k in (a,(a+1)%12) for k in idx)),None)
        if s is not None and len(set(idx))==2:
            # Intersect a polygon with three angular strips; adjacent polygons
            # produce identical edge samples even across material seams.
            for seg in range(3):
                lo,hi=seg/3,(seg+1)/3;poly=[]
                for k,a in enumerate(c):
                    h=(k+1)%len(c);b=c[h]
                    va=int(idx[k]!=s);vb=int(idx[h]!=s)
                    if lo<=va<=hi:poly.append(a)
                    if va!=vb:
                        for cut in ((lo,hi) if va<vb else (hi,lo)):
                            if 0<cut<1:poly.append(knot(a,b,(cut-va)/(vb-va)))
                if len(poly)>=3:m.face(mat,poly,np.array(n),tail)
        else:
            poly=[]
            for j,a in enumerate(c):
                k=(j+1)%len(c);poly.append(a)
                if (idx[k]-idx[j])%12 in (1,11):
                    poly.extend(knot(a,c[k],t) for t in (1/3,2/3))
            if len(poly)==len(c):m.faces.append((n,mat,c,tail));continue
            pos=np.mean([m.xyz[v[0]] for v in c],axis=0)
            middle=(m.put(pos,n),*np.mean([v[1:] for v in c],axis=0))
            for k in range(len(poly)):m.face(mat,[middle,poly[k],poly[(k+1)%len(poly)]],np.array(n),tail)


def build(retail,out):
    data=read_hog_member(retail/'d3.hog','cockpit.oof')
    assert struct.unpack_from('<i',data,4)[0]==2300
    original=unpack_bitmap(read_hog_member(retail/'d3.hog','monitorhousing.ogf'))
    im,field,features=artwork(original)
    textures=[(b'PyroTrimR',im),(b'PyroPressR',panel_art(unpack_bitmap(read_hog_member(retail/'d3.hog','Cylinderface.ogf')))),
              (b'PyroRailR',rail_art(unpack_bitmap(read_hog_member(retail/'d3.hog','armtube.ogf'))))]
    result=bytearray(data[:8])
    for tag,b in chunks(data):
        if tag==b'TXTR':
            assert struct.unpack_from('<i',b)[0]==16
            b=pk('i',16+len(textures))+b[4:]+b''.join(pk('i',len(name)+1)+name+b'\0' for name,_ in textures)
        if tag==b'SOBJ':
            i=struct.unpack_from('<i',b)[0]
            if i in (2,3,4,5,8,11,15):
                part=Part(b)
                if i in (3,5):rail(part,i==3)
                elif i in (2,4):sill(part)
                elif i==15:round_dial(part)
                else:
                    relief(part,field,features)
                    socket(part,i==11)
                b=part.serialize()
                print(i,len(part.xyz),len(part.faces))
        result.extend(tag+pk('I',len(b))+b)
    table=read_hog_member(retail/'EXTRA.HOG','table.gam')
    pos=0
    while pos<len(table):
        t,n=struct.unpack_from('<BI',table,pos);body=table[pos+5:pos+1+n];pos+=n+1
        if t==1 and body[2:].lower().startswith(b'monitorhousing1\0monitorhousing.ogf\0'):break
    else:raise ValueError('Missing retail housing material')
    off=body.index(0,body.index(0,2)+1)+1
    extra=bytearray(read_hog_member(retail/'EXTRA13.HOG','extra.gam'))
    out.mkdir(parents=True,exist_ok=True)
    for name,img in textures:
        new=body[:2]+name+b'\0'+name+b'.ogf\0'+body[off:]
        extra.extend(pk('BI',t,len(new)+4)+new)
        (out/(name.decode()+'.ogf')).write_bytes(bitmap(img,name+b'.ogf'))
    for file,blob in [('cockpit.oof',result),('extra.gam',extra)]:
        (out/file).write_bytes(blob)

if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('retail',type=Path);ap.add_argument('out',type=Path)
    a=ap.parse_args()
    if a.out.resolve()==a.retail.resolve():ap.error('Use a separate output folder, not the source installation.')
    if a.out.exists() and any(a.out.iterdir()):ap.error('Use an empty staging folder; refusing to overwrite installed files.')
    build(a.retail,a.out)

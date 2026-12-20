"""The main menu's highlight, gamedata/textures/ui/coop/menu_slider.dds (ui_mm_main_16.xml, shniaga): an artefact-like
ember left of the text, a molten line under it, a faint warm glow. The game draws it over the letters, so nothing
opaque goes between x=45 and x=230. Writes menu_slider.png; then texconv -f BC7_UNORM -m 1.
"""
from PIL import Image
import numpy as np
K=2; S=4*K; W,H=274*S,61*S
rng=np.random.default_rng(7)
Y,X=np.mgrid[0:H,0:W].astype('float32'); X/=S; Y/=S   # units: the old slider's pixels, the text's middle at x=137, y=31
acc=np.zeros((H,W,3),'float32'); alp=np.zeros((H,W),'float32')
def add(m,col):
    global acc,alp
    acc+=m[...,None]*np.array(col,'float32'); alp=1-(1-alp)*(1-np.clip(m,0,1))
ox,oy=25.0,31.0
# the glow behind the text, weak: it is drawn over the letters
fade=np.clip((X-ox)/14,0,1)*np.clip((252-X)/150,0,1)**1.3
add(0.17*np.exp(-((Y-33)/11)**2)*fade,(1.0,0.42,0.10))
# the line: from under the ember to the right, a hot core and a halo
ly=47.0; lf=np.clip((X-ox+2)/10,0,1)*np.clip((256-X)/190,0,1)**1.2
wob=0.12*np.sin(X*0.35)+0.08*np.sin(X*0.9+1)
add(0.95*np.exp(-((Y-ly-wob)/0.42)**2)*lf,(1.0,0.80,0.48))
add(0.50*np.exp(-np.abs(Y-ly)/1.5)*lf,(1.0,0.42,0.08))
# the ember
r=np.hypot(X-ox,Y-oy)
add(0.55*np.exp(-(r/8.5)**2),(1.0,0.38,0.06)); add(0.95*np.exp(-(r/4.2)**4),(1.0,0.50,0.12)); add(1.0*np.exp(-(r/2.4)**2),(1.0,0.90,0.62))
# arcs around it, and one down to the line
def arc(pts,w,a):
    d=np.full((H,W),1e9,'float32')
    for (x0,y0),(x1,y1) in zip(pts[:-1],pts[1:]):
        vx,vy=x1-x0,y1-y0; t=np.clip(((X-x0)*vx+(Y-y0)*vy)/(vx*vx+vy*vy+1e-6),0,1); d=np.minimum(d,np.hypot(X-x0-t*vx,Y-y0-t*vy))
    add(a*np.exp(-(d/w)**2),(1.0,0.78,0.45)); add(0.35*a*np.exp(-d/1.1),(1.0,0.40,0.08))
for k in range(9):
    a=2*np.pi*(k+rng.uniform(-.25,.25))/9; n=5; R=rng.uniform(8.5,13)
    pts=[(ox+np.cos(a+rng.normal(0,.13)*(i>0))*(3.6+(R-3.6)*i/n),oy+np.sin(a+rng.normal(0,.13)*(i>0))*(3.6+(R-3.6)*i/n)) for i in range(n+1)]
    arc(pts,0.28,0.75)
arc([(ox,oy+3.5),(ox-1.2,oy+7),(ox+1.4,oy+10),(ox+0.6,oy+13),(ox+4,ly)],0.33,0.9)
# sparks along the line
for _ in range(26):
    x=rng.uniform(34,215); y=ly-abs(rng.normal(0,4.5))-0.8; s=rng.uniform(.25,.55); f=1-(x-34)/230
    add(f*rng.uniform(.4,.9)*np.exp(-(((X-x)**2+(Y-y)**2)/s**2)),(1.0,0.62,0.25))
a=np.clip(alp,0,1); rgb=np.clip(acc/np.maximum(acc.max(-1,keepdims=True),1e-4),0,1)  # full-bright colour, alpha carries the strength
edge=np.clip(np.minimum.reduce([X,274-X,Y,61-Y])/3,0,1); a=a*edge
p=np.dstack([rgb*a[...,None],a]).reshape(H//K,K,W//K,K,4).mean((1,3)); al=p[...,3:]
rgb=np.where(al>1e-4,p[...,:3]/np.maximum(al,1e-4),np.array([1,.45,.1]))
Image.fromarray((np.dstack([rgb,al]).clip(0,1)*255).round().astype('uint8')).save('menu_slider.png')

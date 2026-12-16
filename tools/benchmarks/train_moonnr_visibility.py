"""Estimate missing direct shadow and diffuse fill from procedural light transport.

Sample a surface under a moving area emitter. The sharp target and the low-cost
source share albedo, depth boundaries and lighting. The latter uses incomplete
occlusion and a blurrier visibility function. The learned residual uses the local exposure as its unit of brightness.
"""
import argparse
from pathlib import Path

import numpy as np
import torch
from torch import nn
from torch.nn import functional as F

Y = np.array([.2126,.7152,.0722],np.float32)
THETA = np.arange(8)*np.pi/4
AXES = np.float32(np.c_[np.cos(THETA),np.sin(THETA)])
RADII = np.float32([1,2,4,8,14])
XY = np.vstack([np.zeros((1,2),'f'),(RADII[:,None,None]*AXES).reshape(-1,2)])[None]

def features(rgb):
    center=rgb[:,0,:]
    y=center@Y
    out=[y, np.ptp(center,axis=1), (center[:,0]-y)/(.08+y), (center[:,2]-y)/(.08+y)]
    prior=None
    for q in np.split(rgb[:,1:],5,axis=1):
        level=q@Y
        delta=(level-y[:,None])/(.10+y[:,None])
        delta=np.clip(delta,-.68,.94)
        chroma=(q[:,:,[0,2]]-level[:,:,None])/(.08+level[:,:,None])-np.stack(out[2:4],axis=-1)[:,None]
        hue=np.linalg.norm(chroma,axis=2)
        left,right=delta[:,:4],delta[:,4:]
        agreement=np.mean(np.minimum(abs(left),abs(right)),1)
        direction=(left-right)@AXES[:4]*.25
        if prior is None:
            slope=np.sqrt(np.sum(direction**2,axis=1))
        else:
            slope=(direction*prior).sum(1)/np.sqrt(.001+np.sum(prior**2,axis=1))
        prior=direction
        out.extend([delta.mean(1),abs(delta).mean(1),delta.min(1),delta.max(1),
                    agreement, slope, np.minimum(.45,hue).mean(1),
                    (delta/(1+42*hue*hue)).mean(1)])
    return np.stack(out,1).astype('f')

def patches(seed,n):
    g=np.random.default_rng(seed)
    def u(a=0,b=1,c=1):
        return a+(b-a)*g.random((n,1,c),dtype=np.float32)
    def xy():
        a=u(0,np.pi*2)
        cs,sn=np.cos(a),np.sin(a)
        x,y=XY[:,:,:1],XY[:,:,1:]
        return x*cs+y*sn,y*cs-x*sn
    def axis():
        return xy()[0]
    def tint(a):
        return np.where(u()<.35,1.,u(a,1,3))
    def step(x):
        p=np.clip(x*.5+.5,0,1)
        return p*p*(3-2*p)
    def display(x):
        return np.minimum(1,np.maximum(0,x/(1+.71*x))**.454545)
    # Plane patches have a common reflectance modified by slowly varying
    # pigment, grain, grooves and an optional material boundary.
    code=g.integers(0,18,size=(n,1,1))
    broad=np.sin(axis()*u(.012,.22)+u(-3,3))
    grain=np.sin(axis()*u(.46,3.1)+u(-3,3))
    band=np.sin(axis()*u(.11,1.13)+u(-3,3))
    grooves=np.maximum(0,1-abs(band)/u(.01,.215))
    texture=1+broad*u(0,.19)+grain*u(0,.064)+band*u(.0,.08)-grooves*u(0,.25)
    texture+=u(.001,.04)*g.standard_normal(texture.shape,dtype='f')
    base=10**u(-1.0,-.02)*tint(.25)*np.clip(texture,.16,2.)
    plane=axis()+u(-11,11)
    edge=step(plane/np.exp(u(-1.4,1.95)))
    base*=np.where((code>=9)&(code<13),1+u(-.87,1.35)*edge*tint(.12),1)
    power=10**u(-1.58,.24)
    ambient=power*u(.012,.29)**1.24*tint(.29)
    active=code<=8
    multiple=(code<6)
    def source():
        # Finite source casts an elliptical or straight-sided footprint
        # and has independent inverse-square falloff across the plane.
        x,y=xy()
        width=np.exp(u(.63,2.31))
        height=width*np.exp(u(.15,2.0))
        X=x/width+u(-1.36,1.36)
        Z=y/height+u(-1.05,1.05)
        ellipse=1-np.sqrt(.0001+X*X+Z*Z)
        bounds=np.minimum(1-abs(X),1-abs(Z))
        silhouette=np.where(u()<.52,ellipse,bounds)
        boundary=width*silhouette
        softness=np.exp(u(-.94,.89))
        blocked=step(boundary/softness)
        approximate=step(boundary/np.sqrt(softness**2+np.exp(u(-.52,2.10))))
        distance=np.exp(u(2.31,4.11))
        r2=(x/distance+u(-.84,.84))**2+(y/distance+u(-.84,.84))**2
        radiance=power*tint(.24)*(1+r2)**(-1.5)
        return radiance,blocked,approximate*u(.55,.84)
    key,k,v=source()
    secondary,s,t=source()
    secondary*=multiple*u(.40,1.26)
    k=k*active;v=v*active;s=s*active;t=t*active
    # Indirect return is a low frequency field, independent of direct
    # visibility. Preserve some of it when all direct sources are absent.
    bounce=(key+secondary)*tint(.25)*u(.009,.094)*(1+.43*broad)*active
    given=base*(ambient+.38*bounce+key*(1-v)+secondary*(1-t))
    truth=base*(ambient+bounce+key*(1-k)+secondary*(1-s))
    # Controls include exposure gradients, paint stripes, windows,
    # low-contrast brushed metal, edge-lit curves and glowing spill.
    mark=axis()/u(.64,7)+u(-2,2)
    stripe=1-u(.12,.86)*np.exp(-.5*mark**2)
    dark=1-u(.12,.82)*step((u(.08,1)-np.abs(grain))*u(1,6))
    control=given*np.where(code==13,stripe,np.where(code==14,dark,1))
    control=np.where(code==15,control+power*np.exp(-.5*mark**2)*tint(.25),control)
    control=np.where(code==16,power*tint(.20)*np.maximum(.02,1+.76*broad),control)
    # Include low contrast asperities, scattered highlights, weathered
    # surfaces and grooves traversing the shadow boundary.
    weather=1+np.sin(axis()*u(.96,2.35))*u(.08,.34)+g.standard_normal(grain.shape,dtype='f')*u(0,.19)
    weather=np.where(u()<.34,np.clip(weather,.34,1.83),1)
    given=np.where(active,given,control)*weather;truth=np.where(active,truth,control)*weather
    # A nearer object breaks the plane and may intersect the shadow.
    sx,sy=xy()
    margin=u(-.7,8)
    dist=sx+u(-.055,.055)*sy**2+margin
    coverage=step(-dist/u(.38,1.4))*(u()<.64)
    obstacle=10**u(-2.8,.06)*tint(.15)*(1+.30*band)
    fast_rgb=display(given*(1-coverage)+coverage*obstacle)
    full=display(truth*(1-coverage)+coverage*obstacle)
    replace=coverage>.5
    # Partial coverage in the input and noise only affect sample reliability.
    noise=g.standard_normal((n,len(XY[0]),1),dtype='f')*u(.0002,.005)
    noisy=np.clip(fast_rgb+noise,0,1)
    # Express confidence relative to local exposure, even in dark rooms.
    # Use a black pedestal to bound susceptibility to quantization.
    dy=(full[:,0]-fast_rgb[:,0])@Y
    mask=(active&~replace)[:,0,0]
    return features(noisy),dy.astype('f'),mask

def samples(seed,batches):
    pieces=[patches(seed+i,4096) for i in range(batches)]
    return tuple(torch.from_numpy(np.concatenate(q)) for q in zip(*pieces))

def train(steps):
    torch.manual_seed(26803)
    torch.set_num_threads(4)
    trainx,y,active=samples(33900,192)
    vx,vy,va=samples(91600,10)
    mean=trainx.mean(0)
    std=trainx.std(0).clamp(min=.018)
    def norm(a):return ((a-mean)/std).clamp(-4,4)
    scale=.25*(.032+vx[:,0])
    x=norm(trainx);vx=norm(vx)
    network=nn.Sequential(nn.Linear(44,48),nn.ReLU(),nn.Linear(48,32),nn.ReLU(),nn.Linear(32,4))
    opt=torch.optim.AdamW(network.parameters(),lr=.0038,weight_decay=.012)
    rel=y/(.032+trainx[:,0])
    target=torch.stack([(-rel*4).clamp(0,2),(rel*4).clamp(0,2),(-rel*6).clamp(0,1),(rel*9).clamp(0,1)],dim=1)
    best=1000.
    for i in range(steps):
        ids=torch.randint(len(x),(1536,))
        a,t=active[ids],target[ids]
        q=network(x[ids])
        error=F.smooth_l1_loss(q[:,:2],t[:,:2],beta=.275,reduction='none').sum(1)
        confidence=(q[:,2:]-t[:,2:]).square().sum(1)
        weight=torch.where(a,1.,4.0)+1.68*(t[:,0]>.46)+2.1*(t[:,1]>.033)
        signed=F.smooth_l1_loss(q[:,1]-q[:,0],t[:,1]-t[:,0],beta=.12,reduction='none')
        loss=((error+.42*signed)*weight).mean()+.69*confidence.mean()
        opt.zero_grad(set_to_none=True)
        loss.backward()
        opt.step()
        if i+1==int(.71*steps):opt.param_groups[0]['lr']*=.24
        if (i+1)%400==0 or i==steps-1:
            with torch.no_grad():
                q=network(vx)
                pred=(q[:,1].relu()-q[:,0].relu())*scale
                err=abs(pred-vy)
                score=err[va].mean()+2.5*err[~va].mean()
                if score<best:
                    best=score
                    state={k:v.clone() for k,v in network.state_dict().items()}
                print(i+1, 'active %.3f -> %.3f controls %.3f'%(255*abs(vy[va]).mean(),255*err[va].mean(),255*err[~va].mean()),flush=True)
    network.load_state_dict(state)
    with torch.no_grad():
        out,truth,on=samples(94001,10)
        v=network(norm(out))
        correction=(v[:,1].relu()-v[:,0].relu())*(.25*(.032+out[:,0]))
        for name,mask in [('shadow',truth<-.022),('weak shadow',(truth<-.003)&(truth>=-.022)),('return',truth>.006),('controls',~on)]:
            base=truth[mask]
            est=correction[mask]
            print(name,int(mask.sum()),'abs %.3f -> %.3f, mean delta %+.3f vs target %+.3f'%(255*abs(base).mean(),255*abs(base-est).mean(),255*est.mean(),255*base.mean()),flush=True)
    return mean.numpy(),std.numpy(),[p.detach().numpy() for p in network.parameters()]

def export(path,mean,std,params):
    def vec(v):
        return 'float4('+','.join('%.9g'%k for k in v)+')'
    names=['center']+[f'v{i}' for i in range(10)]
    lines=['// Generated by train_moonnr_visibility.py from analytic lighting pairs.',
           'float4 PredictVisibility('+', '.join('float4 '+n for n in names)+') {']
    inputs=[]
    for i,n in enumerate(names):
        s=slice(i*4,i*4+4)
        inputs.append('in'+str(i))
        lines.append('    float4 '+inputs[-1]+' = clamp(('+n+' - '+vec(mean[s])+') * '+vec(1/std[s])+', -4, 4);')
    for layer,stem in enumerate(['h','k','o']):
        weight,bias=params[layer*2:layer*2+2]
        for j,(row,b) in enumerate(zip(weight,bias)):
            terms=[f'dot({q},{vec(v)})' for q,v in zip(inputs,row.reshape(-1,4))]
            expr=' + '.join(['%.9g'%b]+terms)
            if layer!=2:expr='max(0,'+expr+')'
            lines.append('    float '+stem+str(j)+' = '+expr+';')
        inputs=['float4('+','.join(stem+str(k) for k in range(n,n+4))+')' for n in range(0,len(bias),4)]
    lines.extend(['    return clamp(float4(o0 * .25 * (.032 + center.x), o1 * .25 * (.032 + center.x), o2, o3), 0, float4(.125,.125,1,1));','}',''])
    path.write_text('\n'.join(lines),encoding='ascii')

if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--steps',type=int,default=9200)
    ap.add_argument('--output',type=Path,default=Path('shader_nr_visibility.hlsli'))
    args=ap.parse_args()
    export(args.output,*train(args.steps))

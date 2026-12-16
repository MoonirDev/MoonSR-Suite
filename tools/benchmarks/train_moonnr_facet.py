"""Fit a compact, axis-invariant native reflection and microrelief model.

Uses procedural light profiles, grooves, fibers and non-reflective controls.
No image files, game captures or vendor outputs are read. Units are display
RGB. A narrow reflected source follows the angular distribution of normals
on a smooth rounded edge. Its shoulder broadens on a rougher surface.
"""
from pathlib import Path
import argparse, math
import numpy as np
import torch
from torch import nn
from torch.nn import functional as F

LUMA=np.array([.2126,.7152,.0722],dtype='f')
AXIS=np.array([[1,0],[0,1],[1,1],[1,-1]],dtype='f')
POINTS=np.concatenate([np.zeros((1,2),'f'),AXIS,-AXIS,2*AXIS,-2*AXIS])
def generate(seed,n):
    r=np.random.default_rng(seed)
    def u(lo=0.,hi=1.,k=1):
        return lo+(hi-lo)*r.random((n,1,k),dtype='f')
    def frame():
        a=u(0,math.tau)
        x,y=POINTS.T[None,:,:,None].transpose(1,0,2,3)
        return x*np.cos(a)+y*np.sin(a),y*np.cos(a)-x*np.sin(a)
    def wave(f,soft):
        x,_=frame()
        phase=u(0,math.tau)
        v=np.sin(phase+x*f)
        return v, v*np.exp(-.5*(soft*f)**2)
    kind=r.integers(0,16,(n,1,1))
    glint=kind<6
    crease=(kind>=6)&(kind<9)
    plain=kind>=9
    soft=np.where(u()<.47,u(.24,1.05),u(0,.12))
    # Approximate sensor integration analytically over sinusoidal fibers.
    # Some signals retain their original bandwidth as negative examples.
    signal=np.zeros((n,17,1),'f')
    observed=np.zeros_like(signal)
    strength=u(.002,.105)**1.17
    for am,f in [(1.,u(.29,1.19)),(.82,u(1.,2.38)),(.51,u(1.56,3.05)),(.26,u(.5,2.88))]:
        q,v=wave(f,soft)
        signal+=am*q
        observed+=am*v
    pigment=u(.055,.77)*np.where(u()<.33,u(.79,1.,3),u(.23,1.29,3))
    x,z=frame()
    pivot=u(-3.,3.)
    slope=u(-.026,.026)*x+u(-.026,.026)*z
    gradual=slope+u(-.064,.064)*np.cos(x*u(.14,.65)+u(-2,2))
    # A flat step, thread, insignia or two-tone stripe may have a high
    # curvature on one axis. It must not acquire a metallic reflection.
    edge=x-pivot+u(-.16,.16)*z*z
    width=u(.31,2.4)
    sharp=u(1.7,8.)
    marking=np.where(kind==9,np.tanh(edge*sharp),
                np.where(kind==10,np.tanh((width-abs(edge))*sharp),
                np.where(kind==11,np.sin(edge*u(.65,3.14)),
                np.where(kind==12,np.tanh(np.cos(edge*.75)*sharp)*np.tanh(z*.85),0.))))
    painted=marking*u(.031,.36)*np.where(u()<.53,np.ones_like(pigment),u(.34,1.02,3))
    body=pigment+gradual+painted
    # A groove and a small occluder attenuate light without rotating
    # the hue. The specular component adds illuminant-colored radiance.
    dx=x-np.where(u()<.64,pivot*.38,pivot)+u(-.15,.15)*z*z
    foreshortening=u(.05,.86)
    angle2=dx*dx+(foreshortening*z)**2
    radius=u(.55,2.35)
    broad=radius*u(1.07,1.64)
    # Squared Lorentzian is the small-angle form of a microfacet lobe.
    def distribution(a):return (1+.47*angle2/(a*a))**-2
    def visibility(a):return np.exp(-.72*angle2/(a*a))
    lamp=u(.066,.46)*np.where(u()<.62,u(.82,1.,3),u(.32,1.12,3))
    gain=u(1.12,1.96)
    cavity=u(.16,.76)
    weak=glint*lamp*distribution(broad)-crease*body*cavity*visibility(broad)
    full=glint*lamp*gain*distribution(radius)-crease*body*cavity*u(1.16,1.85)*visibility(radius)
    # Diffuse breaks in the fiber pattern, film grain and quantization
    # are deliberately absent from the target illumination correction.
    grain=strength*np.where(u()<.49,1,pigment*1.5)
    v=body+weak+grain*observed
    shade=body+full+grain*observed
    restored=body+weak+grain*signal
    noise=r.standard_normal((n,17,1),dtype='f')*u(.0005,.008)
    src=(np.round(np.clip(v+noise,0,1)*255)/255).astype('f')
    delta=((shade.clip(0,1)-v.clip(0,1))[:,0]@LUMA).clip(-.125,.125)
    relief=((restored.clip(0,1)-v.clip(0,1))[:,0]@LUMA).clip(-.047,.047)
    return src,delta,relief,kind.ravel(),soft.ravel().astype("f")

def features(rgb):
    lum=rgb@LUMA
    hue=(rgb[:,:,[0,2]]-lum[:,:,None])/(lum[:,:,None]+.16)
    y=lum[:,0]
    c=hue[:,0]
    parts=[y,np.linalg.norm(c,axis=1)]
    def ring(i):
        lo,hi=y[:,None]-lum[:,i:i+4],y[:,None]-lum[:,i+4:i+8]
        curve=.5*(lo+hi)
        value=.5*(abs(lo)+abs(hi))
        diff=hue[:,i:i+8]-c[:,None]
        parts.extend([curve.mean(1),value.mean(1),np.min([lo,hi],axis=0).max(1),
                      np.max([lo,hi],axis=0).min(1),abs(lo-hi).max(1),
                      np.linalg.norm(np.mean(diff,axis=1),axis=1),
                      np.mean(np.linalg.norm(diff,axis=2),axis=1)])
    ring(1);ring(9)
    return np.stack(parts,axis=1).astype('f')
def batch(seed,n):
    results=[]
    for j in range(n):
        rgb,light,relief,kind,blur=generate(seed+j,8192)
        results.append((features(rgb),light.astype('f'),relief.astype('f'),kind,blur))
    return [torch.from_numpy(np.concatenate(items)) for items in zip(*results)]

def train(steps):
    torch.set_num_threads(2)
    torch.use_deterministic_algorithms(True)
    torch.manual_seed(195310)
    x,d,t,k,blur=batch(131710,26)
    mean=x.mean(0);std=x.std(0).clamp_min(.002)
    def prep(a):return ((a-mean)/std).clamp(-5,5)
    x=prep(x)
    vx,vd,vt,vk,vblur=batch(856040,3)
    vx=prep(vx)
    net=nn.Sequential(nn.Linear(16,20),nn.ReLU(),nn.Linear(20,12),nn.ReLU(),nn.Linear(12,3))
    opt=torch.optim.AdamW(net.parameters(),lr=.0035,weight_decay=.009)
    expected=torch.stack([d.clamp(min=0)*12,(-d).clamp(min=0)*14,t*24],1)
    def decode(z):
        return (z[:,0].relu()/12-z[:,1].relu()/14).clamp(-.125,.125),(z[:,2]/24).clamp(-.047,.047)
    best=1e4
    for i in range(steps):
        ids=torch.randint(len(x),(1024,))
        z=net(x[ids])
        q=expected[ids]
        loss=F.smooth_l1_loss(z,q,beta=.23,reduction='none')
        # Penalize glints on pigment. Weight the few strong but narrow
        # responses so predicting no change is not a good solution.
        penalty=torch.where(k[ids]>=9,2.6,1.)+.62*(q[:,0]+q[:,1])
        # Train the texture output for the softened case. At inference
        # its use is conditional on the separate native bandwidth estimate.
        soft=(blur[ids]>.36)
        fibers=(k[ids]>=13)
        reward=soft*(.32+2.5*fibers.float())
        cost=((loss[:,0]+loss[:,1])*penalty+1.8*loss[:,2]*reward).mean()
        opt.zero_grad(set_to_none=True);cost.backward();opt.step()
        if i+1==steps*4//5:opt.param_groups[0]['lr']=.0008
        if (i+1)%500==0 or i+1==steps:
            with torch.no_grad():
                y,v=decode(net(vx))
                e=(y-vd).abs()
                mask=(vk>=13)&(vblur>.36)
                score=e.mean()+.3*e[vk>=9].mean()+.74*(v[mask]-vt[mask]).abs().mean()
                if score<best:
                    best=score.item()
                    weights={k:v.detach().clone() for k,v in net.state_dict().items()}
                print('validation',i+1,'illumination',round(255*e.mean().item(),4),'relief',round(255*(v-vt).abs().mean().item(),4),flush=True)
    net.load_state_dict(weights)
    with torch.no_grad():
        x,d,t,k,blur=batch(714600,6)
        y,v=decode(net(prep(x)))
        for name,mask in [('lobe',k<6),('groove',(k>=6)&(k<9)),('matte',k>=9),('lit core',d>.045)]:
            print(name,mask.sum().item(),'baseline/model MAE',*(round((val[mask].abs().mean()*255).item(),4) for val in (d,d-y)))
        for name,mask in [('soft fibers',(k>=13)&(blur>.36)),('soft all',blur>.36),('native',blur<.12),('soft salient',(blur>.36)&(t.abs()>.008))]:
            print('raw relief',name,mask.sum().item(),'MAE, RMSE',*(round((val[mask].abs().mean()*255).item(),4) for val in (t,t-v)),*(round((val[mask].square().mean().sqrt()*255).item(),4) for val in (t,t-v)))
        print('relief MAE',*(round((val.abs().mean()*255).item(),4) for val in (t,t-v)))
    return mean.numpy(),std.numpy(),[p.detach().numpy() for p in net.parameters()]

def export(dest,mean,std,params):
    def vec(a):return 'float4('+','.join(f'{v:.9g}' for v in a)+')'
    lines=['// Generated by train_moonnr_facet.py from analytic microrelief and light profiles.',
           'float2 PredictFacet(float4 a, float4 b, float4 c, float4 d) {']
    parts=[]
    for i,s in enumerate('abcd'):
        ids=slice(i*4,i*4+4)
        lines.append(f'    float4 n{i} = clamp(({s} - {vec(mean[ids])}) * {vec(1/std[ids])},-5,5);')
        parts.append('n'+str(i))
    for j,name in enumerate(('h','k','p')):
        w,b=params[2*j:2*j+2]
        for i,(row,bias) in enumerate(zip(w,b)):
            expr=' + '.join([f'{bias:.9g}']+[f'dot({a}, {vec(v)})' for a,v in zip(parts,row.reshape(-1,4))])
            if j<2:expr='max(0, '+expr+')'
            lines.append(f'    float {name}{i} = {expr};')
        parts=['float4('+','.join(name+str(i+k) for k in range(4))+')' for i in range(0,len(b),4)]
    lines += ['    return float2(clamp(max(0,p0)/12 - max(0,p1)/14,-.125,.125),clamp(p2/24,-.047,.047));','}','']
    with dest.open('x',encoding='ascii',newline='\n') as f:f.write('\n'.join(lines))
if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output',type=Path,default=Path('shader_nr_facet.hlsli'))
    parser.add_argument('--steps',type=int,default=4500)
    args=parser.parse_args()
    export(args.output,*train(args.steps))

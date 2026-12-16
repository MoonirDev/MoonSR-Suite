"""Fit an independent screen-space specular estimator using analytic radiance profiles.
No images, game assets, other models, or vendor data are read. Local radiance
is evaluated on anisotropic microfacet lobes and negative material controls.
"""
import argparse
from pathlib import Path
import math
import numpy as np
import torch
from torch import nn
from torch.nn import functional as F

def generate(seed,n):
    r=np.random.default_rng(seed)
    def u(lo=0,hi=1,nc=1):
        return lo+(hi-lo)*r.random((n,1,nc),dtype='f')
    def noise():
        return r.standard_normal((n,33,1),dtype='f')
    theta=np.arange(8,dtype='f')*np.pi/4
    radii=np.array([1,2.2,4.6,9.2],dtype='f')
    axis=np.stack([np.cos(theta),np.sin(theta)],axis=1)
    taps=np.vstack([np.zeros((1,2),'f'),(radii[:,None,None]*axis[None,:,:]).reshape(-1,2)])
    x,y=taps.T[None,:,:,None].transpose(1,0,2,3)
    angle=u(-math.pi,math.pi)
    ca,sa=np.cos(angle),np.sin(angle)
    i,j=x*ca+y*sa,y*ca-x*sa
    kind=r.integers(0,20,size=(n,1,1))
    glossy=kind<10
    # Change the apparent roughness, anisotropy and orientation with viewpoint.
    width=np.exp(u(-1.0,1.49))
    aspect=np.exp(u(0,3.2))
    v=(i+u(-1.7,1.7)*width)/width
    w=(j+u(-.8,.8)*width)/(width*aspect)
    h=v*v+w*w
    shape=np.where(kind<6,(1+.49*h)**-2,np.exp(-.83*h))
    # Color and illumination are independent. Colored metals retain their hue.
    level=u(.02,.57)
    albedo=np.clip(level+u(-.23,.23,3)*u(.12,1.26),.01,.85)
    lamp=u(.7,1.23,3)
    conductor=(kind%2==0)
    fresnel=np.where(conductor,.3+.7*(albedo/np.maximum(.08,albedo.max(2,keepdims=True))),.98)
    shine=lamp*fresnel*shape*u(.04,.85)*glossy
    base=albedo*np.clip(1+u(-.073,.073)*i+u(-.055,.055)*j,.45,1.58)
    # Unlit paint, strokes, windows, thin edges, interleaved bands,
    # true surface grain and neighboring objects with independent colors.
    edge_width=np.exp(u(-4.3,.06))
    coord=i+u(-2,2)
    strip=np.clip((np.exp(u(-1.85,1.54))-np.abs(coord))/edge_width+.5,0,1)
    stop=np.clip(coord/edge_width+.5,0,1)
    dots=np.clip((u(.48,4)-np.sqrt(coord**2+(j+u(-2,2))**2))/edge_width+.5,0,1)
    wave=.5+.5*np.cos(coord*u(.74,7.2))
    matte=np.where(kind<13,strip,np.where(kind==13,dots,np.where(kind<16,stop,np.where(kind<18,wave,0))))
    matte*=1.*(~glossy)
    detail=np.where(kind==18,u(.026,.114),np.exp(u(-7.3,-3.53)))
    grain=(noise()*.65+.46*np.cos(i*u(.82,7.1)+u(0,6))+.28*np.sin(j*u(.45,5)))
    pigment=u(.04,.96,3)
    other=np.where(u()<.5,pigment,np.clip(albedo+u(-.42,.52),0,1))
    base=(base+(other-base)*matte)*(1+grain*detail*2.6)+u(-.002,.002,3)*noise()
    # Mix unrelated geometry into the outer samples. No labels depend on it.
    cut=(u()<.53)&((j+u(-.26,.26)*i)>u(2.6,10))
    weak=u(.125,.59)
    sharp=np.clip(base+shine,0,1)
    source=np.where(cut,pigment,np.clip(base+weak*shine,0,1))
    gamma=u(.42,.74)
    image=np.rint(np.power(source,gamma)*255)/255
    target=np.power(sharp[:,0,:],gamma[:,0,:])
    luma=np.array([.2126,.7152,.0722],'f')
    c=image[:,0]
    Y=c@luma
    delta=np.maximum(0,(target-c)@luma)*glossy[:,0,0]
    z=image[:,1:].reshape(n,4,8,3)-c[:,None,None,:]
    d=z@luma
    left,right=d[:,:,:4],d[:,:,4:]
    slope=(left-right)@axis[:4]*.25
    power=np.linalg.norm(slope,axis=2)
    extent=np.minimum(.036,np.minimum(abs(left),abs(right))).mean(2)
    moments=np.stack([d.mean(2),np.abs(d).mean(2),d.min(2),d.max(2),
      np.maximum(left,right).min(2),np.minimum(left,right).max(2),
      np.abs(left-right).mean(2),np.abs(z-d[...,None]).sum(3).mean(2)],axis=2)
    feats=np.column_stack([moments[:,:3].reshape(n,24),Y,np.ptp(c,axis=1),power[:,:2],
                           extent[:,:3],power[:,2],moments[:,3,[0,1,4,7]]])
    return feats.astype('f'),delta.astype('f'),kind[:,0,0]
def batch(seed,n):
    data=[generate(seed+i,4096) for i in range(n)]
    return [torch.from_numpy(np.concatenate(x,axis=0)) for x in zip(*data)]

def train(steps):
    torch.set_num_threads(3)
    torch.use_deterministic_algorithms(True)
    torch.manual_seed(662423)
    x,d,k=batch(271830,52)
    mean=x.mean(0);std=x.std(0).clamp_min(.002)
    def normalize(a):return ((a-mean)/std).clamp(-5,5)
    x=normalize(x)
    val,vd,vk=batch(820459,5)
    val=normalize(val)
    net=nn.Sequential(nn.Linear(36,32),nn.ReLU(),nn.Linear(32,16),nn.ReLU(),nn.Linear(16,2))
    opt=torch.optim.AdamW(net.parameters(),lr=.0036,weight_decay=.006)
    y=d.clamp(max=.26)*7.0
    positive=(d>.011).float()
    best=float('inf')
    def decode(z):return (z[:,0]/7).clamp(0,.24)*torch.sigmoid(z[:,1])
    for i in range(steps):
        sel=torch.randint(len(x),(1024,))
        z=net(x[sel])
        reg=F.smooth_l1_loss(z[:,0],y[sel],beta=.19,reduction='none')
        penalty=torch.where(k[sel]>=10,2.25,1.)+.67*y[sel]
        ce=F.binary_cross_entropy_with_logits(z[:,1],positive[sel],reduction='none')
        loss=(reg*penalty+.085*ce).mean()
        opt.zero_grad(set_to_none=True)
        loss.backward();opt.step()
        if i==int(.8*steps):opt.param_groups[0]['lr']=.00075
        if (i+1)%500==0 or i+1==steps:
            with torch.no_grad():
                e=(decode(net(val))-vd).abs()
                score=float(e.mean()+e[vk>=10].mean()*.76)
                if score<best:
                    best=score
                    weights={k:p.detach().clone() for k,p in net.state_dict().items()}
                print(i+1,'validation',round(255*score,5),flush=True)
    net.load_state_dict(weights)
    with torch.no_grad():
        test,d,k=batch(486522,10)
        pred=decode(net(normalize(test)))
        for label,mask in [('lobe',k<10),('glint',d>.05),('line',(k>=10)&(k<13)),('other',k>=13)]:
            m=(pred-d).abs()[mask]
            print(label,len(m),'unprocessed, prediction, p95 error',*[round(v.item()*255,4) for v in
                    [d[mask].mean(),m.mean(),torch.quantile(m,.95)]])
    return mean.numpy(),std.numpy(),[p.detach().numpy() for p in net.parameters()]
def export(dest,mean,std,params):
    def vec(values):return 'float4('+','.join(f'{v:.9g}' for v in values)+')'
    lines=['// Generated from analytic material profiles by train_moonnr_sheen.py.',
           'float2 PredictSheen('+', '.join('float4 x'+str(i) for i in range(9))+') {']
    parts=[]
    for i in range(9):
        q=slice(4*i,4*i+4)
        lines.append(f'    float4 n{i} = clamp((x{i} - {vec(mean[q])}) * {vec(1/std[q])}, -5,5);')
        parts.append('n'+str(i))
    for j,name in enumerate(['h','k','p']):
        w,b=params[2*j:2*j+2]
        for i,(row,bias) in enumerate(zip(w,b)):
            eq=' + '.join([f'{bias:.9g}']+[f'dot({a}, {vec(v)})' for a,v in zip(parts,row.reshape(-1,4))])
            if j<2:eq='max(0, '+eq+')'
            lines.append(f'    float {name}{i} = {eq};')
        if j<2:parts=['float4('+','.join(name+str(i+k) for k in range(4))+')' for i in range(0,len(b),4)]
    lines+=['    return float2(clamp(p0 / 7, 0, .24), rcp(1 + exp(-clamp(p1,-16,16))));','}','']
    with dest.open('x',encoding='ascii',newline='\n') as f:f.write('\n'.join(lines))
if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output',type=Path,default=Path('shader_nr_sheen.hlsli'))
    parser.add_argument('--steps',type=int,default=4500)
    args=parser.parse_args()
    export(args.output,*train(args.steps))

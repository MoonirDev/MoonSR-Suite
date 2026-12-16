"""Reconstruct material highlights from independent analytic display-light patches.

The source generator models a rougher, dimmer environment reflection. Targets
have a sharper microfacet lobe and the same diffuse texture and light sources.
No captured frames, external assets or vendor outputs enter the training set.
"""
from pathlib import Path
import argparse
import numpy as np
import torch
from torch import nn
from torch.nn import functional as F

Y = np.float32([.2126, .7152, .0722])
directions = np.arange(8) * (np.pi / 4)
axes = np.float32(np.c_[np.cos(directions),np.sin(directions)])
offsets = np.vstack([np.zeros((1,2),'f'),axes,2.2*axes,4.6*axes])
def dataset(seed,count):
    rng=np.random.default_rng(seed)
    def u(l=0,h=1,n=1):
        return (h-l)*rng.random((count,1,n),dtype='f')+l
    def vec():
        a=u(0,6.283185)
        return np.concatenate([np.cos(a),np.sin(a)],axis=-1)
    def axis():
        return (offsets[None]*vec()).sum(-1,keepdims=True)
    def tint(low):
        return np.where(u()<.42,1,u(low,1,3))
    kind=rng.integers(0,10,(count,1,1))
    # Local coordinates of a reflected light in the tangent plane. Curvature
    # changes the footprint along either axis, including long anisotropic streaks.
    rot=vec()
    x=(offsets[None]*rot).sum(-1,keepdims=True)
    y=(offsets[None]*rot[...,::-1]*np.float32([1,-1])).sum(-1,keepdims=True)
    rough=u(.25,1.25)
    width=np.exp(u(-.65,2.08))
    height=width*np.exp(u(-.35,1.72))
    dx=x/width+u(-2.3,2.3)
    dy=y/height+u(-1.3,1.3)
    detail=u()**2
    warp=np.sin(axis()*u(.35,3.3)+u(0,6.28))*u(.0,.21)*detail
    dx=dx+warp+u(-.12,.12)*dy**2
    dy=dy+.32*warp
    # The cross section of a GGX lobe in two angular dimensions, with
    # area compensation when blurring. Add a secondary reflection off axis.
    def lobe(x,y,blur):
        ax=1+blur/(width**2)
        ay=1+blur/(height**2)
        return (1+x*x/ax+y*y/ay)**-2 / np.sqrt(ax*ay)
    fresnel=tint(.12)
    key=u(.04,1.4)**2*tint(.45)*fresnel
    second=u(.03,.55)**2*tint(.36)*fresnel
    side=dx+u(2,5)
    def reflection(blur):
        return key*lobe(dx,dy,blur) + second*lobe(side,dy*.5,blur)
    base=10**u(-2.2,-.1)*tint(.1)
    angle=axis()*u(.025,.35)+u(-.95,.95)
    diffuse=base*(.72+.42*np.sin(angle))
    grain=np.sin(axis()*u(.4,7)+u(0,6.28))*u(.0,.15)*detail
    noise=rng.normal(size=(count,len(offsets),1)).astype('f')*u(0,.085)*detail
    diffuse*=np.clip(1+grain+noise,.3,1.7)
    # Matte controls include albedo boundaries, colored grids and a diffuse
    # wash. Random boundaries also partially occlude reflective surfaces.
    edge=axis()+u(-5,5)
    stripe=np.sin(axis()*u(.5,3.5)+u(0,6.28))>.0
    stripe=np.where(kind==8,stripe,edge<0)
    cut=np.where((kind>=7)|(u()<.38),stripe,False)
    adjacent=10**u(-2.0,.05)*tint(.13)
    wash=u(.03,.83)*np.exp(-.5*(axis()*u(.11,.61)+u(-1,1))**2)
    diffuse+=np.where(kind==6,wash,0)
    smooth=(kind<6)
    def display(linear):
        return np.minimum(1, np.maximum(0,linear/(1+.65*linear))**.45455)
    # Include both long-tailed microfacets and compact lobes in angular
    # space. Diffuse color and reflected color can vary independently.
    exponent=np.exp(-.9*(dx*dx+dy*dy))
    sharp=np.where(u()<.41,key*exponent,reflection(rough**2))
    broad=reflection((rough+u(.37,1.08))**2)
    # Vary capture quality from lost highlights to a milky, overly broad
    # reflection with reduced contrast. Keep the energy bounded per sample.
    weak=broad*u(.50,1.18)
    # A very coarse environment map retains a wide low-frequency skirt.
    # Spread energy over the surface instead of losing it past the peak.
    coarse = reflection((rough+2.6)**2)
    weak+=coarse*u(.02,.68)
    # Reflection maps may be attenuated without appreciable broadening.
    # Sample mixed cases as well as reduced intensity with intact shape.
    mix=u()
    attenuated=sharp*u(.34,.75)
    weak=np.where(mix<.61,attenuated,np.where(mix<.8,.55*attenuated+.45*weak,weak))
    source=display(np.where(cut,adjacent,diffuse+np.where(smooth,weak,0)))
    target=display(np.where(cut,adjacent,diffuse+np.where(smooth,sharp,0)))
    source=np.round(source*255)/255
    delta=((target[:,0]-source[:,0])@Y)
    return features(source), delta, ((kind[:,0,0]<6)&~cut[:,0,0])

def features(rgb):
    c=rgb[:,0]
    y=c@Y
    span=np.ptp(c,axis=-1)
    f=[y,span,np.min(c,axis=-1),np.max(c,axis=-1)]
    # Retain the dominant lighting slope at each scale. A point outside
    # a bright reflection usually sees a consistent direction to its core.
    slopes=[]
    for grid in np.split(rgb[:,1:],3,axis=1):
        d=grid@Y-y[:,None]
        a,b=d[:,:4],d[:,4:]
        slopes.append(((a-b)@axes[:4])*.25)
        ch=grid-c[:,None]-d[:,:,None]
        f.extend([d.mean(1),abs(d).mean(1),d.min(1),d.max(1),
                  np.maximum(a,b).min(1),np.minimum(a,b).max(1),
                  abs(a-b).mean(1),np.abs(ch).sum(2).mean(1)])
    # Rising/falling strength and signed alignment across successive rings.
    l,m,r=slopes
    def power(x):return (x*x).sum(1)
    def aligned(x,y):return (x*y).sum(1)/np.sqrt(.0004+power(x)+power(y))
    f.extend([np.sqrt(power(l)),np.sqrt(power(m)),np.sqrt(power(r)),aligned(l,m),
              aligned(m,r),aligned(l,r),np.sqrt(power(l-m)),np.sqrt(power(m-r))])
    return np.stack(f,axis=-1).astype('f')

def sample_set(count,seed):
    batches=[dataset(seed+i,4096) for i in range(count)]
    return [torch.from_numpy(np.concatenate(g)) for g in zip(*batches)]

def train(nsteps):
    torch.manual_seed(6175)
    torch.set_num_threads(3)
    f,d,reflect=sample_set(104,6200)
    valid,truth,gloss=sample_set(8,27100)
    mean=f.mean(0)
    std=f.std(0).clamp(min=.021)
    def prep(x):return ((x-mean)/std).clamp(-4,4)
    x=prep(f);vx=prep(valid)
    net=nn.Sequential(nn.Linear(36,32),nn.ReLU(),nn.Linear(32,24),nn.ReLU(),nn.Linear(24,3))
    opt=torch.optim.AdamW(net.parameters(),lr=.0035,weight_decay=.02)
    target=d.clamp(-.122,.122)*16
    confidence=(d.abs()*22).clamp(0,1)*reflect
    def combine(q):
        return ((q[:,0].clamp(min=0)-q[:,2].clamp(min=0))/16).clamp(-.122,.122)
    best=1e10
    for i in range(nsteps):
        ids=torch.randint(len(x),(1024,))
        pred=net(x[ids])
        err=F.smooth_l1_loss(pred[:,0],target[ids].clamp(min=0),reduction='none',beta=.23)
        # Reward recognizing a dimmer shoulder, including cases where
        # boosting local contrast would spread a bright patch even further.
        negative=(target[ids]<-.16)
        cost=torch.where(reflect[ids],1.,3.3)
        side_weight=cost+5.8*negative
        side=F.smooth_l1_loss(pred[:,2],(-target[ids]).clamp(min=0),beta=.15,reduction='none')
        signed=F.smooth_l1_loss(16*combine(pred),target[ids],reduction='none',beta=.18)
        loss=(err*cost).mean()+.44*F.mse_loss(pred[:,1],confidence[ids])+.83*(side*side_weight).mean()+.45*(signed*(cost+2*negative)).mean()
        opt.zero_grad(set_to_none=True);loss.backward();opt.step()
        if i==nsteps*3//4:opt.param_groups[0]['lr']*=.25
        if i%250==249 or i+1==nsteps:
            with torch.no_grad():
                q=net(vx)
                delta=combine(q)
                e=(delta-truth).abs()
                score=e.mean()+.5*e[~gloss].mean()+.11*e[truth<-.02].mean()
                if score<best:
                    weights={k:v.detach().clone() for k,v in net.state_dict().items()};best=score
                print(i+1,'validation MAE metallic %.3f to %.3f, matte %.3f' %
                    (255*truth[gloss].abs().mean(),255*e[gloss].mean(),255*e[~gloss].mean()),flush=True)
    net.load_state_dict(weights)
    with torch.no_grad():
        unseen,ref,on=sample_set(10,95100)
        y=net(prep(unseen))
        err=(ref-combine(y)).abs()
        for name,m in [('reflective',on),('brightening',ref>.02),('falloff',ref<-.02),('matte',~on)]:
            print(name,int(m.sum()),'raw %.4f model %.4f'%(255*ref[m].abs().mean(),255*err[m].mean()),flush=True)
    return mean.numpy(),std.numpy(),[p.detach().numpy() for p in net.parameters()]


def vec(v):
    return 'float4(' + ','.join(f'{f:.9g}' for f in v) + ')'


def export(dest,mean,std,layers):
    lines=['// Generated by train_moonnr_gloss.py from analytic reflection profiles.',
           '// Inputs are center statistics and three rings of opposing directions.',
           'float3 PredictGloss(float4 c, float4 a, float4 b, float4 d, float4 e, float4 f, float4 g, float4 dir0, float4 dir1) {']
    inputs=[]
    for j,name in enumerate(('c','a','b','d','e','f','g','dir0','dir1')):
        inputs.append('n'+str(j))
        section=slice(4*j,4*j+4)
        lines.append(f'    float4 n{j}=clamp(({name}-{vec(mean[section])})*{vec(1/std[section])},-4,4);')
    for layer,stem in enumerate(('h','k','p')):
        weights,biases=layers[2*layer:2*layer+2]
        for j,(weights1,bias) in enumerate(zip(weights,biases)):
            terms=[f'dot({v},{vec(w)})' for v,w in zip(inputs,weights1.reshape(-1,4))]
            line=' + '.join([f'{bias:.9g}']+terms)
            if layer<2:line='max(0,'+line+')'
            lines.append(f'    float {stem}{j}={line};')
        inputs=['float4('+','.join(stem+str(k) for k in range(j,j+4))+')' for j in range(0,len(biases),4)]
    lines+=['    return float3(clamp((max(0,p0) - max(0,p2)) / 16, -.122, .122), saturate(p1), clamp(p2 / 16, 0, .122));','}','']
    dest.write_text('\n'.join(lines),encoding='ascii')


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output',type=Path,default=Path('shader_nr_gloss.hlsli'))
    parser.add_argument('--steps',type=int,default=5500)
    args=parser.parse_args()
    export(args.output,*train(args.steps))

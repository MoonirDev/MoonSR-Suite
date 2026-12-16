"""Fit signed luma reconstruction from analytic patches. No game or renderer data."""
import argparse
from pathlib import Path
import numpy as np
from scipy.ndimage import gaussian_filter
from scipy.fft import dctn,idctn
import torch
from torch import nn
import torch.nn.functional as F

def features(x):
    # Match GatherLightAndTexture. Pixel samples are in normalized display luma.
    y=x[:,1:7,1:7]
    x1=x[:,1:7,2:]-y; x0=y-x[:,1:7,:6]
    y1=x[:,2:,1:7]-y; y0=y-x[:,:6,1:7]
    def m(a):return a.mean(axis=(1,2))
    def pool(a,b):return (m(a)+m(b))*.5
    e0=(m(x1*x1)+m(x0*x0))*.5
    e1=(m(y1*y1)+m(y0*y0))*.5
    e=.5*(e0+e1);curve=pool((x1-x0)**2,(y1-y0)**2)
    a3=pool(np.diff(x[:,1:7],3,2)**2,np.diff(x[:,:,1:7],3,1)**2)
    a4=pool(np.diff(x[:,1:7],4,2)**2,np.diff(x[:,:,1:7],4,1)**2)
    gx=x1+x0;gy=y1+y0
    xx=m(gx*gx);xy=m(gx*gy);yy=m(gy*gy)
    trace=xx+yy+.0001/36
    align=np.sqrt((xx-yy)**2+4*xy**2)/trace
    def area(fn):return .5*(pool(fn(x0),fn(y0))+pool(fn(x1),fn(y1)))
    mad=area(np.abs)
    flat=area(lambda a:np.maximum(0,1-255*np.abs(a)))
    beat=pool(x0*x1,y0*y1)
    total=np.maximum(e,.000001)
    dc=x.mean(axis=(1,2))
    sd=np.sqrt(np.maximum(0,m((x-dc[:,None,None])**2)))
    rms=np.sqrt(e)
    ent=pool(np.abs(x0-x1),np.abs(y0-y1))
    # Positive departures indicate adjacent samples moving together.
    cross=pool(gx[:,1:]*gx[:,:-1],gy[:,:,1:]*gy[:,:,:-1])
    return np.stack([rms,curve/(e+.000005),a3/(curve+.0000035),a4/(a3+.000004),
        align,abs(2*xy)/trace,abs(e0-e1)/(e0+e1+.000002),flat,
        mad/np.sqrt(total),ent/np.sqrt(curve+.000002),beat/total,cross/(.5*trace),
        np.minimum(.7,sd),np.minimum(3,rms/(sd+.002)),dc,np.minimum(3,np.sqrt(curve)/(.003+rms))],axis=1)

def samples(seed,count=2048):
    rng=np.random.default_rng(seed)
    shape=(count,16,16)
    rand=lambda: rng.random((count,1,1),dtype='f')
    noise=lambda: rng.standard_normal(shape,dtype='f')
    def blur(a,s):return gaussian_filter(a,(0,s,s),mode='reflect')
    def standard(a):return a/np.maximum(.03,a.std(axis=(1,2),keepdims=True))
    v,u=np.mgrid[-8:8,-8:8].astype('f')[:,None]
    angle=rand()*np.pi*2
    cs,sn=np.cos(angle),np.sin(angle)
    x=cs*u+sn*v;y=cs*v-sn*u
    phase=rand()*6.283
    a=x*(.37+rand()*2.58)+phase
    b=y*(.51+rand()*2.2)+rand()*6.283
    drift=standard(blur(noise(),1.35))
    mineral=standard(blur(noise(),.40))+.51*drift
    fibers=np.cos(a+.27*drift)*.87+np.sin(b+.13*drift)*.77+.31*np.sin(a+b)
    bark=np.cos(a+.36*drift)+.34*np.sin(2*a+drift)+.19*mineral
    relief=(np.sin(a*.51)>.77)*1.3+(np.cos(b*.46)>.68)*.62+.28*mineral
    form=(rand()*4).astype('i')
    material=np.select([form==0,form==1,form==2],[mineral,fibers,bark],relief)
    center=.07+.86*rand()
    contrast=.007+.126*rand()**1.6
    plane=center+(.025*rand()-.0125)*x+(.018*rand()-.009)*y
    base=np.clip(plane+contrast*(material+.24*drift),0,1)
    # Vary optical transfer. Build paired inputs spanning blur, aliasing,
    # quantization, block transforms, sensor noise and hard graphic edges.
    native=blur(base,.42)
    mix=rand()
    soft=(1-mix)*blur(native,.63)+mix*blur(native,1.02)
    medium=(1-mix)*native+mix*soft
    raw=base+.23*rand()*(base-blur(base,.8))
    fine=native+.012*drift
    gritty=fine+noise()*(.002+.025*rand())
    patch=native[:,4:12,4:12]
    freq=dctn(patch,axes=(1,2),norm='ortho')
    step=(.005+.047*rand())*(.35+(u[:,:8,:8]+v[:,:8,:8]+16)*.15)
    codec=idctn(np.round(freq/step)*step,axes=(1,2),norm='ortho')
    graphic=plane+(.07+.44*rand())*(np.abs(x+.3*y+rand()*4-2)<(.47+rand()*2.97))+.14*(y>1.6)
    graphic=np.where(rand()<.47,np.round(native[:,::2,::2]*14).repeat(2,1).repeat(2,2)/14,graphic)
    kind=rng.integers(0,12,(count,1,1))
    source=np.select([kind<3,kind==3,kind==4,kind==5,kind==6,kind==7,kind==8,kind==9],
                     [soft,medium,raw,gritty,raw,gritty,native,native],graphic)
    target=np.where(kind>=10,graphic,np.where((kind==5)|(kind==7),fine,native))
    source=np.where(kind==9,codec,source[:,4:12,4:12])
    # Add quantized/aliased edges, retranscoded and low-detail cases at
    # arbitrary positions on either side of a block boundary. Keep the
    # paired label native for interpolated footage and flat graphics.
    if 500000<=seed:
        aux=rand()
        tile=np.where(rand()<.39,blur(native,.52),native)
        q=tile.reshape(count,2,8,2,8).transpose(0,1,3,2,4)
        z=dctn(q,axes=(3,4),norm='ortho')
        quantStep=step[:,None,None]
        blocks=idctn(np.rint(z/quantStep)*quantStep,axes=(3,4),norm='ortho').transpose(0,1,3,2,4).reshape(shape)
        shifted=blocks[:,4:12,4:12]
        grid=rand()*.018+.0039
        quantized=np.rint(patch/grid)*grid
        low=blur(native,.74)
        reduced=low[:,::2,::2].repeat(2,axis=1).repeat(2,axis=2)
        reduced=blur(reduced,.53)[:,4:12,4:12]
        uncertain=np.select([aux<.38,aux<.57,aux<.76],[codec,shifted,quantized],reduced)
        source=np.where(kind==9,uncertain,source)
        source=np.where((kind==8)&(aux<.54),patch+.00185*noise()[:,4:12,4:12],source)
        # Wider bandwidth variation at constant material contrast.
        soften=(.012+.024*rand())*noise()[:,4:12,4:12]
        source=np.where((kind==7)&(aux<.45),.90*patch+.1*soft[:,4:12,4:12]+soften,source)
        target=np.where((kind==7)&(aux<.45),native,target)
    def quant(q):return np.rint(np.clip(q,0,1)*255).astype('f')/255
    source=quant(source);target=quant(target[:,4:12,4:12])
    q=source[:,2:6,2:6]
    near=(source[:,2:6,1:5]+source[:,2:6,3:7]+source[:,3:7,2:6]+source[:,1:5,2:6])*.25
    wide=(source[:,2:6,:4]+source[:,2:6,4:]+source[:,4:,2:6]+source[:,:4,2:6])*.25
    basis=np.stack([q-near,near-wide],axis=-1)
    return (features(source),basis.reshape(count,16,2), (target[:,2:6,2:6]-q).reshape(count,16),kind.flatten())

def batch(seed,n):
    return tuple(torch.from_numpy(np.concatenate(a)) for a in zip(*(samples(seed+j) for j in range(n))))

def train(steps):
    torch.set_num_threads(3)
    torch.use_deterministic_algorithms(True)
    torch.manual_seed(40139)
    x,b,d,k=batch(506457,60)
    vx,vb,vd,vk=batch(846029,5)
    mean=x.mean(0);std=x.std(0).clamp_min(1e-4)
    norm=lambda t:((t-mean)/std).clamp(-4,4)
    x=norm(x);vx=norm(vx)
    net=nn.Sequential(nn.Linear(16,24),nn.ReLU(),nn.Linear(24,16),nn.ReLU(),nn.Linear(16,4))
    opt=torch.optim.AdamW(net.parameters(),lr=.0031)
    def estimate(p,basis):
        gains=torch.stack([p[:,0].clamp(-1,2),p[:,1].clamp(-.38,.78)],dim=1)
        return (basis*gains[:,None,:]).sum(2).clamp(-.06,.06)
    best=1e6
    for i in range(steps):
        ix=torch.randint(0,len(k),(512,))
        p=net(x[ix]);pred=estimate(p,b[ix])
        err=(pred-d[ix])*255
        cls=torch.stack([k[ix]<4,k[ix]>=9],dim=1).float()
        reg=(torch.sqrt(err**2+.25)-.5).mean(1)
        weight=1+3.4*(k[ix]==8).float()+4.0*(k[ix]==9).float()+1.15*(k[ix]>=10).float()+.16*(k[ix]<4).float()
        loss=(weight*reg).mean()+.76*F.binary_cross_entropy_with_logits(p[:,2:],cls)+.006*p[:,:2].square().mean()
        opt.zero_grad(set_to_none=True);loss.backward();opt.step()
        if i==int(.8*steps):opt.param_groups[0]['lr']=.00058
        if (i+1)%400==0 or i==steps-1:
            with torch.no_grad():
                error=abs(estimate(net(vx),vb)-vd)*255
                score=error.mean()+1.15*error[vk>=8].mean()
                if float(score)<best:
                    best=float(score)
                    params={n:q.detach().clone() for n,q in net.state_dict().items()}
                print(i+1,'validation',round(float(score),5),flush=True)
    net.load_state_dict(params)
    with torch.no_grad():
        x,b,d,k=batch(19773,10)
        a=estimate(net(norm(x)),b)
        for name,m in [('soft',k<4),('alias',(k==4)|(k==6)),('noise',(k==5)|(k==7)),
                       ('native',k==8),('blocks',k==9),('graphics',k>=10)]:
            print(name,int(m.sum()),'input MAE, prediction MAE',*[round(float(y[m].abs().mean()*255),5) for y in (d,d-a)])
    return mean.numpy(),std.numpy(),[q.detach().numpy() for q in net.parameters()]

def export(out,mean,std,params):
    def vec(row):return 'float4('+','.join(f'{v:.9g}' for v in row)+')'
    lines=['// Independent procedural training. See train_moonnr_detail.py.',
           'float4 PredictDetail(float4 a, float4 b, float4 c, float4 d) {']
    for i,u in enumerate('abcd'):
        t=slice(i*4,i*4+4)
        lines.append(f'    float4 n{i}=clamp(({u}-{vec(mean[t])})*{vec(1/std[t])},-4,4);')
    parts=['n0','n1','n2','n3']
    for j,prefix in enumerate(['h','g','p']):
        w,b=params[j*2:j*2+2]
        for i,(row,bias) in enumerate(zip(w,b)):
            expr=' + '.join([f'{bias:.9g}']+[f'dot({part},{vec(col)})' for part,col in zip(parts,row.reshape(-1,4))])
            if j<2:expr='max(0,'+expr+')'
            lines.append(f'    float {prefix}{i}={expr};')
        if j<2:parts=['float4('+','.join(prefix+str(i+t) for t in range(4))+')' for i in range(0,len(b),4)]
    lines+=['    return float4(saturate((p0+1)/3),saturate((p1+.38)/1.16),rcp(1+exp(-clamp(float2(p2,p3),-12,12))));','}','']
    with out.open('x',encoding='ascii',newline='\n') as f:f.write('\n'.join(lines))
if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output',type=Path,required=True)
    p.add_argument('--steps',type=int,default=3600)
    args=p.parse_args()
    export(args.output,*train(args.steps))

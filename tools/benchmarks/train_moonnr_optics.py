"""Train a phase-stable inverse kernel on independent CC0 material scans.

Use --data <directory with sources.csv and images>. No gameplay, test scans,
artist ratings or other renderer outputs enter the training or selection set.
"""
import argparse,csv,hashlib
from pathlib import Path
import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter
from scipy.fft import dctn,idctn
import torch
from torch import nn
import torch.nn.functional as F
from train_moonnr_detail import features,export

def read_sources(folder,role):
    out=[]
    for row in csv.DictReader((folder/'sources.csv').open(encoding='utf-8-sig')):
        if row['usage']!=role: continue
        file=folder/row['name']
        assert row['license']=='CC0' and hashlib.sha256(file.read_bytes()).hexdigest()==row['sha256'].lower()
        with Image.open(file) as img:
            assert img.size==(4096,4096)
            out.append(np.asarray(img.convert('L')))
    assert len(out)==(4 if role=='train' else 1)
    return out

def generate(img,seed,n=1536):
    rng=np.random.default_rng(seed)
    def rand():return rng.random((n,1,1),dtype='f')
    def blur(x,s):return gaussian_filter(x,(0,s,s),mode='reflect')
    def quant(x):return np.clip(np.rint(x),0,255).astype('f')
    V,U=np.mgrid[-8:8,-8:8].astype('f')[:,None]
    y0=rng.integers(61,len(img)-62,(n,1,1));x0=rng.integers(61,len(img[0])-62,(n,1,1))
    theta=rand()*6.283185
    sn,cs=np.sin(theta),np.cos(theta)
    footprint=.86+rand()*2.45
    skew=.68+rand()*.64
    phx,phy=rand(),rand()
    dx,dy=rand(),rand()
    # Both observations use the same surface. A separate projection,
    # quantization and illumination are applied after each camera shift.
    def project(phase):
        u=U+phx+phase*dx;v=V+phy+phase*dy
        a=(u*cs+v*sn)*footprint
        b=(v*cs-u*sn)*footprint*skew
        x=np.floor(a).astype('i');y=np.floor(b).astype('i')
        ax=a-x.astype('f');ay=b-y.astype('f')
        patch=0
        for oy in [0,1]:
            for ox in [0,1]:
                patch+=img[y+y0+oy,x+x0+ox]*(ax if ox else 1-ax)*(ay if oy else 1-ay)
        return patch
    p,q=project(0),project(1)
    mean=p.mean((1,2),keepdims=True)
    scale=np.maximum(p.std((1,2),keepdims=True),1.2)
    center=32+175*rand()
    contrast=2.1+36*rand()**1.75
    tilt=(rand()-.5)*3;grade=(rand()-.5)*3
    bg=rand()*2*np.pi
    f=.96+rand()*1.81;g=1.11+rand()*1.80
    arc=rand()*.24
    wa=.24+rand()*.52
    thread=rand()<.49
    pattern=rand()<.34
    stripe=rand()<.077
    gain=.89+.22*rand()
    light=(rand()-.5)*20
    k=rng.integers(0,14,(n,1,1))
    soft=k<8
    # Attenuation, additive sensor noise, stepped gradients and block
    # transforms are deliberately separate. Two phases share the cause.
    mix=rand()
    coarse=rand()*3.6+1
    qstep=(.25+rand()*4.7)*(.55+(U[:,:8,:8]+V[:,:8,:8]+16)*.27)
    def make_frame(x,phase):
        u=U+phase*dx;v=V+phase*dy
        a=(u*cs+v*sn);b=(v*cs-u*sn)
        y=(x-mean)/scale
        # Oblique threads carry high-frequency structure on top of
        # softer folds. Rotate both directions with the camera.
        weave=np.sin(a*f+bg+arc*np.cos(.93*b))+.75*np.sin(b*g+.4*np.cos(.6*a))
        weave+=np.where(thread,.33*np.cos(1.63*a+.14*b)+.29*np.sin(1.4*b-.33*a),0)
        y=np.where(pattern,.19*y+weave,y)
        y=np.where(stripe,(np.abs(a)<1.6)*4.+(b<.7)*2.,y)
        sharp=np.clip(center+tilt*u+grade*v+y*contrast,2,252).astype('f')
        if phase: sharp=sharp*gain+light
        target=quant(sharp)
        soft1=blur(sharp,.59)
        soft2=blur(sharp,.86)
        soft3=blur(sharp,1.1)
        defocus=np.where(k<2,(1-mix)*soft1+mix*soft2,(1-mix)*soft2+mix*soft3)
        # Additional variation of optical bandwidth and subpixel coverage
        # on woven and engraved materials. Preserve contrast in the label.
        defocus=np.where(pattern & (k<3),sharp*wa+soft3*(1-wa),defocus)
        defocus=np.where((k==3)|(k==4),soft2,defocus)
        noise=rng.standard_normal(x.shape,dtype='f')
        tile=np.where(k==12,soft1,sharp)
        blocks=tile.reshape(n,2,8,2,8).transpose(0,1,3,2,4)
        spectrum=dctn(blocks,axes=(-2,-1),norm='ortho')
        decoded=idctn(np.rint(spectrum/qstep[:,None,None])*qstep[:,None,None],axes=(-2,-1),norm='ortho')
        codec=decoded.transpose(0,1,3,2,4).reshape(x.shape)
        src=np.select([soft,k<11,k<13,k==13,k==14],
          [defocus,sharp,codec,np.rint(sharp/coarse)*coarse,sharp+noise*(.7+1.4*mix)],
          sharp+.36*(sharp-soft2))
        # Quantize correlated RGB samples before forming luma.
        off=2.1*np.cos(phase*.1+.7*bg+.16*y)
        src=np.where((k%3)==0,quant(src),.2126*quant(src+off)+.7152*quant(src)+.0722*quant(src-off*2.944))
        target=np.where(soft,target,src)
        s=src[:,4:12,4:12]
        center4=s[:,2:6,2:6]
        pix=lambda i,j:s[:,2+j:6+j,2+i:6+i]
        ring=lambda r:(pix(r,0)+pix(-r,0)+pix(0,r)+pix(0,-r))*.25
        diagonal=(pix(1,1)+pix(-1,1)+pix(1,-1)+pix(-1,-1))*.25
        cross=ring(1)
        basis=np.stack([center4-cross,cross-diagonal,cross-ring(2)],axis=-1)
        return features(s/255),basis,target[:,6:10,6:10]-center4
    frames=[make_frame(p,0),make_frame(q,1)]
    return [np.stack(t,1).astype('f') for t in zip(*frames)]+[np.concatenate((dx,dy),2).reshape(n,2),soft.reshape(n).astype('f')]

def dataset(images,seed,parts):
    groups=[generate(images[i%len(images)],seed+i) for i in range(parts)]
    return [torch.from_numpy(np.concatenate(q)) for q in zip(*groups)]

def aligned(e,flow):
    a,b=e[:,0],e[:,1]
    u,v=flow[:,0,None,None],flow[:,1,None,None]
    return b[:,:-1,:-1]-(1-u)*((1-v)*a[:,:-1,:-1]+v*a[:,1:,:-1])-u*((1-v)*a[:,:-1,1:]+v*a[:,1:,1:])

def evaluate(net,data,log=False):
    x,b,d,f,t=data
    out=net(x)
    # Same learned range as the 8-bit packing in GatherLightAndTexture.
    weights=out[:,:,:3].clamp_min(out.new_tensor([-1.,-2.,-1.])).minimum(out.new_tensor([6.,2.,1.]))
    confidence=torch.sigmoid(out[:,:,3])
    pred=(b*weights[:,:,None,None,:]).sum(-1).clamp(-21,21)*confidence[:,:,None,None]
    error=pred-d
    motion=aligned(error,f)
    def mse(u):return u.square().flatten(1).mean(1)
    normal=(1.2+.18*mse(b[...,0])+.017*mse(d)).detach()
    spatial=mse(error)
    stable=mse(motion)
    prior=(weights[:,0]-weights[:,1]).square().mean(1)
    # Do not penalize true changes in shading. Penalize only changes in
    # error after correspondence. Do not reward deconvolving native pixels.
    # Encourage recovery of true texture, even at frequencies where
    # a subpixel pan produces an honest change in high-frequency energy.
    def lap(z):
        return z[:,:,1:-1,1:-1]-.25*(z[:,:,2:,1:-1]+z[:,:,:-2,1:-1]+z[:,:,1:-1,:-2]+z[:,:,1:-1,2:])
    high=mse(lap(error))
    per=(spatial+.62*stable+.34*high)/normal
    loss=(per*(1+1.12*(1-t))).mean()+.015*prior.mean()+.0013*weights.square().mean()
    loss=loss+.93*F.binary_cross_entropy_with_logits(out[:,:,3],t[:,None].expand(-1,2))
    if log:
        for label,m in [('soft',t>0),('native/codec',t==0)]:
            print(label,'input, predicted, motion input, motion predicted, confidence',
                *(round(float(v[m].mean().sqrt()),4) for v in [mse(d),spatial,mse(aligned(d,f)),stable]),round(float(confidence[m].mean()),4),flush=True)
    return loss

def train(args):
    torch.set_num_threads(4)
    torch.manual_seed(71106)
    torch.use_deterministic_algorithms(True)
    dev=dataset(read_sources(args.data,'train'),171023,72)
    check=dataset(read_sources(args.data,'selection'),650997,6)
    print('training pairs',len(dev[0]),'selection pairs',len(check[0]),flush=True)
    m=dev[0].mean((0,1));std=dev[0].std((0,1)).clamp_min(.0001)
    for data in [dev,check]: data[0]=((data[0]-m)/std).clamp(-4,4)
    net=nn.Sequential(nn.Linear(16,28),nn.ReLU(),nn.Linear(28,16),nn.ReLU(),nn.Linear(16,4))
    opt=torch.optim.AdamW(net.parameters(),lr=.003)
    best=float('inf')
    for step in range(args.steps):
        ix=torch.randint(len(dev[0]),(512,))
        loss=evaluate(net,[a[ix] for a in dev])
        opt.zero_grad(set_to_none=True);loss.backward();opt.step()
        if step==args.steps*4//5:opt.param_groups[0]['lr']=.0005
        if (step+1)%400==0 or step==args.steps-1:
            with torch.no_grad():
                score=float(evaluate(net,check))
                if score<best:
                    best=score
                    weights={k:v.clone() for k,v in net.state_dict().items()}
                print(step+1,'selection',round(score,6),flush=True)
    net.load_state_dict(weights)
    with torch.no_grad():evaluate(net,check,True)
    return m.numpy(),std.numpy(),[w.detach().numpy() for w in net.parameters()]

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data',type=Path,required=True)
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--steps',type=int,default=4400)
    a=parser.parse_args()
    export(a.output,*train(a))
    text=a.output.read_text()
    text=text.replace('Independent procedural training. See train_moonnr_detail.py.','CC0 scan pairs. See train_moonnr_optics.py.')
    text=text[:text.index('    return float4(saturate((p0+1)/3)')]+'''    float confidence=rcp(1+exp(-clamp(p3,-12,12)));
    float3 gain=confidence*clamp(float3(p0,p1,p2),float3(-1,-2,-1),float3(6,2,1));
    return float4((gain+float3(1,2,1))/float3(7,4,2),confidence);
}
'''
    a.output.write_text(text,encoding='ascii',newline='\n')

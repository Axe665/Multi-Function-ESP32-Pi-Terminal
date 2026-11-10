#!/usr/bin/env python3
"""Train one metric-agnostic shared student for HyperVisor.

Target: 25-40 MB ONNX file, Pi 3B hard cap 50 MB.  Input is 21 dimensionless
window features; no metric names/module IDs.  This is a training scaffold, not
a production model: data/labels are synthetic and must be replaced.
"""
from __future__ import annotations
import argparse, json, math, random, sys
from pathlib import Path

def generic_features(raw: list[float]) -> list[float]:
    out=[]
    for i in range(3):
        n, mean, slope, z, lo, hi, last = raw[i*7:(i+1)*7]
        scale=abs(mean)+1e-6
        out += [math.log1p(max(0.0,n))/6.0,
                max(-3.0,min(3.0,z))/3.0,
                max(-5.0,min(5.0,slope*3600.0/scale)),
                max(0.0,min(10.0,(hi-lo)/scale)),
                max(-10.0,min(10.0,last/scale)),
                max(0.0,min(10.0,(hi-lo)/(abs(mean)+math.sqrt(scale)))),
                min(1.0,max(0.0,n/300.0))]
    return out

def main() -> int:
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--data',type=Path,required=True)
    ap.add_argument('--out',type=Path,required=True)
    ap.add_argument('--epochs',type=int,default=12)
    ap.add_argument('--batch-size',type=int,default=512)
    ap.add_argument('--seed',type=int,default=20261110)
    ap.add_argument('--holdout',type=int,default=6)
    ap.add_argument('--hidden1',type=int,default=6144)
    ap.add_argument('--hidden2',type=int,default=3072)
    args=ap.parse_args()
    try:
        import torch
        from torch import nn
        from torch.utils.data import DataLoader, TensorDataset
        import onnx
    except ImportError as e:
        print('missing dependency:',e,file=sys.stderr); return 2
    torch.manual_seed(args.seed); random.seed(args.seed)
    rows=[json.loads(x) for x in args.data.read_text().splitlines() if x.strip()]
    for r in rows: r['xf']=generic_features([float(v) for v in r['features']])
    metrics=sorted({r['metric'] for r in rows})
    holdout=set(metrics[-args.holdout:]) if args.holdout else set()
    train=[r for r in rows if r['metric'] not in holdout]
    test=[r for r in rows if r['metric'] in holdout]
    if not train or not test: raise SystemExit('bad split')
    mean=[sum(r['xf'][i] for r in train)/len(train) for i in range(21)]
    std=[math.sqrt(sum((r['xf'][i]-mean[i])**2 for r in train)/len(train)) or 1.0 for i in range(21)]
    def tens(rs):
        x=[[(r['xf'][i]-mean[i])/std[i] for i in range(21)] for r in rs]
        return torch.tensor(x,dtype=torch.float32),torch.tensor([r['label'] for r in rs],dtype=torch.long)
    xt,yt=tens(train); xe,ye=tens(test)
    counts=torch.bincount(yt,minlength=3).float(); weights=(counts.sum()/(counts+1e-6)).clamp(max=20)
    model=nn.Sequential(nn.Linear(21,args.hidden1),nn.ReLU(),nn.Dropout(0.10),
                        nn.Linear(args.hidden1,args.hidden2),nn.ReLU(),nn.Linear(args.hidden2,3))
    opt=torch.optim.AdamW(model.parameters(),lr=8e-4,weight_decay=1e-5)
    lossf=nn.CrossEntropyLoss(weight=weights)
    loader=DataLoader(TensorDataset(xt,yt),batch_size=args.batch_size,shuffle=True)
    torch.set_num_threads(16)
    model.train()
    for epoch in range(1,args.epochs+1):
        total=0.0
        for xb,yb in loader:
            opt.zero_grad(); loss=lossf(model(xb),yb); loss.backward(); opt.step()
            total+=float(loss.item())*len(xb)
        if epoch==1 or epoch%3==0: print(f'epoch {epoch} loss {total/len(xt):.4f}',flush=True)
    model.eval()
    with torch.no_grad():
        pred=model(xe).argmax(1); acc=float((pred==ye).float().mean())
        recalls={n:(float((pred[ye==i]==i).float().mean()) if (ye==i).any() else None) for i,n in enumerate(['info','watch','alert'])}
    args.out.mkdir(parents=True,exist_ok=True)
    onnx_path=args.out/'shared_student.onnx'; dummy=torch.zeros(1,21)
    torch.onnx.export(model,dummy,str(onnx_path),input_names=['features'],output_names=['risk_logits'],
                      dynamic_axes={'features':{0:'batch'},'risk_logits':{0:'batch'}},opset_version=17)
    onnx.checker.check_model(str(onnx_path))
    size=onnx_path.stat().st_size
    meta={'schema':'orpi.hv.shared-student.v1','name':'shared_student','version':'0.1.0',
          'target_mb':[70,100],'hard_cap_mb':50,'actual_bytes':size,
          'opset':17,'input':'features','output':'risk_logits','classes':['info','watch','alert'],
          'feature_order':['5m.n_log','5m.z','5m.rel_slope','5m.rel_range','5m.last_ratio','5m.span_ratio','5m.n_frac',
                           '1h.n_log','1h.z','1h.rel_slope','1h.rel_range','1h.last_ratio','1h.span_ratio','1h.n_frac',
                           '24h.n_log','24h.z','24h.rel_slope','24h.rel_range','24h.last_ratio','24h.span_ratio','24h.n_frac'],
          'feature_transform':'dimensionless_v1','normalization':{'mean':mean,'std':std},
          'train_metrics':sorted({r['metric'] for r in train}),'holdout_metrics':sorted(holdout),
          'holdout':{'n':len(test),'accuracy':acc,'recall':recalls},
          'safety':'synthetic generic data; not a production model'}
    (args.out/'shared_student.json').write_text(json.dumps(meta,ensure_ascii=False,indent=2)+'\n')
    print(json.dumps({'actual_mb':round(size/1e6,2),'holdout_accuracy':acc,'recall':recalls},ensure_ascii=False))
    return 0 if 70e6 <= size <= 100e6 else 3

if __name__=='__main__':
    raise SystemExit(main())

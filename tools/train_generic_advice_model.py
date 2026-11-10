#!/usr/bin/env python3
"""Train one metric-agnostic HyperVisor risk model.

Unlike train_advice_models.py, this model does not use metric names, module IDs
or per-theme thresholds.  It consumes dimensionless window features and learns
a generic statistical anomaly/trend risk (info/watch/alert).  This is the
cold-start model for metrics that have no dedicated model/profile.

Input: JSONL rows with `metric` and 21 raw features:
  [5m/1h/24h x n,mean,slope,z,min,max,last]
Labels are generated from generic z/slope statistics (see generic_features).
"""
from __future__ import annotations

import argparse, json, math, random, sys
from pathlib import Path

WINDOWS = ["5m", "1h", "24h"]
RAW = ["n", "mean", "slope", "z", "min", "max", "last"]
# 21 dimensionless features: n_log, z_clamped, relative_slope, relative_range, last_ratio, range_z
GENERIC = []
for w in WINDOWS:
    for f in ["n_log", "z", "rel_slope", "rel_range", "last_ratio", "span_ratio", "n_frac"]:
        GENERIC.append(f"{w}.{f}")

def generic_features(raw: list[float]) -> list[float]:
    out=[]
    for i, w in enumerate(WINDOWS):
        n, mean, slope, z, lo, hi, last = raw[i*7:(i+1)*7]
        scale = abs(mean) + 1e-6
        out += [
            math.log1p(max(0.0, n)) / 6.0,
            max(-3.0, min(3.0, z)) / 3.0,
            max(-5.0, min(5.0, slope * 3600.0 / scale)),
            max(0.0, min(10.0, (hi - lo) / scale)),
            max(-10.0, min(10.0, last / scale)),
            max(0.0, min(10.0, (hi - lo) / (abs(mean) + math.sqrt(scale)))),
            min(1.0, max(0.0, n / 300.0)),
        ]
    return out

def generic_label(raw: list[float]) -> int:
    # 只用统计量，不用 metric 名/单位/模块；不声称医学/安防结论。
    zmax = max(abs(raw[i*7+3]) for i in range(3))
    # 通用统计风险：只看相对 24h 基线的 z，不依赖 metric 名/单位。
    # 这是 cold-start 的弱标签；有 profile/人工标签时再训练专用模型。
    if zmax >= 1.8:
        return 2
    if zmax >= 0.9:
        return 1
    return 0

def load(path: Path):
    rows=[]
    for line in path.read_text(encoding='utf-8').splitlines():
        if not line.strip(): continue
        row=json.loads(line)
        if len(row.get('features',[])) != 21: continue
        row['gfeatures']=generic_features([float(v) for v in row['features']])
        row['glabel']=generic_label([float(v) for v in row['features']])
        rows.append(row)
    return rows

def main() -> int:
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--data',type=Path,required=True)
    ap.add_argument('--out',type=Path,required=True)
    ap.add_argument('--epochs',type=int,default=120)
    ap.add_argument('--batch-size',type=int,default=128)
    ap.add_argument('--seed',type=int,default=11)
    ap.add_argument('--device',default='cpu')
    ap.add_argument('--holdout-metric',action='append',default=[])
    args=ap.parse_args()
    try:
        import torch
        from torch import nn
        from torch.utils.data import DataLoader, TensorDataset
        from onnx import checker
    except ImportError as e:
        print(f'missing dependency: {e}', file=sys.stderr); return 2
    torch.manual_seed(args.seed); random.seed(args.seed)
    rows=load(args.data)
    holdout=set(args.holdout_metric) or {'sample.environment.light_lux','sample.environment.trigger_count'}
    train=[r for r in rows if r['metric'] not in holdout]
    test=[r for r in rows if r['metric'] in holdout]
    if not train: raise SystemExit('no training rows')
    mean=[sum(r['gfeatures'][i] for r in train)/len(train) for i in range(len(GENERIC))]
    std=[math.sqrt(sum((r['gfeatures'][i]-mean[i])**2 for r in train)/len(train)) or 1.0 for i in range(len(GENERIC))]
    def tensor(rs):
        import torch
        x=[[(r['gfeatures'][i]-mean[i])/std[i] for i in range(len(GENERIC))] for r in rs]
        return torch.tensor(x,dtype=torch.float32), torch.tensor([r['glabel'] for r in rs],dtype=torch.long)
    import torch
    from torch import nn
    from torch.utils.data import DataLoader, TensorDataset
    xt,yt=tensor(train); xe,ye=tensor(test) if test else (xt[:0],yt[:0])
    device=torch.device(args.device)
    model=nn.Sequential(nn.Linear(len(GENERIC),64),nn.ReLU(),nn.Dropout(0.1),
                        nn.Linear(64,32),nn.ReLU(),nn.Linear(32,3)).to(device)
    opt=torch.optim.AdamW(model.parameters(),lr=1e-3,weight_decay=1e-4)
    lossf=nn.CrossEntropyLoss()
    loader=DataLoader(TensorDataset(xt,yt),batch_size=args.batch_size,shuffle=True)
    for epoch in range(1,args.epochs+1):
        model.train(); total=0.0
        for xb,yb in loader:
            xb=xb.to(device); yb=yb.to(device)
            opt.zero_grad(); loss=lossf(model(xb),yb); loss.backward(); opt.step()
            total += float(loss.item())*len(xb)
        if epoch==1 or epoch%20==0: print(f'epoch {epoch} loss {total/len(xt):.4f}')
    model.cpu().eval()
    def eval(rs,x,y):
        if not rs: return {}
        with torch.no_grad():
            pred=model(x).argmax(1)
            return {'n':len(rs),'accuracy':float((pred==y).float().mean()),
                    'recall':{name: (float((pred[y==i]==i).float().mean()) if (y==i).any() else None)
                              for i,name in enumerate(['info','watch','alert'])}}
    report={'schema':'orpi.hv.generic-model-report.v1','train':eval(train,xt,yt),
            'holdout':eval(test,xe,ye),'holdout_metrics':sorted(holdout),
            'feature_names':GENERIC,'feature_transform':'dimensionless_v1'}
    args.out.mkdir(parents=True,exist_ok=True)
    onnx=args.out/'generic_risk.onnx'; dummy=torch.zeros(1,len(GENERIC))
    torch.onnx.export(model,dummy,str(onnx),input_names=['features'],output_names=['risk_logits'],
                      dynamic_axes={'features':{0:'batch'},'risk_logits':{0:'batch'}},opset_version=17)
    checker.check_model(str(onnx))
    meta={'schema':'orpi.hv.generic-model.v1','name':'generic_risk','version':'1.0.0',
          'opset':17,'input':'features','output':'risk_logits','classes':['info','watch','alert'],
          'feature_order':GENERIC,'feature_transform':'dimensionless_v1',
          'normalization':{'mean':mean,'std':std},'train_metrics':sorted({r['metric'] for r in train}),
          'holdout_metrics':sorted(holdout),
          'safety':'synthetic-data generic statistical model; not medical/security certification'}
    (args.out/'generic_risk.json').write_text(json.dumps(meta,ensure_ascii=False,indent=2)+'\n')
    (args.out/'evaluation.json').write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n')
    print(json.dumps(report,ensure_ascii=False,indent=2))
    print('wrote',onnx)
    return 0

if __name__=='__main__':
    raise SystemExit(main())

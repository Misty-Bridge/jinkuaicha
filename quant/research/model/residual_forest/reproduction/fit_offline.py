"""One offline fit against the approved, price-blind cohort. Native deployment uses only text."""
import os
for k in ("OMP_NUM_THREADS","MKL_NUM_THREADS","OPENBLAS_NUM_THREADS","NUMEXPR_NUM_THREADS","BLIS_NUM_THREADS"):
    os.environ[k]="1"
import argparse
import hashlib
import json
from pathlib import Path
import platform
import sys
from time import perf_counter
import numpy as np
import sklearn
from sklearn.ensemble import ExtraTreesRegressor
from threadpoolctl import threadpool_limits

GRID=np.array([0,.125,.25,.5,.75,1.,1.25,1.5,2.,2.5,3.,4.,6.,8.,12.,16.,32.,64.],np.float64)
NAMES="date code visible q qh mae log_low log_high q_n lag cls anchor plus minus realized error".split()
NAMES.extend([f"x{i}" for i in range(13)]+[f"y{i}" for i in range(36)])
PARAMS=dict(n_estimators=64,criterion="squared_error",max_depth=8,min_samples_leaf=256,
            max_features=9,bootstrap=False,random_state=20261230,n_jobs=1)

def require(ok,name):
    if not ok:
        raise ValueError(name)

def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def save(p,obj):
    with p.open("x",encoding="utf-8",newline="\n") as f:
        json.dump(obj,f,sort_keys=True,indent=2,allow_nan=False)

def dataset(path):
    with path.open("rb") as f:
        require(f.readline().strip().decode("ascii")==",".join(NAMES),"schema")
        t=np.loadtxt(f,delimiter=",",dtype=np.float64,ndmin=2)
    require(t.shape[1]==65 and np.isfinite(t).all(),"input")
    date,code,visible,q,qh,mae,l,u,n,lag,v,h,plus,minus,outcome,e=t[:,:16].T
    require(np.all(np.diff(date*1000000+code)>0),"chronology and uniqueness")
    require(np.all((date>=20210101)&(date<=20231231)&(visible<20240101180000)&
                   (visible>date*1000000+150500)),"time restriction")
    require(np.all((q>=0)&(qh>=0)&(mae>=0)&(l<=u)&(n>=60)&(n<=126)&(lag>=1)&(lag<=5)&
                   (plus>=0)&(minus>=0)&(v>0)&(h>0)&(outcome>0)),"domain")
    Q=np.maximum(q,1.)
    d=10000.*np.log(v/h)
    independent=np.column_stack((np.log(Q),q/Q,np.log(1.+qh),mae/Q,l/Q,u/Q,n/126.,lag,d,d/Q,
                                 np.abs(d)/Q,plus/Q,minus/Q)).astype(np.float32)
    X=np.ascontiguousarray(t[:,16:29],dtype=np.float32)
    require(np.array_equal(X,independent),"float32 feature mismatch")
    require(np.array_equal(t[:,16:29],X.astype(np.float64)),"binary32 serialization")
    independent_e=10000.*np.log(outcome/v)
    require(np.max(np.abs(independent_e-e))<=5.e-10,"error in bp")
    z=(e/Q)[:,None]
    Y=np.ascontiguousarray(t[:,29:],dtype=np.float64)
    require(np.array_equal(Y,np.column_stack((z>=GRID,-z>=GRID))),"target grid")
    z2=(independent_e/Q)[:,None]
    require(np.array_equal(Y,np.column_stack((z2>=GRID,-z2>=GRID))),"threshold mismatch")
    meta={"rows":len(X),"funds":len(np.unique(code)),"days":len(np.unique(date)),
          "first_decision":int(date.min()),"last_decision":int(date.max()),"last_reveal":int(visible.max()),
          "max_error_recompute_bp":float(np.max(np.abs(independent_e-e))),
          "x32_sha256":hashlib.sha256(X.astype("<f4",copy=False)).hexdigest(),
          "targets_sha256":hashlib.sha256(Y.astype("u1")).hexdigest()}
    return X,Y,meta

def vector(x):
    return " ".join(format(float(v),".17g") for v in x)

def export(model,mean,n,dst):
    nodes=leaves=0
    depths=[]
    with dst.open("x",encoding="ascii",newline="\n") as out:
        print("RF21 1 64 13 36 8 256 9 20261230",n,file=out)
        print("GRID",vector(GRID),file=out)
        print("MEAN",vector(mean),file=out)
        for i,tree in enumerate(model.estimators_):
            t=tree.tree_
            nodes+=t.node_count
            depths.append(int(t.max_depth))
            require(t.max_depth<=8 and np.array_equal(mean,t.value[0,:,0]),"regression semantics")
            print("TREE",i,t.node_count,file=out)
            for j in range(t.node_count):
                count=int(t.n_node_samples[j])
                require(count>=256,"empty leaf")
                a,b=int(t.children_left[j]),int(t.children_right[j])
                if a<0:
                    leaves+=1
                    y=t.value[j,:,0]
                    require(b<0 and np.all(np.diff(y.reshape(2,18),axis=1)<=0),"nonmonotone leaf")
                    print("L",j,count,vector(y),file=out)
                else:
                    print("N",j,count,int(t.feature[j]),format(t.threshold[j],".17g"),a,b,file=out)
        print("END",file=out)
    return {"sha256":sha(dst),"bytes":dst.stat().st_size,"nodes":nodes,"leaves":leaves,"depths":depths}

def main():
    p=argparse.ArgumentParser()
    p.add_argument("cohort",type=Path)
    p.add_argument("expected_sha256")
    p.add_argument("output",type=Path)
    p.add_argument("--verify-only",action="store_true")
    a=p.parse_args()
    require(sklearn.__version__=="1.7.2" and sys.byteorder=="little","runtime")
    require(sha(a.cohort)==a.expected_sha256.lower(),"cohort signature")
    X,Y,meta=dataset(a.cohort)
    meta.update({"cohort_sha256":a.expected_sha256.lower(),"sklearn":sklearn.__version__,
                 "numpy":np.__version__,"python":platform.python_version(),"code":sha(Path(__file__))})
    model=ExtraTreesRegressor(**PARAMS)
    meta["params"]=model.get_params(deep=False)
    if a.verify_only:
        save(a.output,meta)
        print("PASS feature verification",meta["rows"],sha(a.output))
        return
    a.output.mkdir(exist_ok=False)
    save(a.output/"before.json",meta)
    with threadpool_limits(limits=1):
        start=perf_counter()
        model.fit(X,Y)
        duration=perf_counter()-start
        digest=export(model,Y.mean(axis=0),len(X),a.output/"forest.txt")
        save(a.output/"model.json",dict(**digest,training_seconds=duration))
        start=perf_counter()
        p=model.predict(X)
        reference_seconds=perf_counter()-start
        require(np.isfinite(p).all() and np.max(np.diff(p.reshape(-1,2,18),axis=2))<=0,"mean monotonicity")
        # Reference predictions and split boundaries are validation data only.
        p.astype("<f8",copy=False).tofile(a.output/"reference.f64")
        boundary=[]
        for tree in model.estimators_:
            t=tree.tree_
            for k in np.flatnonzero(t.children_left>=0):
                threshold=t.threshold[k]
                j=int(t.feature[k])
                x=np.float32(threshold)
                xs=np.array([np.nextafter(x,np.float32(-np.inf)),x,
                             np.nextafter(x,np.float32(np.inf))],np.float32)
                require(xs[0]<=threshold<xs[-1],"threshold neighbors")
                for v in xs:
                    tmp=X[0].copy()
                    tmp[j]=v
                    boundary.append(tmp)
        xb=np.stack(boundary)
        bp=model.predict(xb)
        xb.astype("<f4",copy=False).tofile(a.output/"boundary.f32")
        bp.astype("<f8",copy=False).tofile(a.output/"boundary.f64")
    report={"reference_seconds":reference_seconds,"rows":len(X),"neighbors":len(xb),
            "files":{x.name:sha(x) for x in sorted(a.output.iterdir())}}
    save(a.output/"checks.json",report)
    print("PASS",meta["rows"],digest["sha256"],digest["bytes"],len(xb))
if __name__=="__main__":
    main()

"""Read-only structural audit of the native text export against the frozen fit matrix."""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
os.environ["OPENBLAS_NUM_THREADS"]="1"
import numpy as np

def require(ok,key):
    if not ok:
        raise ValueError(key)

def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def main():
    p=argparse.ArgumentParser()
    p.add_argument("train",type=Path)
    p.add_argument("model",type=Path)
    p.add_argument("expected_sha256")
    p.add_argument("report",type=Path)
    a=p.parse_args()
    require(sha(a.model)==a.expected_sha256,"model pin")
    before=json.loads((a.model.parent/"before.json").read_text(encoding="utf-8"))
    require(sha(a.train)==before["cohort_sha256"],"cohort pin")
    X=np.loadtxt(a.train,delimiter=",",skiprows=1,usecols=range(16,29),dtype=np.float32)
    Y=np.loadtxt(a.train,delimiter=",",skiprows=1,usecols=range(29,65),dtype=np.uint8)
    require(hashlib.sha256(X.tobytes()).hexdigest()==before["x32_sha256"],"X")
    require(hashlib.sha256(Y.tobytes()).hexdigest()==before["targets_sha256"],"Y")
    words=iter(a.model.read_text(encoding="ascii").splitlines())
    meta=next(words).split()
    require(meta[:-1]=="RF21 1 64 13 36 8 256 9 20261230".split() and int(meta[-1])==len(X),"header")
    knots=next(words).split()
    require(knots[0]=="GRID" and len(knots)==19,"grid")
    bias=next(words).split()
    require(bias[0]=="MEAN" and np.array_equal(Y.mean(axis=0),np.array(bias[1:],float)),"mean")
    internal=leaves=visited=ties=up=down=0
    max_feature=0
    treated=set()
    for i in range(64):
        tag,index,count=next(words).split()
        require(tag=="TREE" and int(index)==i,"order")
        batches={0:np.arange(len(X))}
        for j in range(int(count)):
            node=next(words).split()
            kind,idx,n=node[:3]
            batch=batches.pop(j)
            require(int(idx)==j and len(batch)==int(n) and int(n)>=256,"population")
            if kind=="L":
                observed=Y[batch].mean(axis=0)
                require(np.array_equal(observed,np.array(node[3:],float)),"leaf probabilities")
                require((np.diff(observed.reshape(2,18),axis=1)<=0).all(),"shape")
                leaves+=1
                visited+=len(batch)
            else:
                require(kind=="N","tag")
                feature=int(node[3])
                treated.add(feature)
                max_feature=max(max_feature,feature)
                split=np.float64(node[4])
                x=X[batch,feature].astype(np.float64)
                left=x<=split
                b0,b1=batch[left],batch[~left]
                require(len(b0)>0 and len(b1)>0 and x[left].max()<=split<x[~left].min(),"split")
                batches[int(node[5])]=b0
                batches[int(node[6])]=b1
                nearest=np.float32(split)
                low=np.nextafter(nearest,np.float32(-np.inf))
                high=np.nextafter(nearest,np.float32(np.inf))
                require(float(low)<=split<float(high),"neighbor bracket")
                up+=int(float(nearest)>split)
                down+=int(float(nearest)<split)
                ties+=int(float(nearest)==split)
                internal+=1
        require(not batches,"orphan nodes")
    require(next(words)=="END" and next(words,None) is None and visited==len(X)*64,"complete")
    data={"model":sha(a.model),"trees":64,"split_nodes":internal,"leaves":leaves,
          "routed_to_leaf":visited,"means_compared":leaves*36,"leaf_mean_changes":0,
          "count_changes":0,"split_columns":len(treated),"max_feature_index":max_feature,
          "threshold_rounded_up_if_float32":up,"threshold_rounded_down_if_float32":down,
          "threshold_exact_in_float32":ties}
    with a.report.open("x",encoding="utf-8") as f:
        json.dump(data,f,indent=2,sort_keys=True)
    print("PASS",data)
if __name__=="__main__":
    main()

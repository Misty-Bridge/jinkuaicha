"""Offline rational support certificates on stored, blinded binary64 arrays.

No market price, future truth, or model fitting. Integer arithmetic certifies
the mathematical simplex problem for the represented returns, not any vendor
data precision or the suitability of the assumed near-optimal set.
"""
import argparse
import csv
from collections import Counter
from dataclasses import dataclass
from fractions import Fraction as F
from pathlib import Path
from convert import cases


def check(b,msg):
    if not b:
        raise ValueError(msg)


def write(path,rows):
    with path.open("x",encoding="ascii",newline="") as f:
        out=csv.DictWriter(f,list(rows[0]))
        out.writeheader()
        out.writerows(rows)


def integers(v):
    pairs=[float(t).as_integer_ratio() for t in v]
    d=max(b for _,b in pairs)
    return [x*(d//b) for x,b in pairs],d


def dot(a,b):
    return sum(i*j for i,j in zip(a,b))


def envelope(A,Q):
    """Exact minimum over t>=0 of max_i(A_i + t Q_i)."""
    up=[(a,q) for a,q in zip(A,Q) if q>=0]
    check(bool(up),"no feasible simplex")
    # For every falling line find when it first meets ANY nondecreasing
    # line. Once all falling lines are below that envelope it cannot fall.
    meet=F(0)
    for a,q in zip(A,Q):
        if q<0:
            meet=max(meet,min(F(a-b,u-q) for b,u in up))
    value=max(a+meet*q for a,q in zip(A,Q))
    check(value==max(a+meet*q for a,q in up),"upper envelope")
    if meet>0:
        check(any(q<0 and a+meet*q==value for a,q in zip(A,Q)),"lower envelope")
    return value,meet


@dataclass
class Point:
    E:int
    G:list
    Gw:int
    D:int
    target:F

    def loss(self):
        return F(self.E,self.D)

    def lower(self):
        return max(F(0),F(self.E+min(self.G)-self.Gw,self.D))


def geometry(X,y,D,A,B,w):
    # D scales all coordinates of X,y, B scales A. Normalize weights
    # exactly to the simplex before evaluating the tangent and loss.
    W,_=integers(w)
    W0=sum(W)
    check(min(W)>=0 and W0>0 and len(W)==len(A),"invalid witness")
    pred=[dot(x,W) for x in X]
    err=[t-v*W0 for t,v in zip(pred,y)]
    G=[2*W0*dot(z,err) for z in zip(*X)]
    Gw=2*dot(err,pred)
    check(dot(G,W)==Gw*W0,"gradient")
    return Point(dot(err,err),G,Gw,len(X)*(W0*D)**2,F(dot(A,W),B*W0))


def cap(f):
    return f+max(F(1,100000000),f/20)


def certify(initial,v,A,B,sign,plane=None):
    low,high=cap(initial.lower()),cap(initial.loss())
    check(initial.loss()<=low,"training gap exceeds budget")
    t=F(1)
    if v.loss()>low:
        # Loss is convex, so the secant overestimates the true loss.
        t=(low-initial.loss())/(v.loss()-initial.loss())
    check(0<=t<=1 and (1-t)*initial.loss()+t*v.loss()<=low,"candidate")
    witness=sign*((1-t)*initial.target+t*v.target)
    z=v if plane is None else plane
    Q=[high.numerator*z.D+high.denominator*(z.Gw-z.E-g) for g in z.G]
    upper,meet=envelope([sign*i for i in A],Q)
    upper/=B
    lower=max(witness,sign*initial.target)
    check(upper>=lower,"inverted certificate")
    return lower,upper,t,meet


def status(x,z,lo_out,lo_in,hi_in,hi_out):
    if x>lo_in or z<hi_in:
        return "violated"
    if x<=lo_out and z>=hi_out:
        return "enclosed"
    return "undecided"


def execute(src,wit,oracle,out,aux=None,tangent=None):
    out.mkdir(exist_ok=False)
    zs={}; dual={}
    if tangent:
        with tangent.open(encoding="ascii") as f:
            for line in f:
                key,side,*vec=line.split()
                check((key,side) not in dual,"duplicate plane")
                dual[key,side]=vec
    with wit.open(encoding="ascii") as fp:
        for line in fp:
            key,f,side,*vec=line.split()
            if float(f)==.05:
                check((key,side) not in zs,"duplicate witness")
                zs[key,side]=vec
    with oracle.open(encoding="ascii",newline="") as fp:
        refs={r["id"]:r for r in csv.DictReader(fp) if float(r["fraction"])==.05}
    if aux:
        with aux.open(encoding="ascii",newline="") as fp:
            extras={r["id"]:r for r in csv.DictReader(fp) if r["pairs"]=="32"}
    stats=[];exact=[]
    for case,T,H,d,s,v,lo,hi,il,ih,w,a,data in cases(src):
        n,p=len(data),len(a)
        r=refs.pop(case)
        if r["f0"]=="NA":
            print("unavailable",case,r["status"])
            continue
        matrix,D=integers([x for row in data for x in row[2:]])
        y=matrix[::p+1]
        X=[matrix[k+1:k+p+1] for k in range(0,n*(p+1),p+1)]
        A,B=integers(a)
        def values(z):
            return geometry(X,y,D,A,B,z)
        def price(ret):
            return (F(H)*(1+ret)-F(d))/F(s)
        initial=values(w)
        below=values(zs.pop((case,"low")));above=values(zs.pop((case,"high")))
        down=certify(initial,below,A,B,-1,values(dual.pop((case,"low"))) if tangent else None)
        up=certify(initial,above,A,B,1,values(dual.pop((case,"high"))) if tangent else None)
        l0,l1,u1,u0=price(-down[1]),price(-down[0]),price(up[0]),price(up[1])
        check(l0<=l1<=u1<=u0,"order")
        gap=max(l1-l0,u0-u1)
        threshold=F(1,10**10)*max(1,F(v))
        # Cross-check claimed endpoints against the entire exact bracket.
        # This is an absolute-error test, not a directed-rounding claim for C++.
        err=max(abs(F(float(r[k]))-z) for k,ends in
                [("min_outer",(l0,l1)),("min_inner",(l0,l1)),
                 ("max_inner",(u1,u0)),("max_outer",(u1,u0))] for z in ends)
        stat=dict(id=case,p=p,n=n,exact_f_gap=float(initial.loss()-initial.lower()),
                  L_out=float(l0),L_in=float(l1),U_in=float(u1),U_out=float(u0),
                  bracket=float(gap),cpp_err_bound=float(err),resolved=int(err<=threshold),
                  take_low=float(down[2]),take_high=float(up[2]),
                  original=status(F(lo),F(hi),l0,l1,u1,u0))
        if aux:
            other=extras.pop(case)
            for m in ("ad","joint"):
                stat[m]=status(F(float(other[m+"_lo"])),F(float(other[m+"_hi"])),l0,l1,u1,u0)
        stats.append(stat)
        exact.append(dict(id=case,f_min=initial.lower(),f_max=initial.loss(),
                          L_out=l0,L_in=l1,U_in=u1,U_out=u0,t_low=down[2],t_high=up[2],
                          scaled_dual_low=down[3],scaled_dual_high=up[3]))
    check(not refs and not zs and not dual,"leftover")
    write(out/"summary.csv",stats)
    write(out/"rationals.csv",exact)
    for col in ["resolved","original"]+(["ad","joint"] if aux else []):
        print(col,dict(Counter(r[col] for r in stats)))
    print("max_bracket",max(r["bracket"] for r in stats))
    print("max_cpp_err_bound",max(r["cpp_err_bound"] for r in stats))
    print("min_convex_weight",min(float(r[k]) for r in stats for k in ("take_low","take_high")))
    if any("violated" in r.values() for r in stats):
        raise RuntimeError("outer bound violation")


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    for name in ["src","witness","oracle","out"]:
        p.add_argument(name,type=Path)
    p.add_argument("--aux",type=Path)
    p.add_argument("--tangent",type=Path)
    x=p.parse_args()
    execute(x.src,x.witness,x.oracle,x.out,x.aux,x.tangent)

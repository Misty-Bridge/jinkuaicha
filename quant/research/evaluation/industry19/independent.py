"""Verify blockwise total variation by integer max flow, witnesses and LP/MILP.

Reads only integral cases and frozen results. No exchange files, fund IDs or holding
fields are needed; the case key is opaque. HiGHS is run in one thread.
"""
import csv
import hashlib
import json
from pathlib import Path
import sys
import warnings

import networkx as nx
import numpy as np
import scipy
from scipy.optimize import Bounds, LinearConstraint, linprog, milp


def check(value, reason):
    if not value:
        raise ValueError(reason)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read_case(line):
    name,*tokens = line.split()
    it = iter(map(int,tokens))
    n,a,b,d = (next(it) for _ in range(4))
    check(1<=n<=19 and a>0 and b>0 and d>0, "shape")

    def get(count):
        side=[]
        for _ in range(count):
            mass=next(it)
            low,high=zip(*[(next(it),next(it)) for _ in range(n)])
            check(all(0<=l<=u<=mass for l,u in zip(low,high)), "item")
            check(sum(low)<=mass<=sum(high),"feasibility")
            side.append((mass,low,high))
        check(sum(r[0] for r in side)==d, "total")
        return side
    left,right=get(a),get(b)
    check(next(it,None) is None, "trailing data")
    return name,n,d,left,right


def allocate(block, order, used):
    mass,lo,hi=block
    w = [l+f for l,f in zip(lo,used)]
    residual=mass-sum(w)
    check(residual>=0,"overfilled")
    for j in order:
        extra=min(residual,hi[j]-w[j])
        w[j]+=extra
        residual-=extra
    check(sum(w)==mass and all(a<=v<=b for a,v,b in zip(lo,w,hi)), "infeasible allocation")
    return w


def distance(p,q):
    left=[sum(v) for v in zip(*p)]
    right=[sum(v) for v in zip(*q)]
    check(sum(left)==sum(right),"unequal mass")
    return sum(max(a-b,0) for a,b in zip(left,right))


def exact_min(n,d,left,right):
    graph=nx.DiGraph()
    for j in range(n):
        graph.add_edge("s",j,capacity=sum(r[1][j] for r in left))
        graph.add_edge(j,"t",capacity=sum(r[1][j] for r in right))
    for side_idx, side in enumerate([left,right]):
        for i,(mass,lo,hi) in enumerate(side):
            node=(side_idx,i)
            u,v=("s",node) if not side_idx else (node,"t")
            graph.add_edge(u,v,capacity=mass-sum(lo))
            for j in range(n):
                u,v=(node,j) if not side_idx else (j,node)
                graph.add_edge(u,v,capacity=hi[j]-lo[j])
    value,flow=nx.maximum_flow(graph,"s","t",flow_func=nx.algorithms.flow.edmonds_karp)
    p=[allocate(b,range(n),[flow[(0,i)][j] for j in range(n)]) for i,b in enumerate(left)]
    q=[allocate(b,range(n),[flow[j][(1,i)] for j in range(n)]) for i,b in enumerate(right)]
    check(distance(p,q)==d-value,"nonoptimal integer lower witness")
    return d-value,[p,q]


def exact_max(n,left,right,mask):
    order=sorted(range(n),key=lambda i:(-(mask>>i & 1),i))
    p=[allocate(b,order,[0]*n) for b in left]
    q=[allocate(b,order[::-1],[0]*n) for b in right]
    return distance(p,q),[p,q]


def cross(n,d,left,right):
    # Separate optimization: use the individual cell amounts as continuous
    # variables; minimize the sum of absolute values, then maximize positive
    # parts using independent binary signs and the universal bound |diff|<=1.
    blocks=left+right
    p=len(blocks)
    m=n*p
    low=np.array([v/d for _,lo,_ in blocks for v in lo])
    high=np.array([v/d for _,_,hi in blocks for v in hi])
    masses=np.array([v/d for v,_,_ in blocks])
    equality=np.kron(np.eye(p),np.ones((1,n)))
    diff=np.hstack([np.eye(n)*(1 if i<len(left) else -1) for i in range(p)])
    I=np.eye(n)
    O=np.zeros((n,n))
    z=np.zeros((n,m))
    options=dict(threads=1,primal_feasibility_tolerance=1e-10,dual_feasibility_tolerance=1e-10)
    with warnings.catch_warnings():
        warnings.filterwarnings("ignore",message="Unrecognized options detected.*")
        lower=linprog(np.r_[np.zeros(m),np.ones(n)*.5],
            A_eq=np.c_[equality,np.zeros((p,n))], b_eq=masses,
            A_ub=np.block([[diff,-I],[-diff,-I]]),b_ub=np.zeros(2*n),
            bounds=list(zip(low,high))+[(0,1)]*n,method="highs",options=options)
        # z_i >= diff_i; z_i <= b_i; z_i <= 1-b_i + diff_i.
        ub=np.block([[diff,-I,O],[z,I,-I],[-diff,I,I]])
        ceil=np.r_[np.zeros(2*n),np.ones(n)]
        upper=milp(np.r_[np.zeros(m),-np.ones(n),np.zeros(n)],
            integrality=np.r_[np.zeros(m+n),np.ones(n)],
            bounds=Bounds(np.r_[low,np.zeros(2*n)],np.r_[high,np.ones(2*n)]),
            constraints=[LinearConstraint(np.c_[equality,np.zeros((p,2*n))],masses,masses),
                         LinearConstraint(ub,np.full(3*n,-np.inf),ceil)],
            options=dict(**options,mip_rel_gap=0.,mip_abs_gap=0.,mip_feasibility_tolerance=1e-9))
    check(lower.success and upper.success,"optimization failure")
    a,b=lower.fun,-upper.fun
    for solution,obj in [(lower.x[:m],a),(upper.x[:m],b)]:
        check(np.max(np.abs(equality@solution-masses))<1e-7,"solver mass")
        check(min(np.min(solution-low),np.min(high-solution))>-1e-7,"solver box")
        check(abs(np.abs(diff@solution).sum()*.5-obj)<1e-7,"solver primal")
    return float(a),float(b),float(upper.mip_gap)


def verify(bank,output):
    check(bank.is_dir() and not output.exists(),"new audit directory required")
    for path in (bank/"prepared.sha",bank/"result.sha"):
        for text in path.read_text(encoding="utf8").splitlines():
            h,name=text.split("  ",1)
            check(Path(name).name==name and digest(bank/name)==h,"invalid archive")
    with (bank/"results.csv").open(encoding="utf8",newline="") as fp:
        rows=list(csv.DictReader(fp))
    expected={r["key"]:r for r in rows}
    cases=(bank/"cases.txt").read_text(encoding="ascii").splitlines()
    check(len(cases)==len(expected)==len(rows),"job count")
    witnesses={}
    diagnostics=[]
    for line in cases:
        name,n,d,left,right=read_case(line)
        check(name not in witnesses,"duplicate case")
        r=expected[name]
        check(int(r["dimensions"])==n and int(r["subsets"])==2**n and int(r["denominator"])==d,"shape mismatch")
        a,u=exact_min(n,d,left,right)
        b,v=exact_max(n,left,right,int(r["maximum_mask"]))
        check((a,b)==(int(r["minimum"]),int(r["maximum"])),name+" integer disagreement")
        lo,hi,gap=cross(n,d,left,right)
        witnesses[name]=dict(den=d,minimum=u,maximum=v)
        diagnostics.append(dict(key=name,flow_gap_num=a-int(r["minimum"]),witness_gap_num=b-int(r["maximum"]),
            lp=lo,mip=hi,lp_abs_gap=abs(a/d-lo),mip_abs_gap=abs(b/d-hi),mip_optimality_gap=gap))
    info=dict(jobs=len(diagnostics),solver="SciPy HiGHS and NetworkX Edmonds-Karp",
              scipy=scipy.__version__,numpy=np.__version__,networkx=nx.__version__,
              integer_disagreements=0,max_lp=max(r["lp_abs_gap"] for r in diagnostics),
              max_mip=max(r["mip_abs_gap"] for r in diagnostics),
              max_model_gap=max(r["mip_optimality_gap"] for r in diagnostics),
              evidence_sha=digest(bank/"results.csv"),source_sha=digest(Path(__file__)))
    output.mkdir()
    with (output/"solver.csv").open("x",newline="",encoding="utf8") as f:
        w=csv.DictWriter(f,fieldnames=list(diagnostics[0]),lineterminator="\n")
        w.writeheader()
        w.writerows(diagnostics)
    for key,data in [("verification",info),("witness",witnesses)]:
        with (output/(key+".json")).open("x",encoding="utf8",newline="\n") as file:
            json.dump(data,file,allow_nan=False,sort_keys=True,indent=2 if key=="verification" else None)
            file.write("\n")
    print(info)
    check(max(info["max_lp"],info["max_mip"],info["max_model_gap"])<1e-7,"numeric disagreement")


if __name__=="__main__":
    verify(Path(sys.argv[1]),Path(sys.argv[2]))

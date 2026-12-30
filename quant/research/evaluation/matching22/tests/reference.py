"""Independent integer-cost assignments, exact slot ordering and verifiable endpoints."""
from bisect import bisect_left, bisect_right
from collections import Counter
from dataclasses import dataclass
from fractions import Fraction
from itertools import chain, permutations, product

if not __debug__:
    raise RuntimeError("assertions required")

METHODS = {
    'S0-Z': ('s', 'z'), 'T-Z': ('t', 'z'), 'S0-T': ('s', 't'),
    'Z': ('z', ''), 'S0': ('s', ''), 'T': ('t', ''),
    'S0_and_Z': ('sz', ''), 'T_and_Z': ('tz', ''), 'S0_and_T': ('st', ''), 'all_three': ('szt', ''),
}

@dataclass(frozen=True, slots=True)
class Point:
    key: tuple
    c: Fraction
    r: Fraction | None
    loss: int
    flags: str

def point(row):
    p,v=Fraction(row['price']),Fraction(row['estimate'])
    assert p>0 and v>0 and p!=v
    n=Fraction(row['nav']) if row['nav'] else None
    if n is not None:
        assert n>0 and int(row["loss"]) == int((p-v)*(p-n)<=0)
    else:
        assert row['loss']=='-1'
    flags=''.join(t for t,k in (('z','z'),('s','s0'),('t','tail')) if int(row[k]))
    return Point(tuple(row[k] for k in ('scope','date','board','code')),p/v,
                 n/v if n is not None else None,int(row['loss']),flags)

def acts(row,rule):
    return bool(rule) and all(x in row.flags for x in rule)

def direct(row,assigned):
    return int((row.c-1)*(row.c-assigned)<=0)

def enumerate_assignments(rows):
    """All completions. Each unverified position uses one shared, unmoved bit."""
    slots=[row.r for row in rows if row.r is not None]
    low={name:len(rows)+1 for name in METHODS}
    high={name:-len(rows)-1 for name in METHODS}
    coeff={name:[acts(row,a)-acts(row,b) for row in rows] for name,(a,b) in METHODS.items()}
    for perm in permutations(slots):
        for bits in product((0,1),repeat=len(rows)-len(slots)):
            labels=iter(bits)
            assigned=iter(perm)
            losses=[next(labels) if row.r is None else direct(row,next(assigned)) for row in rows]
            for name,weights in coeff.items():
                value=sum(w*l for w,l in zip(weights,losses))
                low[name]=min(low[name],value)
                high[name]=max(high[name],value)
    return {name:(low[name],high[name]) for name in METHODS}

def generic_matrix(rows):
    """Coordinate compression preserves all equalities without binary rounding."""
    import numpy as np
    points=sorted(set(chain((x.c for x in rows),(x.r for x in rows),(Fraction(1),))))
    rank={x:i for i,x in enumerate(points)}
    c=np.array([rank[x.c] for x in rows],dtype=np.int64)[:,None]
    r=np.array([rank[x.r] for x in rows],dtype=np.int64)[None,:]
    return ((c-rank[1])*(c-r)<=0).astype(np.int8)

def solve_dense(losses,coeff):
    from scipy.optimize import linear_sum_assignment
    import numpy as np
    cost=losses*np.asarray(coeff,dtype=np.int8)[:,None]
    result=[]
    for maxim in (False,True):
        rows,cols=linear_sum_assignment(cost,maximize=maxim)
        assert len(cols)==len(coeff) and len(set(cols.tolist()))==len(cols)
        result.append(int(cost[rows,cols].sum()))
    return tuple(result)

def interval_witness(verified,coeff,maximize):
    """Construct an attaining complete permutation with generic interval scheduling.

    Earliest deadline first, taking the first free slot at or after the release index.
    Sorted slots keep a separate identity for each equal value. Unused positions and
    slots are paired only after all favorable requests have been processed.
    """
    n=len(verified)
    order=sorted(range(n),key=lambda j:verified[j].r)
    slots=[verified[j].r for j in order]
    events=[]
    for i,(row,w) in enumerate(zip(verified,coeff)):
        if not w:continue
        wrong=(w>0)==maximize
        c=row.c
        if c>1:
            cut=bisect_left(slots,c)
            lo,hi=(cut,n) if wrong else (0,cut)
        else:
            cut=bisect_right(slots,c)
            lo,hi=(0,cut) if wrong else (cut,n)
        if lo<hi:events.append((hi,lo,i))
    parent=list(range(n+1))
    def first(k):
        while k!=parent[k]:
            parent[k]=parent[parent[k]]
            k=parent[k]
        return k
    assignment=[-1]*n
    for hi,lo,i in sorted(events):
        j=first(lo)
        if j>=hi:continue
        assignment[i]=order[j]
        parent[j]=first(j+1)
    spare=iter(sorted(set(order)-set(assignment)))
    perm=[j if j>=0 else next(spare) for j in assignment]
    assert sorted(perm)==list(range(n))
    score=sum(w*direct(row,verified[j].r) for w,row,j in zip(coeff,verified,perm) if w)
    return score,perm

def verify_certificate(verified,coeff,row,upper):
    """Use the supplied Hall witness as a dual bound. No maximization or DP here."""
    a,h=(int(row[('hi_' if upper else 'lo_')+x]) for x in ('a','h'))
    n=len(verified)
    assert a>=0 and h>=0 and a+h<=n
    slots=sorted(p.r for p in verified)
    # A request is counted only if its entire favorable set is in the
    # declared prefix (respectively suffix). Evaluate the first outside slot.
    count=0
    for w,r in zip(coeff,verified):
        if w==0: continue
        wrong=(w>0)==upper
        prefix=(r.c<1)==wrong
        if prefix:
            contained=(a==n or direct(r,slots[a])!=wrong)
        else:
            contained=(h==n or direct(r,slots[n-h-1])!=wrong)
        count+=contained
    deficit=count-a-h
    assert deficit==int(row['upper_deficit' if upper else 'lower_deficit'])>=0
    value=coeff.count(1)-deficit if upper else deficit-coeff.count(-1)
    assert value==int(row['known_high' if upper else 'known_low'])

def expected_counts(data,name):
    a,b=METHODS[name]
    total=Counter()
    verified=[]
    coeff=[]
    for p in data:
        left,right=acts(p,a),acts(p,b)
        total['admitted']+=1
        total['a']+=left
        total['b']+=right
        total['both']+=left and right
        if p.r is None:
            total['missing_a_only']+=left and not right
            total['missing_b_only']+=right and not left
            total['missing_both']+=left and right
        else:
            verified.append(p)
            coeff.append(left-right)
            total['verified']+=1
            total['known_a_only']+=left and not right
            total['known_b_only']+=right and not left
            total['wrong_a']+=left*p.loss
            total['wrong_b']+=right*p.loss
            total['wrong_both']+=(left and right)*p.loss
    total['observed']=total['wrong_a']-total['wrong_b']
    total['fixed_low']=total['observed']-total['missing_b_only']
    total['fixed_high']=total['observed']+total['missing_a_only']
    return total,verified,coeff

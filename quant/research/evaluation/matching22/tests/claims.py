"""Finite attempts to falsify the adjacent decision claims. These tests are not proofs."""
from collections import Counter
from itertools import product

if not __debug__:
    raise RuntimeError("assertions required")

# Two indistinguishable markets. Positive thresholds strictly below one.
signs=list(product((-1,1),repeat=2))
laws=[]
for flip in (1,-1):
    law=[(flip*x,-flip*y) for x,y in signs]
    laws.append(law)
assert Counter(laws[0])==Counter(laws[1])
risk=[]
for pick in product((0,1),repeat=len(signs)):
    count=[sum(sign[j]*err[j]>0 for sign,err,j in zip(signs,law,pick)) for law in laws]
    assert sum(count)==4 and max(count)>=2
    risk.append(max(count))
assert min(risk)==2

# Work in eighths. W=(Ghat+T)/2 may lie halfway between two grid points.
grid=range(0,9,2)
choices=0
for truth,tail,forecaster,empirical in product(grid,repeat=4):
    estimate=(forecaster+empirical)//2
    e=abs(forecaster-tail)//2+abs(empirical-tail)//2+abs(tail-truth)
    assert abs(truth-estimate)<=e
    for cost in grid:
        if (estimate<=cost)!=(truth<=cost):
            assert abs(truth-cost)<=e
        choices+=1

# A stronger bound uses |W-rho| directly on the symmetric difference.
checks=0
for tuples in product(list(product(grid,repeat=2)),repeat=3):
    truth,estimate=zip(*tuples)
    optimal=sorted(range(3),key=lambda i:(truth[i],i))
    selected=sorted(range(3),key=lambda i:(estimate[i],i))
    dif=[abs(a-b) for a,b in tuples]
    for k in (1,2,3):
        a,b=set(selected[:k]),set(optimal[:k])
        excess=sum(truth[i] for i in a)-sum(truth[i] for i in b)
        assert 0<=excess<=sum(dif[i] for i in a^b)<=2*max(dif)*len(a-b)
        if k<3 and truth[optimal[k]]-truth[optimal[k-1]]>2*max(dif):
            assert a==b
        checks+=1

interp=0
for left,z,right,fit_a,fit_b in product(grid,repeat=5):
    if not left>=z>=right:continue
    delta=max(abs(left-fit_a),abs(right-fit_b))
    for t in (1,2,3):
        # Fraction t/4 of the grid gap, all comparisons in integers.
        assert abs((4-t)*fit_a+t*fit_b-4*z)<=4*(delta+left-right)
        interp+=1
    assert abs(fit_a-z)<=delta+left
print("policies",len(risk),"free decisions",choices,"quota checks",checks,"interpolation",interp)

"""Enumerate small integer grids and vertices as an independent bounds regression test."""
import csv
import itertools
import random
import subprocess
import sys


def pack(key, den, a, b):
    n = len(a[0][1])
    fields = [key,n,len(a),len(b),den]
    for mass, lo, hi in a+b:
        assert len(lo) == len(hi) == n
        fields += [mass,*itertools.chain.from_iterable(zip(lo,hi))]
    return " ".join(map(str,fields))


def brute_grid(side,vertices=False):
    n = len(side[0][1])
    outputs = set([(0,)*n])
    for mass, lo, hi in side:
        choices = []
        for v in itertools.product(*(range(a,b+1) for a,b in zip(lo,hi))):
            if sum(v)!=mass:
                continue
            if vertices and sum(x<y<z for x,y,z in zip(lo,v,hi))>1:
                continue
            choices.append(v)
        outputs = {tuple(x+y for x,y in zip(v,w)) for v in outputs for w in choices}
    return outputs


def tv(p,q):
    return sum(abs(a-b) for a,b in zip(p,q))//2


def brute(a,b):
    left, right = brute_grid(a), brute_grid(b)
    values = [tv(v,w) for v in left for w in right]
    # Every vertex of a box with one integral mass constraint is integral.
    # A maximizer of this convex objective exists among those vertices.
    v = max(tv(x,y) for x in brute_grid(a,True) for y in brute_grid(b,True))
    assert v == max(values)
    return min(values),v


def draw(rng,n,den):
    remaining = den
    result = []
    for i in reversed(range(rng.randint(1,3))):
        m = rng.randint(0,remaining) if i>0 else remaining
        remaining -= m
        observed=[0]*n
        for _ in range(m):
            observed[rng.randrange(n)] += 1
        lo = [rng.randint(0,k) for k in observed]
        hi = [rng.randint(k,m) for k in observed]
        result.append((m,lo,hi))
    return result


def main(binary):
    rng = random.Random(20191231)
    # Two partial disclosures, a saturated block, fully known, no information,
    # zero mass, single coordinate and a gap of one unit at 35-digit resolution.
    fixed = (6,[0,1,5],[0,1,5])
    partial = (6,[1,2,1],[6,6,6])
    free = (6,[0,0,0],[6,6,6])
    zero = (0,[0,0,0],[0,0,0])
    tests = [(6,[fixed],[fixed]),(6,[fixed],[free]),(6,[partial],[(6,[4,0,2],[6,6,6])]),
             (6,[zero,fixed],[(6,[0,0,0],[1,2,3])]),(6,[free],[free])]
    for n in range(1,6):
        for _ in range(60):
            den = rng.randint(1,6)
            tests.append((den,draw(rng,n,den),draw(rng,n,den)))
    lines = []
    expected = {}
    for i,(den,a,b) in enumerate(tests):
        for x,y in ((a,b),(b,a)):
            key = "k"+str(len(lines))
            lines.append(pack(key,den,x,y))
            expected[key] = brute(x,y)
    den = 10**35
    lines.append(pack("precise",den,[(den,[den,0],[den,0])],
                      [(den,[den-1,1],[den-1,1])]))
    expected["precise"] = (1,1)
    v = [0]*19
    v[17] = 6
    lines.append(pack("real_dimension",6,[(6,v,v)],[(6,[0]*19,[6]*19)]))
    expected["real_dimension"] = (0,6)
    out=subprocess.run([binary],input="\n".join(lines)+"\n",capture_output=True,text=True,check=True)
    results=list(csv.DictReader(out.stdout.splitlines()))
    assert [r["key"] for r in results]==list(expected)
    for r in results:
        assert int(r["subsets"])==2**int(r["dimensions"])
        assert expected[r["key"]] == (int(r["minimum"]),int(r["maximum"])),r
    bad = [
        pack("bad",6,[(6,[3,2,2],[6,6,6])],[fixed]),
        pack("bad",6,[(6,[0,0,0],[2,2,1])],[fixed]),
        pack("bad",6,[(6,[4,0,0],[3,6,6])],[fixed]),
        pack("bad",6,[(6,[-1,0,0],[6,6,6])],[fixed]),
        pack("bad",6,[(6,[0,0,0],[7,6,6])],[fixed]),
        pack("bad",7,[fixed],[fixed]),
        pack("bad",6,[fixed],[fixed])+" trailing",
        lines[0], "key 20 1 1 1", "key 1 1 1 "+str(1<<121), "key 1 1 0 1", ""
    ]
    for invalid in bad:
        out = subprocess.run([binary],input=lines[0]+"\n"+invalid+"\n",text=True,capture_output=True)
        assert out.returncode and not out.stdout,invalid
    print("grid_and_vertex_cases",len(lines),"invalid_inputs_rejected",len(bad))


if __name__ == "__main__":
    main(sys.argv[1])

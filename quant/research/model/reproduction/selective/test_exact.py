"""Independent low-dimensional checks of the exact dual and primal bounds."""
from fractions import Fraction as F
from itertools import product
from pathlib import Path
import random
import tempfile
import unittest
from certify import cap,certify,envelope,geometry,integers
from convert import cases,FIELDS


class Certificates(unittest.TestCase):
    def test_vertex_enumeration(self):
        # Intersect a simplex with one half-space Q'w>=0. A vertex either
        # uses a single feasible coordinate or cuts a simplex edge.
        count=0
        for slopes in product((-2,-1,0,1,2),repeat=3):
            if max(slopes)<0:
                continue
            for objective in product((-2,0,1),repeat=3):
                feasible=[F(a) for a,b in zip(objective,slopes) if b>=0]
                for a,q in zip(objective,slopes):
                    for b,p in zip(objective,slopes):
                        if q<0<p:
                            feasible.append(F(a*p-b*q,p-q))
                estimate,t=envelope(objective,slopes)
                self.assertEqual(max(feasible),estimate)
                self.assertGreaterEqual(t,0)
                count+=1
        self.assertEqual(count,3159)
        with self.assertRaises(ValueError):
            envelope([0,1],[-2,-1])

    def test_primal(self):
        # f(w)=(w0-w1)^2/16. For eps=1/10^8, the exact weight range is
        # .5 + or - .0002. The optimum is not a simplex vertex.
        X=[[1,-1]]*4; y=[0]*4; A=[1,-1]
        def point(w):
            return geometry(X,y,4,A,1,w)
        mid=point([1,1])
        self.assertEqual(mid.loss(),0)
        self.assertEqual(mid.lower(),0)
        for sign in (-1,1):
            endpoint=point([2500+sign,2500-sign])
            self.assertEqual(endpoint.loss(),F(1,100000000))
            lo,hi,t,dual=certify(mid,endpoint,A,1,sign)
            self.assertEqual(lo,F(1,2500));self.assertEqual(hi,lo);self.assertEqual(t,1)
            moved=point([2500+2*sign,2500-2*sign])
            lo,hi,t,dual=certify(mid,moved,A,1,sign,endpoint)
            self.assertEqual(hi,F(1,2500));self.assertLess(lo,hi);self.assertEqual(t,F(1,4))
        self.assertEqual(cap(F(1)),F(21,20))
        with self.assertRaises(ValueError):
            point([-1,2])

    def test_gradients(self):
        rng=random.Random(20261230)
        for _ in range(160):
            X=[[rng.randrange(-12,13) for _ in range(5)] for _ in range(7)]
            y=[rng.randrange(-5,6) for _ in X]
            W=[rng.randint(1,10) for _ in range(5)]
            Z=geometry(X,y,32,[1,2,-1,-2,3],16,W)
            weights=[F(w,sum(W)) for w in W]
            r=[(sum(w*t for w,t in zip(weights,x))-v)/32 for x,v in zip(X,y)]
            self.assertEqual(Z.loss(),sum(t*t for t in r)/7)
            for j in range(5):
                self.assertEqual(F(Z.G[j],Z.D),2*sum(t*x[j] for t,x in zip(r,X))/(32*7))
            self.assertLessEqual(Z.lower(),Z.loss())

    def test_binary_inputs(self):
        sample=[1.e-20,-.018,50.,.000016]
        numerators,d=integers(sample)
        self.assertEqual([F(v,d) for v in numerators],list(map(F,sample)))

    def test_blinding(self):
        with tempfile.TemporaryDirectory(prefix="blind-") as tmp:
            p=Path(tmp)/"example.csv"
            p.write_text(",".join(FIELDS+["price"])+"\n",encoding="ascii")
            with self.assertRaisesRegex(ValueError,"unblinded"):
                list(cases(p))
            p.write_text(",".join(FIELDS)+"\n",encoding="ascii")
            with self.assertRaisesRegex(ValueError,"empty"):
                list(cases(p))


if __name__=="__main__":
    unittest.main()

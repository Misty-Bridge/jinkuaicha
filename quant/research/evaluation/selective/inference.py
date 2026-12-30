"""All inferential routines operate on date-level series. Gaps stay in the calendar."""
import math
import numpy as np
from scipy.stats import norm


class BlockSampler:
    def __init__(self, n, repeats=4999, seed=20261230):
        self.n = n
        self.rep = repeats
        self.seed = seed
        self._cache = {}

    def frequencies(self, block):
        if block not in self._cache:
            base = np.random.default_rng(self.seed)
            L = (self.n+block-1)//block
            bins = np.empty((self.rep,self.n), dtype=np.float64)
            for i in range(0,self.rep,128):
                size = min(128, self.rep-i)
                indices = base.integers(0,self.n-block+1,(size,L))
                indices = (indices[:,:,None]+np.arange(block)).reshape(size,-1)[:,:self.n]
                indices += self.n*np.arange(size)[:,None]
                bins[i:i+size] = np.bincount(indices.ravel(),minlength=size*self.n).reshape(size,self.n)
            assert np.all(bins.sum(axis=1)==self.n)
            self._cache[block]=bins
        return self._cache[block]

    @staticmethod
    def hac(x, lag=19):
        x=np.asarray(x,dtype=float)
        seen=np.isfinite(x)
        n=int(seen.sum())
        result={'calendar':len(x),'n':n,'gaps':len(x)-n,'exploratory':n<250,'effect':None}
        if not n:return result
        mu=float(x[seen].mean())
        result['effect']=mu
        if n<2:return result
        # Influence of a ratio estimator: gaps have zero centred contribution.
        z=np.where(seen,x-mu,0.)
        var=z@z+2*sum((1-j/(lag+1))*(z[j:]@z[:-j]) for j in range(1,min(len(x),lag+1)))
        se=math.sqrt(max(0.,var))/n
        result.update(hac_se=se, mde80=(norm.ppf(.975)+norm.ppf(.8))*se,
                      hac_p=float(2*norm.sf(abs(mu)/se)) if se>0 else 1.,
                      hac_ci=[mu-1.959963984540054*se,mu+1.959963984540054*se])
        return result

    def evaluate(self, x, periods=(20,5,10,40)):
        x=np.asarray(x,dtype=float)
        assert len(x)==self.n
        result=self.hac(x)
        seen=np.isfinite(x)
        if seen.sum()<=1:return result
        values=np.column_stack([np.where(seen,x,0.),seen.astype(float)])
        for b in periods:
            if self.n<2*b:continue
            sums=self.frequencies(b)@values
            good=sums[:,1]>0
            replicates=sums[good,0]/sums[good,1]
            result['block_'+str(b)]={'ci':np.quantile(replicates,[.025,.975]).tolist() if len(replicates) else None,
                     'valid':int(good.sum()),'empty':int((~good).sum())}
        return result


def holm(tests):
    """Preserve unavailable tests in family size. Report adjusted two-sided HAC p."""
    names=sorted(tests,key=lambda k:(tests[k].get('hac_p',1.),k))
    last=0.
    for i,k in enumerate(names):
        u=tests[k].get('hac_p',1.)
        last=max(last,min(1.,u*(len(names)-i)))
        tests[k]['holm']=last
        tests[k]['family_n']=len(names)
    return tests


def sequential(clock):
    """Independent six-lane normal mixture. Five-day deadlines belong to the previous lane."""
    variances=np.zeros(6)
    terms=np.zeros(2)
    days=0
    dsum=0.
    output=[]
    lane_until=np.zeros(6,dtype=np.int64)
    previous=None
    for r in clock.itertuples(index=False):
        if previous is not None:assert r.seq==previous+1
        previous=r.seq
        assert r.k0==r.k1 and r.out_count==r.in_count and 0<=r.out_count<=r.k0
        assert r.out_errors+r.out_missing<=r.out_count and r.in_errors+r.in_missing<=r.in_count
        lane=r.seq%6
        assert lane_until[lane] < int(r.date)*1000000+150500
        lane_until[lane]=r.cutoff
        if r.settled and r.k0:
            d=r.out_count/r.k0
            variances[lane]+=d*d
            dsum+=d
            terms[0]+=(r.out_errors-r.in_errors-r.in_missing)/r.k0
            terms[1]+=(r.out_errors-r.in_errors+r.out_missing)/r.k0
            days+=1
        width=np.where(variances>0,np.sqrt((1+variances)*np.log((1+variances)/(.05/12)**2)),0.).sum()
        result=(r.date,r.seq,days)
        if days:
            result+=tuple(100*x/days for x in (terms[0],terms[1],max(-dsum,terms[0]-width),
                 min(dsum,terms[1]+width),dsum,width))
        else:result+=(None,)*6
        output.append(result)
    return output

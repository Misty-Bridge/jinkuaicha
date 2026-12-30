"""Date-paired H1 and pre-specified V3 diagnostics. Private local evidence only."""
import json
import math
from pathlib import Path
import sys
import numpy as np
import pandas as pd
from scipy.stats import norm

from inference import BlockSampler, holm, sequential
from unseal import verify

COVERAGE=[10,25,50,65,80,90,100]
SCORES=['s0','s1','margin','residual','scaled','random','volatility','condition','boot','dispersion','inner','permuted','hull']
COSTS=[0,.01,.05,.1,.2,.5]
SCOPE=['local','all','cross','other']
INDEX=['date','code']


def clean(obj):
    if isinstance(obj,dict):return {str(k):clean(v) for k,v in obj.items()}
    if isinstance(obj,(list,tuple)):return [clean(v) for v in obj]
    if isinstance(obj,np.generic):return clean(obj.item())
    if isinstance(obj,float) and not math.isfinite(obj):return None
    return obj


def dump(file,data):
    with Path(file).open('x',encoding='utf8') as f:
        json.dump(clean(data),f,indent=2,sort_keys=True,ensure_ascii=False,allow_nan=False)
        f.write('\n')


def frame(path,**kwargs):
    return pd.read_csv(path,dtype={'code':str},float_precision='round_trip',**kwargs)


def estimates(root):
    if (root/'estimates.csv').exists():return [root/'estimates.csv']
    return sorted(root.glob('part-*/estimates.csv'))


def merged(root,first=20210101):
    verify(root/'forecast.sha')
    verify(root/'decision.sha')
    verify(root/'settle.sha')
    est=pd.concat([frame(path).loc[lambda part: part.date >= first] for path in estimates(root)],ignore_index=True)
    choices=frame(root/'decisions/choices.csv')
    outcomes=frame(root/'metrics/truth.csv')
    assert not est.duplicated(INDEX).any() and est.code.nunique()==200
    z=est.merge(choices,on=INDEX+['board'],how='inner',validate='one_to_one')
    a=z.merge(outcomes,on=INDEX,how='inner',validate='one_to_one')
    assert len(est)==len(choices)==len(outcomes)==len(a)==a.date.nunique()*200
    assert (a.release<a.date*1000000+150500).all()
    assert (a.q_last_visible<=a.date*1000000+150500).all()
    assert ((a.q_n>=60)==a.q.notna()).all()
    assert a.q_n.between(0,126).all() and a.r_n.between(0,126).all()
    assert ((a.r_n>=60)==a['median'].notna()).all()
    allowed=a.cls.gt(0)&a.lo.gt(0)&a.hi.ge(a.lo)&a.q.notna()&a['median'].notna()
    assert a.navready.eq(allowed).all()
    assert a.navanswer.eq(allowed&a.r.lt(a.qh)&a.r.le(a['median'])).all()
    good=a.status.eq('eligible')
    assert a.answer.eq(good&a.s1.gt(0)&a.sign.ne(0)).all()
    assert a.positive.eq(good&a.s0.gt(0)&a.sign.ne(0)).all()
    assert (a.answer<=a.positive).all()
    assert a.loss.ge(0).eq(good&a.flag.eq('ok')).all()
    assert (a.loc[good,'s0']>=a.loc[good,'s1']).all()
    assert np.allclose(a.loc[good,'s0']-a.loc[good,'s1'],a.loc[good,'b'],atol=1e-9,rtol=0.)
    a['eligible']=good
    a['known']=a.loss.ge(0)
    a['wrong']=a.loss.eq(1)
    a['unknown']=~a.known
    a['correct']=a.loss.eq(0)
    a['nav_error']=a.log_error.abs()
    return a.sort_values(INDEX).reset_index(drop=True)


def units(rows,scope):
    if scope=='all':return rows.copy()
    return rows[rows.stratum==scope].copy()


def quant(x):
    return float(np.mean(x)) if len(x) else np.nan


def summarize_ratio(num,den):
    return float(np.nanmean(num[den>0]/den[den>0])) if np.any(den>0) else np.nan


class Pool:
    def __init__(self,u,sampler,scope):
        self.u=u
        self.days,ix=np.unique(u.date,return_inverse=True)
        self.ix=ix
        assert len(self.days)==sampler.n
        self.all=np.ones(len(u),bool)
        self.good=u.eligible.to_numpy(bool)
        self.known=u.known.to_numpy(bool)
        self.err=u.wrong.to_numpy(bool)
        self.sampler=sampler
        self.scope=scope
        self.total=self.count(self.all)
        self.candidates=self.count(self.good)
        self.nb=np.array(u.n)
        self.quotas=np.array(u.k)
        self.dates=len(self.days)

    def count(self,ind):
        return np.bincount(self.ix,weights=np.asarray(ind,float),minlength=len(self.days))

    def counts(self,mask):
        a=np.asarray(mask,bool)
        assert not (a&~self.good).any()
        return self.count(a), self.count(a&self.known), self.count(a&self.err)

    def rate(self,policy,mask,coverage=None,eligible=None):
        a=np.asarray(mask,bool)
        eligible=self.good if eligible is None else np.asarray(eligible,bool)
        assert not (a&~eligible).any()
        n,valid,errors=self.counts(a)
        technical=self.count(eligible)
        return dict(scope=self.scope,policy=policy,coverage_pct=coverage,
                    total=len(a),eligible=int(eligible.sum()),answered=int(n.sum()),
                    correct=int((valid-errors).sum()),wrong=int(errors.sum()),
                    missing=int((n-valid).sum()),abstained=int(eligible.sum()-n.sum()),
                    unavailable=int(len(a)-eligible.sum()),zero_days=int((n==0).sum()),
                    scored_days=int((valid>0).sum()),full_coverage=float(a.mean()),
                    answer_fraction=n.sum()/technical.sum() if technical.sum() else np.nan,
                    answered_per_day=float(n.mean()),
                    daily_error=summarize_ratio(errors,valid),
                    daily_lower=summarize_ratio(errors,n),
                    daily_upper=summarize_ratio(errors+n-valid,n),
                    pooled_error=errors.sum()/valid.sum() if valid.sum() else np.nan,
                    errors_per_hundred=100*errors.sum()/len(a),
                    unscored_per_hundred=100*(n-valid).sum()/len(a),
                    truth_tie=int((a&self.known&(self.u.sign_true.to_numpy()==0)).sum()),
                    pred_tie=int((a&(self.u.sign.to_numpy()==0)).sum()))

    def pair(self,a,b):
        a,b=np.asarray(a,bool),np.asarray(b,bool)
        k,valid0,e0=self.counts(a)
        k1,valid1,e1=self.counts(b)
        if not np.array_equal(k1,k):raise ValueError('quotas differ')
        out,vo,eo=self.counts(a&~b)
        ins,vi,ei=self.counts(b&~a)
        assert np.array_equal(out,ins) and np.array_equal(eo-ei,e0-e1)
        shared=self.count(a&b)
        assert np.array_equal(shared+out,k)
        with np.errstate(divide='ignore',invalid='ignore'):
            known=100*(e0-e1)/k
            lower=known-100*(ins-vi)/k
            upper=known+100*(out-vo)/k
            scored=100*(e0/valid0-e1/valid1)
            complete=np.where((valid0==k)&(valid1==k),known,np.nan)
            identified=np.where((vo==out)&(vi==ins),known,np.nan)
        assert np.all(np.isnan(lower)|(lower<=upper))
        return pd.DataFrame(dict(date=self.days,eligible=self.candidates,k=k,shared=shared,out_count=out,in_count=ins,
              out_wrong=eo,in_wrong=ei,out_missing=out-vo,in_missing=ins-vi,err0=e0,err1=e1,
              scored0=valid0,scored1=valid1,common_missing=k-valid0-(out-vo),
              known_pp=known,lower_pp=lower,upper_pp=upper,scored_pp=scored,complete_pp=complete,
              identified_pp=identified))

    def compare(self,d,full=False):
        result={}
        for k in ['scored','complete','identified','known','lower','upper']:
            x=d[k+'_pp'].to_numpy()
            result[k]=self.sampler.evaluate(x) if full else self.sampler.hac(x)
        result['answered_per_method']=int(d.k.sum())
        result['exchanged_per_method']=int(d.out_count.sum())
        result['exchange_rate']=d.out_count.sum()/d.k.sum() if d.k.sum() else np.nan
        result['exchange_days']=int((d.out_count>0).sum())
        result['missing0']=int((d.k-d.scored0).sum())
        result['missing1']=int((d.k-d.scored1).sum())
        result['common_missing']=int(d.common_missing.sum())
        result['out_wrong']=int(d.out_wrong.sum())
        result['in_wrong']=int(d.in_wrong.sum())
        result['out_missing']=int(d.out_missing.sum())
        result['in_missing']=int(d.in_missing.sum())
        return result

    def select(self,name,k):
        x=self.u['rank_'+name].to_numpy()
        return (x>0)&(x<=k)

    def static(self,name,pct):
        k=np.where(self.nb>=5,self.nb*pct//100,0)
        return self.select(name,k)

    def costs(self,name,mask):
        rows=[]
        n,observed,error=self.counts(mask)
        abstain=self.candidates-n
        for c in COSTS:
            cost=error+c*abstain
            rows.append(dict(scope=self.scope,policy=name,cost=c,
                             observed_loss_per_eligible=summarize_ratio(cost,observed+abstain),
                             lower=summarize_ratio(cost,self.candidates),
                             upper=summarize_ratio(cost+n-observed,self.candidates)))
        return rows

    def net(self,policy,mask):
        answer=np.asarray(mask,bool)
        assert not (answer&~self.u.navready.to_numpy(bool)).any()
        valid=answer&self.u.nav_error.notna().to_numpy()
        obs=self.u.nav_error.fillna(0).to_numpy()
        days=self.count(valid);sums=self.count(valid*obs)
        score=self.u.interval_score.to_numpy()
        covered=self.u.covered.to_numpy()
        with np.errstate(divide='ignore',invalid='ignore'):
            daily=sums/days
        return dict(scope=self.scope,policy=policy,full=len(answer),ready=int(self.u.navready.sum()),answers=int(answer.sum()),
                    scored=int(valid.sum()),missing=int((answer&~valid).sum()),empty_days=int((self.count(answer)==0).sum()),
                    active_refusal=int(self.u.navready.sum()-answer.sum()),never_answer=int((self.u.assign(yes=answer).groupby('code').yes.sum()==0).sum()),
                    daily_mae=summarize_ratio(sums,days),pool_mae=quant(obs[valid]),
                    median=float(np.median(obs[valid])) if valid.any() else np.nan,
                    p95=float(np.quantile(obs[valid],.95)) if valid.any() else np.nan,
                    interval_score=quant(score[valid]),interval_coverage=quant(covered[valid])), daily

def groups(root,rows,scope='all'):
    rank=frame(root/'decisions/ranks.csv')
    rank=rank[rank.scope==scope]
    u=units(rows,scope).merge(rank,on=['date','board','code'],validate='one_to_one')
    assert len(u)==len(units(rows,scope))
    u.sort_values(INDEX,inplace=True);u.reset_index(drop=True,inplace=True)
    by=u.groupby(['date','board'],sort=False)
    assert by.eligible.transform('sum').eq(u.n).all()
    assert by.base.transform('sum').eq(u.k).all() and by['bound'].transform('sum').eq(u.k).all()
    assert by.answer.transform('sum').eq(u.variable_n).all() and by.navanswer.transform('sum').eq(u.give_net).all()
    for name in ('s0','s1'):
        expected=u.loc[u.eligible].groupby(['date','board'])[name].rank(ascending=False,method='first')
        assert np.array_equal(expected,u.loc[u.eligible,'rank_'+name])
    return u


def over_time(df,output):
    date=pd.to_datetime(df.date.astype(str))
    source=df.set_index(date)
    tests={}
    for col in ('scored_pp','complete_pp','lower_pp','upper_pp'):
        y=source[col]
        tests[col]=dict(years={k:BlockSampler.hac(s) for k,s in y.groupby(date.dt.year.to_numpy())},
                        omit_year={k:BlockSampler.hac(y.loc[y.index.year!=k]) for k in sorted(set(y.index.year))},
                        weekly=BlockSampler.hac(y.resample('W-FRI').mean(),3))
    dump(output/'temporal.json',tests)


def secondary_comparison(pool,base,rival,name,tests):
    daily=pool.pair(base,rival)
    z=BlockSampler.hac(daily.scored_pp)
    z.update(known_pp=daily.known_pp.mean(),lower_pp=daily.lower_pp.mean(),upper_pp=daily.upper_pp.mean(),
            full_days=int(daily.complete_pp.notna().sum()),n_exchange=int(daily.in_count.sum()))
    tests[name]=z


def summary(root,out,full=True):
    out.mkdir()
    a=merged(root)
    assert a.date.min()==20210104 and a.date.max()==20231229 and a.date.nunique()==727
    ranks=frame(root/'decisions/ranks.csv')
    assert not ranks.scope.eq('verified').any()
    # The A population is empty; never infer it from a looser scope.
    sampler=BlockSampler(a.date.nunique())
    curves=[];costs=[];rights=[];net_metrics=[];paired=[];slices={};nettests={};comparisons={}
    for scope in SCOPE:
        comps=ranks[ranks.scope.eq(scope)]
        u=units(a,scope).merge(comps,on=INDEX+['board'],validate='one_to_one')
        assert len(u)==len(units(a,scope))
        u=u.sort_values(INDEX).reset_index(drop=True)
        g=u.groupby(['date','board'],sort=False)
        assert g.eligible.transform('sum').eq(u.n).all()
        assert g.base.transform('sum').eq(u.k).all() and g['bound'].transform('sum').eq(u.k).all()
        assert g.answer.transform('sum').eq(u.variable_n).all()
        assert g.navanswer.transform('sum').eq(u.give_net).all()
        assert g.navready.transform('sum').eq(u.n_net).all()
        for key in ('s0','s1'):
            selected=u.loc[u.eligible]
            rank=selected.groupby(['date','board'])[key].rank(ascending=False,method='first')
            assert np.array_equal(rank,selected['rank_'+key])
        pool=Pool(u,sampler,scope)
        A=pool.static('s0',80);B=pool.static('s1',80)
        assert np.array_equal(A,u.base) and np.array_equal(B,u['bound'])
        daily=pool.pair(A,B)
        daily.to_csv(out/(scope+'_days.csv'),index=False)
        paired.append((scope,pool.compare(daily,scope in ('local','all'))))
        slices[scope]=sampler.hac(daily.scored_pp)
        if scope in ('local','all'):
            name='primary' if scope=='local' else 'all'
            clock=frame(root/('metrics/clock_'+name+'.csv'))
            assert np.array_equal(daily.date,clock.date)
            assert np.array_equal(daily.k,clock.k0)
            for key,other in [('out_count','out_count'),('out_wrong','out_errors'),('in_wrong','in_errors'),
                               ('out_missing','out_missing'),('in_missing','in_missing')]:
                assert np.array_equal(daily[key],clock[other])
            seq=sequential(clock)
            pd.DataFrame(seq,columns='date idx days lower_mean_pp upper_mean_pp lower_pp upper_pp mean_exchange_pp radius_pp'.split()).to_csv(out/(scope+'_cs.csv'),index=False)
            if scope=='local':over_time(daily,out)
            # Per-board effects retain the date even if no board slots were available.
            for b in ('ETF','LOF'):
                mask=u.board.eq(b).to_numpy()
                sub=pool.pair(A&mask,B&mask)
                slices[scope+'_'+b]=sampler.hac(sub.scored_pp)
                sub.to_csv(out/(scope+'_'+b+'_days.csv'),index=False)
        valid_names=[]
        reference=pool.static('s1',100)
        for key in SCORES:
            complete=not (u.eligible&u['rank_'+key].eq(0)).any()
            if not complete:
                rights.append(dict(scope=scope,name=key,missing=int((u.eligible&u['rank_'+key].eq(0)).sum())))
                if scope=='local' and key!='s1':comparisons[key]={'n':0,'reason':'incomplete candidates'}
                continue
            valid_names.append(key)
            assert np.array_equal(pool.static(key,100),reference)
            if scope=='local' and key!='s1':
                secondary_comparison(pool,pool.static(key,80),B,key,comparisons)
            for pct in COVERAGE:
                selected=pool.static(key,pct)
                available=pool.good&(pool.nb>=5)
                point=pool.rate(key,selected,pct,available)
                if key in ('s0','s1') and scope in ('local','all'):
                    n,obs,err=pool.counts(selected)
                    with np.errstate(invalid='ignore',divide='ignore'):
                        risk=np.divide(err,obs)
                    conf=sampler.evaluate(risk,(20,)).get('block_20',{}).get('ci')
                    if conf is not None:point['lo'],point['hi']=conf
                curves.append(point)
        actual={'all_eligible':pool.good,'positive0':u.positive.to_numpy(bool),
            'positive1':u.answer.to_numpy(bool),'matched0':pool.select('s0',u.variable_n.to_numpy())}
        for key,v in actual.items():
            curves.append(pool.rate(key,v))
            costs+=pool.costs(key,v)
        matched=pool.pair(actual['matched0'],actual['positive1'])
        matched.to_csv(out/(scope+'_matched.csv'),index=False)
        if scope=='local':
            comparisons['matched_rule']=sampler.hac(matched.scored_pp)
            for label,mask in [('strict_previous',u.lag.eq(1)),('older',u.lag.gt(1))]:
                # For strata of the accepted set, rake contributions back to the original common denominator.
                val=np.where(mask,(A.astype(int)-B.astype(int))*pool.err,0)
                with np.errstate(divide='ignore',invalid='ignore'):
                    difference=100*pool.count(val)/daily.k.to_numpy()
                slices[label+'_known_contribution']=sampler.hac(difference)
        net_full=u.navready.to_numpy(bool)
        methods={'unselected':net_full,'active':u.navanswer.to_numpy(bool)}
        for key in ('net_q','net_avg','net_vol','net_r'):
            methods[key]=pool.select(key,u.give_net.to_numpy())
        netseries={}
        for key,mask in methods.items():
            result,series=pool.net(key,mask)
            netseries[key]=series
            net_metrics.append(result)
            if key not in ('unselected','active'):
                assert np.array_equal(pool.count(mask),pool.count(methods['active']))
                if scope=='local':nettests[key]=sampler.hac(series-netseries['active'])
        if scope=='local':
            ok=u.nav_error.notna().to_numpy()&methods['active']
            contribution=(u.anchor_error.abs()-u.nav_error).fillna(0).to_numpy()*ok
            with np.errstate(invalid='ignore',divide='ignore'):
                nettests['same_anchor']=sampler.hac(pool.count(contribution)/pool.count(ok))
        pd.DataFrame({'date':pool.days,**netseries}).to_csv(out/(scope+'_navdaily.csv'),index=False)
        breakdown=u.assign(quote_status=u.quote,point_status=np.where(u.reason!='ok',u.reason,u.net),
                          answer_status=np.select([~u.eligible,u.answer.eq(1),u.sign.eq(0),u.s0.le(0)],
                          [u.status,'answer','parity','q_buffer'],default='extra_width'))
        for name in ('quote_status','point_status','answer_status','flag'):
            breakdown.groupby(['board',name],dropna=False).size().rename('n').reset_index().to_csv(
                out/(scope+'_'+name+'.csv'),index=False)
        fund=breakdown.groupby(['code','board','stratum']).agg(days=('date','size'),eligible=('eligible','sum'),
            answers=('answer','sum'),gave=('navanswer','sum'),calibrated=('q','count'),flags=('unknown','sum'))
        fund.to_csv(out/(scope+'_funds.csv'))
    pd.DataFrame(curves).to_csv(out/'curve.csv',index=False)
    pd.DataFrame(costs).to_csv(out/'cost.csv',index=False)
    pd.DataFrame(net_metrics).to_csv(out/'net.csv',index=False)
    pd.DataFrame(rights,columns=['scope','name','missing']).to_csv(out/'incomplete.csv',index=False)
    dump(out/'effects.json',dict(paired))
    dump(out/'holm.json',dict(direction=holm(comparisons),valuation=holm(nettests),strata=holm(slices)))
    assert not (a.base_ready.eq(0)&a.eligible).any()
    ok=a.reason.eq('ok')
    quality=dict(full=len(a),eligible=int(a.eligible.sum()),base_only=int((a.base_ready.eq(1)&~a.eligible).sum()),
                 strict_synchrony=0, bounds=int(ok.sum()),equal_hull=int((ok&a.lo.eq(a.hull_lo)&a.hi.eq(a.hull_hi)).sum()),
                 tie_predictions=int((a.eligible&a.sign.eq(0)).sum()),ties=int((a.known&a.sign_true.eq(0)).sum()),
                 cross_product={str(i):int(k) for i,k in a.groupby(['navanswer','answer']).size().items()})
    dump(out/'quality.json',quality)
    print(root,'audited',len(a),'rows')


if __name__=='__main__':
    summary(Path(sys.argv[1]),Path(sys.argv[2]))

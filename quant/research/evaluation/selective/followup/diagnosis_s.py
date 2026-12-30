"""V3-S: a single threshold, explicit counterfactual quotas, no parameter selection."""
from decimal import Decimal
from pathlib import Path
import json
import sys

import numpy as np
import pandas as pd
from sklearn.metrics import roc_auc_score
from inference import BlockSampler, holm
from primary import Pool, frame, INDEX, dump, COVERAGE, clean
from prepare import read
from unseal import verify


def dataset(root,old):
    first=20210101 if old else 20240101
    verify(root/('forecast.sha' if old else 'model.sha'))
    verify(root/('decision.sha' if old else 'choice.sha'))
    verify(root/'settle.sha')
    if old:
        verify(Path('scale-choice.sha'))
        extras=sorted(Path('scale/rank').glob('part-*.csv'))
    else:
        extras=sorted((root/'decisions').glob('risk-*.csv'))
    more=pd.concat([frame(f) for f in extras],ignore_index=True).rename(columns={'status':'cut_state'})
    e=pd.concat([frame(f).loc[lambda x:x.date>=first] for f in sorted(root.glob('part-*/estimates.csv'))],ignore_index=True)
    c=frame(root/'decisions/choices.csv')
    t=frame(root/'metrics/truth.csv')
    r=frame(root/'decisions/ranks.csv')
    z=None if old else frame(root/'decisions/z.csv')
    u=e.merge(c,on=INDEX+['board'],validate='one_to_one').merge(t,on=INDEX,validate='one_to_one')
    u=u.merge(more,on=INDEX,how='left',validate='one_to_one')
    assert not u.duplicated(INDEX).any() and len(e)==len(t)==len(c)==len(u)
    assert len(u)==200*(727 if old else 242)
    u['eligible']=u.status.eq('eligible')
    u['known']=u.loss.ge(0);u['wrong']=u.loss.eq(1);u['correct']=u.loss.eq(0)
    u['scaled']=u.m/np.maximum(u.q,1)
    u['negq']=-u.q
    u['inner']=u.s0-u.inner_width
    u['minus_tail']=-u['tail']
    u['accept']=u.eligible&u.scaled.gt(2.)
    u['true_gap']=u.classification_bp.abs()
    u['band']=pd.cut(u.scaled,[-np.inf,1,2,3,5,np.inf],labels=['0-1','1-2','2-3','3-5','5+']).astype(str)
    good=u.eligible
    assert good.sum()==len(more)
    assert u.loc[good,'cut_state'].eq('ok').all()
    assert u.loc[good,'tail_n'].eq(u.loc[good,'q_n']).all()
    assert u.loc[good,['s0','s1','m','q','adaptive','joint','inner','tail','scaled']].notna().all().all()
    assert (u.loc[good,'q_last_visible']<=u.loc[good,'date']*1000000+150500).all()
    assert (u.loc[good,'base_known']<=u.loc[good,'date']*1000000+150500).all()
    assert (u.loc[good,'release']<u.loc[good,'date']*1000000+150500).all()
    base=Path('previous') if old else Path('.')
    meta=frame(base/'evidence/scope.csv')
    assert len(meta)==200 and meta.verified.sum()==0
    u=u.merge(meta[['code','board','rank']],on=['code','board'],how='left',validate='many_to_one')
    u['size_quarter']=((u['rank']-1)//25+1)
    # Exact decimal evaluation against the already-disclosed prior NAV at the same decision.
    nav={(r['code'],int(r['date'].replace('-',''))):Decimal(r['nav']) for r in read(base/'training/nav.csv')}
    price={(r['code'],int(r['date'])):Decimal(r['price']) for r in read(base/'trading/quotes.csv') if r['price']}
    def nominal(c,d,b):
        p=price[c,d];v=nav[c,b]
        return int(p>v)-int(p<v)
    u.loc[good,'nominal_sign']=[nominal(c,d,b) for c,d,b in u.loc[good,['code','date','base_date']].itertuples(index=False,name=None)]
    u.loc[good,'thousandth_grid']=[int((price[c,d]*1000)%1==0) for c,d in u.loc[good,['code','date']].itertuples(index=False,name=None)]
    u['nominal_wrong']=u.known & (u.nominal_sign.ne(u.sign_true)|u.nominal_sign.eq(0)|u.sign_true.eq(0))
    return u.sort_values(INDEX).reset_index(drop=True),r,z


def by_score(x,key,limit):
    groups=[x.date,x.board]
    ranks=x[key].where(x.eligible).groupby(groups,sort=False).rank(ascending=False,method='first')
    return ranks.le(limit).to_numpy()


def scoredays(pool,mask):
    k,valid,e=pool.counts(mask)
    with np.errstate(invalid='ignore',divide='ignore'):
        y=100*e/valid
    return y


def indicator(pool,policy,mask):
    ans=pool.rate(policy,mask)
    denom=ans['answered']-ans['missing']
    ans['pooled_accuracy']=ans['correct']/denom if denom else None
    ans['active_funds']=int(pool.u.loc[mask,'code'].nunique())
    ans['never_funds']=int(pool.u.code.nunique()-ans['active_funds'])
    valid=pool.u.loc[mask&pool.known]
    ans['mae_bp']=valid.log_error.abs().mean()
    ans['actual_gap_median_bp']=valid.true_gap.median()
    ans['estimated_gap_median_bp']=valid.m.median()
    ans['anchor_wrong']=int(valid.nominal_wrong.sum())
    ans['pct_thousandth_grid']=100*valid.thousandth_grid.mean()
    if valid.shape[0]:
        e=valid.groupby('date').nominal_wrong.mean()
        ans['daily_anchor_error']=e.mean()
    return ans


def quota(u):
    n=u.eligible.groupby([u.date,u.board],sort=False).transform('sum')
    k=u.accept.groupby([u.date,u.board],sort=False).transform('sum').where(n>=5,0)
    trial=(u.accept & n.ge(5)).to_numpy()
    control=by_score(u,'s0',k)
    return n.to_numpy(),k.to_numpy(),trial,control


def macro(u,policies):
    reports=[];rollup=[]
    for name,mask in policies.items():
        f=u.assign(answer=mask,verified=mask&u.known,error=mask&u.wrong,right=mask&u.correct,
                   anchor=mask&u.nominal_wrong,bps=u.log_error.abs().where(mask&u.known))
        table=f.groupby(['code','board','stratum','size_quarter']).agg(
            allocated=('date','size'),technical=('eligible','sum'),answers=('answer','sum'),
            verified=('verified','sum'),wrong=('error','sum'),correct=('right','sum'),
            anchor_wrong=('anchor','sum'),MAE=('bps','mean')).reset_index()
        table['rule']=name
        table['accuracy']=table.correct/table.verified
        table['coverage']=table.answers/table.allocated
        table['conditional']=table.answers/table.technical
        table['missing']=table.answers-table.verified
        table['abstain']=table.technical-table.answers
        reports.append(table)
        for criteria,source in [('all',table),('answered_at_least_20',table[table.answers>=20]),
                                ('verified_at_least_20',table[table.verified>=20])]:
            counts=source.answers.sort_values(ascending=False)
            rollup.append(dict(rule=name,set=criteria,funds=len(source),nonzero=int(source.answers.gt(0).sum()),
                never=int(source.answers.eq(0).sum()),verified_funds=int(source.verified.gt(0).sum()),
                answers=int(counts.sum()),top10=int(counts.head(10).sum()),bottom10=int(counts.tail(10).sum()),
                active_fund_accuracy=source.accuracy.mean(),median_fund_accuracy=source.accuracy.median(),
                p10=source.accuracy.quantile(.1),p90=source.accuracy.quantile(.9),mean_coverage=source.coverage.mean()))
    return pd.concat(reports),pd.DataFrame(rollup)


def composition(u,baseline,trial):
    # Exact symmetric decomposition on common scored days. On one-sided funds,
    # define the missing conditional mean equal to the observed mean. The entire
    # contribution of such a fund is then in composition, never within-fund.
    masks=[pd.Series(m,index=u.index)&u.known for m in (baseline,trial)]
    daycounts=[m.groupby(u.date).transform('sum') for m in masks]
    valid=daycounts[0].gt(0)&daycounts[1].gt(0)
    d=int(u.loc[valid,'date'].nunique())
    q=pd.DataFrame(index=sorted(u.code.unique()))
    for m,k,which in zip(masks,daycounts,['base','z']):
        w=(m/k.replace(0,np.nan)/d).where(valid,0.)
        q['share_'+which]=w.groupby(u.code).sum()
        q['errors_'+which]=(w*u.wrong).groupby(u.code).sum()
        q['rate_'+which]=q['errors_'+which]/q['share_'+which]
    q['within_share']=(q.share_base+q.share_z)/2
    q['shared_fund']=q.share_base.gt(0)&q.share_z.gt(0)
    q['within_pp']=100*q.within_share*(q.rate_base-q.rate_z).fillna(0.)
    q['mix_pp']=100*(q.share_base-q.share_z)*q[['rate_base','rate_z']].mean(axis=1).fillna(0.)
    assert np.isclose(q.within_pp.sum()+q.mix_pp.sum(),100*(q.errors_base-q.errors_z).sum(),atol=1e-10)
    result=dict(common_days=d,within_pp=q.within_pp.sum(),mix_pp=q.mix_pp.sum(),
                shared_funds=int(q.shared_fund.sum()),funds=len(q),
                base_only=int((q.share_base.gt(0)&q.share_z.eq(0)).sum()),
                z_only=int((q.share_base.eq(0)&q.share_z.gt(0)).sum()))
    q.index.name='code'
    return result,q


def pair_within(u,b,z):
    out=[]
    for cut in [100,10000]:
        key=['code','period','j']
        def items(a):
            t=u.loc[a,['date','code','loss']].sort_values(['code','date']).copy()
            t['period']=t.date//cut
            t['j']=t.groupby(['code','period']).cumcount()
            return t
        base=items(b&~z);specific=items(z&~b)
        same=base.merge(specific,on=key,suffixes=('_base','_z'),validate='one_to_one')
        valid=same.loss_base.ge(0)&same.loss_z.ge(0)
        w=same.loss_base.clip(lower=0)-same.loss_z.clip(lower=0)
        out.append(dict(unit='month' if cut==100 else 'year',base_pool=len(base),z_pool=len(specific),
                paired=len(same),funds=same.code.nunique(),both_known=int(valid.sum()),
                common_candidate_pairs=int((b&z).sum()),gain_pp=100*w[valid].mean(),
                lower_pp=100*(w-same.loss_z.lt(0)).mean(),upper_pp=100*(w+same.loss_base.lt(0)).mean(),
                avg_date_gap=(pd.to_datetime(same.date_base.astype(str))-pd.to_datetime(same.date_z.astype(str))).abs().dt.days.mean()))
    return out


def auc(y,x):
    return float(roc_auc_score(y,x)) if len(np.unique(y))>1 else None


def details(u,mask,original_pool):
    output=[];model=[];thresholds=[]
    order=['s0','scaled','s1','m','negq','minus_tail','inner','adaptive','joint']
    for label,g,rows in [
            ('all','all',u),('board','ETF',u[u.board.eq('ETF')]),('board','LOF',u[u.board.eq('LOF')]),
            *(('rank',str(i),d) for i,d in u.groupby('size_quarter')),
            *(('type',str(i),d) for i,d in u.groupby('stratum')),
            *(('margin_bin',str(i),d) for i,d in u.loc[u.eligible].groupby('band'))]:
        sel=rows.index
        local=mask[sel]
        eligible=rows.eligible
        v=rows[local&rows.known.to_numpy()]
        a=rows[eligible&rows.known]
        output.append(dict(group=label,name=g,opportunities=len(rows),qualified=int(eligible.sum()),answers=int(local.sum()),
            scored=len(v),wrong=int(v.wrong.sum()),missing=int(local.sum()-len(v)),risk=v.wrong.mean(),
            correct=int(v.correct.sum()),coverage=float(local.mean()),mae_bp=v.log_error.abs().mean(),
            active_codes=v.code.nunique(),all_codes=rows.code.nunique(),anchor_wrong=int(v.nominal_wrong.sum())))
        if label in ('all','board','type'):
            for method in order:
                model.append(dict(group=label,name=g,method=method,known=len(a),cases=int(a.correct.sum()),
                                  auc=auc(a.correct,a[method])))
            for subset,frame in [('all_eligible',a),('accepted',v)]:
                for metric in ('m','true_gap'):
                    for bound in [0,5,10]:
                        inside=frame[frame[metric]<=bound]
                        thresholds.append(dict(group=label,name=g,set=subset,gap=metric,threshold_bp=bound,n=len(inside),
                            denominator=len(frame),share=len(inside)/len(frame) if len(frame) else None,
                            risk=inside.wrong.mean(),wrong=int(inside.wrong.sum())))
    return output,model,thresholds


def daily_auc(u):
    rows=[]
    keys=['s0','scaled','s1','m','negq','minus_tail','inner','adaptive','joint']
    for b in ['all','ETF','LOF']:
        x=u.loc[u.known & u.eligible & (u.board.eq(b) if b!='all' else True)].copy()
        ranks=x.groupby('date')[keys].rank(method='average')
        yes=x.correct
        n=yes.groupby(x.date).sum()
        m=(~yes).groupby(x.date).sum()
        q=ranks.where(yes,0,axis=0).groupby(x.date).sum()
        auc=q.sub(n*(n+1)/2,axis=0).div((n*m).replace(0,np.nan),axis=0)
        assert ((auc.dropna()>=0)&(auc.dropna()<=1)).all().all()
        for col in keys:
            rows.append(dict(board=b,method=col,n_days=u.date.nunique(),comparable=int(auc[col].count()),
                             mean_day_roc=auc[col].mean(),unavailable=int(u.date.nunique()-auc[col].count())))
    return rows


def get_units(u,ranks,z,scope):
    limits=ranks.loc[ranks.scope.eq(scope)]
    x=u.merge(limits,on=INDEX+['board'],validate='one_to_one').sort_values(INDEX).reset_index(drop=True)
    expected=len(u if scope=='all' else u[u.stratum.eq(scope)])
    assert len(x)==expected
    n,k,trial,base=quota(x)
    assert np.array_equal(x.n,n)
    for metric,ref in [('s0','s0'),('s1','s1'),('scaled','scaled'),('m','margin'),('negq','residual'),('inner','inner')]:
        original=x['rank_'+ref].to_numpy()
        assert np.array_equal(by_score(x,metric,k),(original>0)&(original<=k)),metric
    if z is not None:
        y=x[INDEX+['board']].merge(z[z.scope.eq(scope)],on=INDEX+['board'],validate='one_to_one')
        assert len(y)==len(x)
        assert np.array_equal(y.eligible_n,n)
        assert np.array_equal(y.actual,x.accept)
        assert np.array_equal(y.z_selected,trial) and np.array_equal(y.z_k,k)
        assert np.array_equal(y.s0_matched,base)
        assert np.array_equal(y.z[x.eligible],x.scaled[x.eligible])
    return x


def exposure(u,mask):
    days=sorted(u.date.unique())
    result=[]
    for code,x in u.groupby('code'):
        assert np.array_equal(days,x.date)
        def gap(m):
            # Longest calendar interval without any answer; zero when all answered.
            return int(np.diff(np.r_[-1,np.flatnonzero(m),len(m)]).max()-1)
        a=mask[x.index];ok=x.eligible.to_numpy()
        result.append(dict(code=code,board=x.board.iloc[0],opportunities=len(a),answered=int(a.sum()),
            eligible=int(ok.sum()),never=int(not a.any()),max_no_answer=gap(a),
            max_unavailable=gap(ok),max_refused_given_eligible=gap(a[ok])))
    return result


def remove_frequent(u,scope,sampler):
    freq=u.groupby('code').accept.sum().sort_values(ascending=False,kind='stable')
    drop=freq.head(10)
    small=u[~u.code.isin(drop.index)].copy().reset_index(drop=True)
    n,k,b,a=quota(small)
    small['n']=n;small['k']=k
    pool=Pool(small,sampler,scope)
    days=pool.pair(a,b)
    effect=pool.compare(days,True)
    return dict(dropped=drop.to_dict(),summary=effect,actual=indicator(pool,'Z',small.accept.to_numpy()),
                matched=indicator(pool,'Z_equal',b),control=indicator(pool,'s0_equal',a)),days


def group_pair(u,scope,sampler,base,z,metric):
    pool=Pool(u,sampler,scope)
    days=pool.pair(base,z)
    out=dict(scope=scope,metric=metric,rule='matched',n=len(u),count=int(z.sum()),
        control_wrong=int((u.wrong&base).sum()),z_wrong=int((u.wrong&z).sum()))
    for key in ['scored','complete','known','lower','upper']:
        out[key+'_days']=int(days[key+'_pp'].count())
        out[key+'_pp']=days[key+'_pp'].mean()
    return out


def daily_decisions(u,pool,policies):
    records=[]
    for name,mask in policies.items():
        k,v,e=pool.counts(mask)
        out=pd.DataFrame(dict(date=pool.days,policy=name,cohort=pool.total,eligible=pool.candidates,
                missing_technical=pool.total-pool.candidates,abstain=pool.candidates-k,
                answers=k,scored=v,correct=v-e,wrong=e,missing_label=k-v,anchor_wrong=pool.count(mask&u.nominal_wrong)))
        records.append(out)
    return pd.concat(records,ignore_index=True)


def within_day_gap(u,base,trial):
    # The two alternatives may select different codes within a day and board.
    f=u.assign(control=base,candidate=trial,swapped_out=base&~trial,swapped_in=trial&~base,
        common=base&trial,unknown_control=base&~u.known,unknown_candidate=trial&~u.known,
        wrong_control=base&u.wrong,wrong_candidate=trial&u.wrong)
    g=f.groupby(['date','board'])
    t=g[['eligible','control','candidate','swapped_out','swapped_in','common',
         'unknown_control','unknown_candidate','wrong_control','wrong_candidate']].sum().reset_index()
    assert (t.control==t.candidate).all()
    assert (t.swapped_out==t.swapped_in).all()
    return t


def deadline(pool,base,candidate,calendar):
    from inference import sequential
    seq={d:i for i,d in enumerate(calendar)}
    days=pool.days
    u=pool.u
    cutoffs=np.array([int(calendar[seq[d]+5])*1000000+150500 for d in days])
    check=pool.known&(u.visible.to_numpy()>0)&(u.visible.to_numpy()<=cutoffs[pool.ix])
    x=base&~candidate; y=candidate&~base
    board=pd.DataFrame(dict(date=days,seq=[seq[d] for d in days],cutoff=cutoffs,n=pool.candidates,
            k0=pool.count(base),k1=pool.count(candidate),out_count=pool.count(x),in_count=pool.count(y),
            out_errors=pool.count(x&check&pool.err),in_errors=pool.count(y&check&pool.err),
            out_missing=pool.count(x&~check),in_missing=pool.count(y&~check),settled=(cutoffs//1000000<=max(days))))
    cols=['date','seq','settled_days','identified_lo','identified_hi','mixture_lo','mixture_hi','max_abs','radius']
    return board,pd.DataFrame(sequential(board),columns=cols)


def controls(u,pool,scope,n,k,trial,out):
    # C++ ranked frozen outputs are checked in get_units before any control is scored.
    fixed=[];series={};policies={'Z_unrestricted':u.accept.to_numpy(),'Z':trial}
    scores=['s0','s1','m','negq','minus_tail','inner','adaptive','joint']
    for name in scores:
        base=by_score(u,name,k)
        policies['equal_'+name]=base
        pair=pool.pair(base,trial)
        pair.to_csv(out/('pair_'+name+'.csv'),index=False)
        series[name]=pool.compare(pair,True)
    holm({key:series[key]['scored'] for key in scores})
    policies.update(all=pool.good,s0_live=u.positive.eq(1).to_numpy(),s1_live=u.answer.eq(1).to_numpy())
    for name in ['inner','adaptive','joint']:
        policies[name+'_live']=pool.good&u[name].gt(0).to_numpy()&u.sign.ne(0).to_numpy()
    for boundary in [.05,.1,.2]:
        policies['tail_'+str(boundary)]=pool.good&u['tail'].le(boundary).to_numpy()&u.sign.ne(0).to_numpy()
    for coverage in COVERAGE:
        count=np.where(n>=5,n*coverage//100,0)
        for name in scores+['scaled']:
            a=by_score(u,name,count)
            ref={'s0':'s0','s1':'s1','m':'margin','negq':'residual','inner':'inner','scaled':'scaled'}
            if name in ref:
                assert np.array_equal(a,pool.static(ref[name],coverage))
            rep=pool.rate(name,a,coverage)
            for board in ['ETF','LOF']:
                rep[board+'_n']=int((a&u.board.eq(board)).sum())
            fixed.append(rep)
            if coverage==10 and scope=='local':
                assert rep['LOF_n']==0
    pd.DataFrame(fixed).to_csv(out/'fixed.csv',index=False)
    pd.DataFrame([indicator(pool,name,mask) for name,mask in policies.items()]).to_csv(out/'decisions.csv',index=False)
    daily_decisions(u,pool,policies).to_csv(out/'decision_days.csv',index=False)
    return series,policies


def run(root,old,out):
    f,ranks,z=dataset(root,old)
    calendar=frame(('previous/' if old else '')+'evidence/calendar.csv').date.to_list()
    out.mkdir()
    sampler=BlockSampler(f.date.nunique())
    totals={}
    for scope in ('local','all'):
        sub=out/scope;sub.mkdir()
        u=get_units(f,ranks,z,scope)
        u['nav_error']=u.log_error.abs()
        pool=Pool(u,sampler,scope)
        n,k,trial,base=quota(u)
        series,policies=controls(u,pool,scope,n,k,trial,sub)
        major=series['s0']
        shared=pool.pair(base,trial)
        economic=policies['Z_unrestricted']
        choices={name:policies[name] for name in ['Z_unrestricted','Z','equal_s0','s0_live','s1_live','all']}
        stats,roc,tick=details(u,economic,pool)
        fund,summary=macro(u,choices)
        mix,components=composition(u,base,trial)
        removed,without=remove_frequent(u,scope,sampler)
        cutoff,bounds=deadline(pool,base,trial,calendar)
        if major['scored']['effect'] is not None:
            assert np.isclose(mix['mix_pp']+mix['within_pp'],major['scored']['effect'])
        byboard={}
        for board in ['ETF','LOF']:
            yes=u.board.eq(board).to_numpy()
            byboard[board]=pool.compare(pool.pair(base&yes,trial&yes),True)
        years={int(y):{k:sampler.hac(group[k+'_pp']) for k in ['scored','lower','upper']}
            for y,group in shared.groupby(shared.date//10000)}
        net=[]
        for name,answer in [('all_ready',u.navready.to_numpy(bool)),('display',u.navanswer.to_numpy(bool)),
                ('net_q',pool.select('net_q',u.give_net)),('net_avg',pool.select('net_avg',u.give_net))]:
            net.append(pool.net(name,answer)[0])
        if scope=='local' and old:
            assert [economic.sum(),(u.correct&economic).sum(),(u.wrong&economic).sum(),(~u.known&economic).sum()]==[12582,12379,182,21]
            assert [summary.iloc[0].top10,summary.iloc[0].bottom10]==[5427,23]
        tables=dict(breakdown=pd.DataFrame(stats),roc=pd.DataFrame(roc),day_auc=pd.DataFrame(daily_auc(u)),ticks=pd.DataFrame(tick),
            each=fund,macro=summary,composition=components.reset_index(),within=pd.DataFrame(pair_within(u,base,trial)),
            without_ten=without,calendar=cutoff,delayed=bounds,by_board=within_day_gap(u,base,trial),net=pd.DataFrame(net),
            opportunities=pd.DataFrame(exposure(u,economic)))
        for key in ['quote','status','flag','reason','net']:
            table=u.groupby(['board',key],dropna=False).size().reset_index(name='count')
            table.to_csv(sub/('state_'+key+'.csv'),index=False)
        for name,table in tables.items():table.to_csv(sub/(name+'.csv'),index=False)
        dump(sub/'effects.json',dict(matched=series,decomposition=mix,remove_ten=removed,annual=years,board=byboard))
        totals[scope]=dict(Z=indicator(pool,'Z',economic),s0=indicator(pool,'S0',base),matched=major,
            complete_calendar=len(pool.days),drop_ten=removed['summary']['scored'],composition=mix)
    dump(out/'summary.json',totals)


if __name__=='__main__':
    assert len(sys.argv)==4 and sys.argv[1] in ('old','2024')
    run(Path(sys.argv[2]),sys.argv[1]=='old',Path(sys.argv[3]))

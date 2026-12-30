"Cross-case consistency checks for the artificial demonstration."
import numpy as np
import pandas as pd
from prepare_a import require, sha
from prepare_d import CASES

def reconcile(base,output):
    """A reduced label set may remove outcomes but cannot change any already fixed answers."""
    primary={}
    for case in CASES:
        for name,suffix,keys in [
            ("dir","truth",["verified","true_sign","loss"]),("nav","brier",["observed","forest","global","empirical"])]:
            data=pd.read_csv(base/case/("D-"+name)/(suffix+".csv"),dtype={"code":"string"},float_precision="round_trip")
            if case=="main":
                primary[name]=data
                continue
            ref=primary[name]
            selected=data[keys[0]].eq(1)
            require(ref[["code","date"]].equals(data[["code","date"]]),"changed target keys")
            require(ref.loc[selected,keys].equals(data.loc[selected,keys]),"changed fixed outcomes")
        for scope in ("U","R","seen_in_R"):
            filename=scope+"_policies.csv"
            cols=["tier","policy","roster","eligible","answered","abstain","excluded_small","at_par"]
            m=pd.read_csv(output/"main"/filename,usecols=cols)
            other=pd.read_csv(output/case/filename,usecols=cols)
            require(m.equals(other),"changed eligibility or decisions")
        for block in (20,5,10,40):
            f="starts_"+str(block)+".csv"
            require(sha(output/"main"/f)==sha(output/case/f),"changed resampling indices")
    for name,field,table in [("dir","verified","truth"),("nav","observed","brier")]:
        vals=[pd.read_csv(base/k/("D-"+name)/(table+".csv"),usecols=[field])[field].to_numpy(bool) for k in CASES]
        require(np.array_equal(vals[3],vals[1]&vals[2]) and np.all(~vals[3]|vals[0]),"strict case is not the intersection")
    print("Reconciled all four label masks, bootstrap calendars and common decisions")

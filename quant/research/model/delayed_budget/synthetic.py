"""Construct fully invented panels and run the offline native replay."""
import argparse
import csv
from datetime import date,timedelta
from pathlib import Path
import subprocess
import tempfile
from verify import verify

def write(p,header,rows):
    with p.open("x",encoding="ascii",newline="") as f:
        out=csv.writer(f,lineterminator="\n")
        out.writerow(header.split())
        out.writerows(rows)

def build(folder,rows,policy,gap=1):
    folder.mkdir()
    m=max(2,max(map(len,rows)))
    codes=[f"{i+1:06d}" for i in range(m)]
    write(folder/"roster.csv","code board",[(code,"A" if i%2 else "B") for i,code in enumerate(codes)])
    grid=[]
    for s in rows:
        if grid:grid.extend([""]*(gap-1))
        grid.append(s)
    natural=date(2023,12,27)
    clock=[]
    while len(clock)<len(grid):
        if natural.weekday()<5:
            clock.append(natural.strftime("%Y%m%d"))
        natural+=timedelta(days=1)
    write(folder/"calendar.csv","date",[(s,) for s in clock])
    forecasts,truth=[],[]
    for t,(day,marks) in enumerate(zip(clock,grid,strict=True)):
        for j,c in enumerate(codes):
            if j<len(marks):
                # Ties are deliberate. Input order reverses lexical identifier order.
                score=(m-j//2+3) if policy=="z" else j//2/1000
                forecasts.append((day,c,1,1 if j%2 else -1,score,"valid"))
                truth.append((day,c,marks[j]))
            elif (j+t)%4==0:
                forecasts.append((day,c,0,0,"","missing"))
            elif (j+t)%4==1:
                forecasts.append((day,c,1,0,0 if policy=="z" else 1,"parity"))
            else:
                forecasts.append((day,c,1,1,2 if policy=="z" else .050001,"below"))
    write(folder/"decisions.csv","date code eligible sign score reason",reversed(forecasts))
    write(folder/"labels.csv","date code result",reversed(truth))
    return folder

def run(program,root):
    fixed=["C"]*26
    fixed[0]="CCMMM";fixed[18]="CMM";fixed[19]="MC"
    panels=[("reverse",["C"*19,"C"+"M"*19,"MC","C","C","C"],"z",1),
            ("fixed",fixed,"z",1),("delayed",fixed,"z",5),
            ("delay_reversal",["C","M","","","","C","","","","","C"],"z",1),
            ("missing",["CCMUM","U","", "CU","MCCC","CC","C","UMM","C","CCC"],"mix",1),
            ("ties",["CUM","CCC","M"*10,"","","C","U"],"tail",1),
            ("no_candidates",["","",""],"z",1)]
    for name,rows,policy,gap in panels:
        src=build(root/name,rows,policy,gap)
        out=root/(name+"-run")
        subprocess.run([program,src,out,policy],check=True)
        result=verify(src,out,policy)
        if name=="delay_reversal" and (result["1","1"]!=2 or result["5","1"]!=3):
            raise AssertionError("delay reversal")
        if name in ("fixed","delayed"):
            d=str(gap)
            if result[d,"1"]!=27 or result[d,"5"]!=26:
                raise AssertionError("capacity reversal")
        # Reusing an output directory is a hard error.
        if subprocess.run([program,src,out,policy],capture_output=True).returncode==0:
            raise AssertionError("rewritten results")
    bad=build(root/"invalid",["CM","C"],"z")
    with (bad/"labels.csv").open("a",encoding="ascii") as f:
        f.write("20231227,000001,M\n")
    if subprocess.run([program,bad,root/"bad-output","z"],capture_output=True).returncode==0:
        raise AssertionError("accepted a duplicate label")
    print("PASS synthetic panels, adverse ordering, blank days, tie keys, non-overwrite and invalid labels")

if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("program",type=Path)
    parser.add_argument("--out",type=Path)
    a=parser.parse_args()
    if a.out:
        a.out.mkdir(exist_ok=False)
        run(a.program.resolve(strict=True),a.out)
    else:
        with tempfile.TemporaryDirectory(prefix="delayed-") as d:
            run(a.program.resolve(strict=True),Path(d))

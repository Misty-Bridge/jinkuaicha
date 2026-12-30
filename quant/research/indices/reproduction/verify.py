if not __debug__:
    raise RuntimeError("verification requires assertions")
from pathlib import Path
import numpy as np,pandas as pd,scipy,hashlib,sys
from scipy.sparse.csgraph import connected_components
root=Path(sys.argv[1])
x=pd.read_csv(root/'returns.csv',index_col=0)
l=pd.read_csv(root/'levels.csv',index_col=0)
np.testing.assert_allclose(x,l.pct_change(fill_method=None),equal_nan=True,atol=1e-14)
g=pd.read_csv(root/'catalog.csv',index_col=0).group
s=pd.read_csv(root/'groups.csv',index_col=0)
train=x.loc[:'2026-12-25'].tail(252).dropna(axis=1)
train=train.loc[:,train.std()>0]
assert list(s.index)==list(train.columns)
for family in sorted(set(g[s.index])):
 t=train.loc[:,g[s.index]==family]
 n,labels=connected_components(t.corr().values>=.9,directed=False)
 assert all(s.loc[i,'cluster']==min(t.columns[labels==j]) for i,j in zip(t.columns,labels))
 print(family,len(t.columns),n)
print('verified',x.shape,len(s),s.keep.sum(),np.__version__,scipy.__version__,pd.__version__)
# Never overwrite a signed study snapshot in a verification run.
rows=[]
for p in sorted([*root.glob('*.csv'),*root.parent.joinpath('raw').glob('*')]):
 rows.append(hashlib.sha256(p.read_bytes()).hexdigest()+' '+p.relative_to(root.parent).as_posix())
if (root/'manifest.sha256').read_text().splitlines()!=rows:
 raise ValueError("source manifest mismatch")

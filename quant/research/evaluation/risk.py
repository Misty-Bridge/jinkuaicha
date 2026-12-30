"""Fixed-face directional risk identity with overlapping errors."""
import numpy as np
rng=np.random.default_rng(20261230)
e,u=rng.uniform(-.08,.08,(2,10000))
print('case alpha Eee Eed threshold realized formula max_point_residual')
for case,d,m in [('slow',.4*e+.25*u,2),('jump',.4*e+.25*u+.2,2),('correlated',1.1*e+.1*u,2),('within',u,0)]:
    h=.1
    for lam in (.001,.1,1):
        a=lam*m/(h+lam*m)
        z=(h*e+lam*m*d)/(h+lam*m)
        delta=z*z-e*e
        formula=2*a*(e*d-e*e)+a*a*(d-e)**2
        assert np.max(abs(z))<.5 and np.allclose(delta,formula,rtol=0,atol=1e-15)
        print(case,a,np.mean(e*e),np.mean(e*d),2*np.mean(e*(e-d))/np.mean((d-e)**2),np.mean(delta),np.mean(formula),np.max(abs(delta-formula)))

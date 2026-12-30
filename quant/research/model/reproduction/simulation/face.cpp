#include "common.hpp"
#include <Eigen/Dense>
#include <random>

using Mat=Eigen::MatrixXd;
using Vec=Eigen::VectorXd;
namespace {
constexpr int p=6,n=12;
constexpr double eta=.001;
Mat helmert() {
    Mat U=Mat::Zero(p,p-1);
    for(int j=0;j<p-1;++j){
        double unit=1/std::sqrt((j+1.)*(j+2.));
        for(int i=0;i<=j;++i)U(i,j)=unit;
        U(j+1,j)=-(j+1)*unit;
    }
    return U;
}
// Tiny exhaustive reference for the boundary counterexample. Minimise w'Aw - 2f'w.
Vec enumerate(const Mat&A,const Vec&f){
    double best=INFINITY;
    Vec choice;
    for(int mask=1;mask<(1<<p);++mask){
        Cols J;
        for(int j=0;j<p;j++)if(mask&(1<<j))J.push_back(j);
        auto k=J.size();
        Mat B=Mat::Ones(k+1,k+1);
        B.topLeftCorner(k,k)=A(J,J);B(k,k)=0;
        Vec b=Vec::Ones(k+1);b.head(k)=f(J);
        Vec z=B.fullPivLu().solve(b);
        if(z.head(k).minCoeff() < -1e-12)continue;
        Vec w=Vec::Zero(p);w(J)=z.head(k);
        double cost=w.dot(A*w-2*f);
        if(cost<best){best=cost;choice=w;}
    }
    ensure(choice.size()==p,"exhaustive face");
    Vec g=A*choice-f;
    ensure(std::abs(choice.sum()-1)<1e-12&&g.dot(choice)-g.minCoeff()<1e-12,"boundary KKT");
    return choice;
}
struct Moments {
    double v=0,c=0,d=0,risk=0,m2=0,residual=0,min_weight=1;
    void add(double e,double target,double z,double alpha,double smallest){
        v+=e*e;c+=e*target;d+=(target-e)*(target-e);
        double dr=z*z-e*e;
        risk+=dr;m2+=dr*dr;
        residual=std::max(residual,std::abs(z-(1-alpha)*e-alpha*target));
        min_weight=std::min(min_weight,smallest);
    }
};
}

int main(int argc,char**argv)try{
    ensure(argc==2,"expected directory");
    auto out=std::string(argv[1])+"/";
    std::ofstream f(out+"risk.csv"),diag(out+"face.txt");
    f<<std::setprecision(17);
    f<<"direction,mu,case,alpha,lambda,n,V,C,D,threshold,empirical_delta,exact_moments_delta,population_delta,mcse,coordinate_residual,min_weight\n";
    diag<<std::setprecision(17);
    Mat U=helmert();
    Mat X(n,p);
    for(int i=0;i<n;i++)for(int j=0;j<p;j++)
        X(i,j)=.6*std::sin((i+1)*(j+1)*.41)+.25*std::cos((i+1)*(j/2+1)*.29)+(i==j?.35:0.);
    Mat G=Mat::Zero(3,p);
    for(int j=0;j<p;++j)G(j/2,j)=1;
    Mat R=G.transpose()*G;
    Vec b=Vec::Constant(p,1./p);
    Mat A=X.transpose()*X/n+eta*Mat::Identity(p,p);
    Mat H=U.transpose()*A*U,M=U.transpose()*R*U;
    Eigen::GeneralizedSelfAdjointEigenSolver<Mat> eig(M,H);
    ensure(eig.info()==Eigen::Success,"generalized eigendecomposition");
    Vec mu=eig.eigenvalues();
    // T'AT = I and T'RT is diagonal. No ordinary simultaneous diagonalisation.
    Mat T=U*eig.eigenvectors();
    double coupling=(H*M-M*H).norm();
    ensure(coupling>1e-5&&(T.transpose()*A*T-Mat::Identity(p-1,p-1)).norm()<1e-11&&
           (T.transpose()*R*T-mu.asDiagonal().toDenseMatrix()).norm()<1e-11,"whitening");
    diag<<"commutator "<<coupling<<"\nmu "<<mu.transpose()<<"\n";
    const double amp=.003/T.norm();
    // y chosen so X'y/n=A w0. c=1 fixed in this conditional experiment only.
    Mat Y=X+n*eta*X*(X.transpose()*X).ldlt().solve(Mat::Identity(p,p));
    auto solve=[&](const Vec&y,const Vec&v,const Mat&P,double l)->Vec{
        Mat K=A+l*P;
        Vec h=X.transpose()*y/n+l*P*v;
        return b+U*(U.transpose()*K*U).ldlt().solve(U.transpose()*(h-K*b));
    };
    constexpr int reps=4096;
    std::mt19937 rng(20261230);
    std::uniform_real_distribution<double> draws(-std::sqrt(3.),std::sqrt(3.));
    std::vector<std::pair<double,double>> errors;
    for(int i=0;i<reps;++i){
        double e=draws(rng),u=draws(rng);
        errors.emplace_back(e,u);
    }
    double maxRes=0,maxSample=0,maxStd=0;
    int changed=0,unchanged=0;
    for(int j=0;j<p-1;j++){
        if(mu[j]<1e-10){
            Vec w0=b+amp*T.col(j),v=b+amp*T.col(p-2);
            Vec wl=solve(Y*w0,v,R,.1);
            double discrepancy=std::abs(T.col(j).dot(A*(wl-b))-amp);
            ensure(discrepancy<1e-12&&(G*T.col(j)).norm()<1e-10,"null direction");
            diag<<"null "<<j<<" discrepancy "<<discrepancy<<"\n";
            ++unchanged;continue;
        }
        ++changed;
        for(std::string name:{"oracle","same","noisy","overlap","drift"}){
            for(double alpha:{.1,.2,.5,.8}){
                const double l=alpha/((1-alpha)*mu[j]);
                Moments s;
                for(auto [e,u]:errors){
                    double d=name=="oracle"?0:name=="same"?e:name=="noisy"?3*u:
                             name=="overlap"?.9*e+std::sqrt(.19)*u:e+2;
                    Vec w0=b+amp*e*T.col(j),v=b+amp*d*T.col(j);
                    Vec y=Y*w0;
                    Vec w=solve(y,v,R,l);
                    double z=T.col(j).dot(A*(w-b))/amp;
                    double m=std::min({w.minCoeff(),w0.minCoeff(),v.minCoeff()});
                    ensure(m>0&&std::abs(w.sum()-1)<1e-12,"interior");
                    s.add(e,d,z,alpha,m);
                }
                double V0=s.v/reps,C=s.c/reps,D=s.d/reps,dr=s.risk/reps;
                double exact=2*alpha*(C-V0)+alpha*alpha*D;
                double population=name=="oracle"?alpha*alpha-2*alpha:name=="same"?0:
                  name=="noisy"?10*alpha*alpha-2*alpha:name=="overlap"?.2*alpha*alpha-.2*alpha:4*alpha*alpha;
                double mcse=std::sqrt(std::max(0.,s.m2/reps-dr*dr)/(reps-1));
                maxRes=std::max(maxRes,s.residual);
                maxSample=std::max(maxSample,std::abs(exact-dr));
                if(mcse>1e-10)maxStd=std::max(maxStd,std::abs(dr-population)/mcse);
                f<<j<<','<<mu[j]<<','<<name<<','<<alpha<<','<<l<<','<<reps<<','<<V0<<','<<C<<','<<D<<','
                 <<(D?2*(V0-C)/D:NA)<<','<<dr<<','<<exact<<','<<population<<','<<mcse<<','
                 <<s.residual<<','<<s.min_weight<<'\n';
            }
        }
    }
    ensure(changed==2&&unchanged==3&&maxRes<1e-10&&maxSample<1e-10,"fixed face");
    Vec w0=b+amp*T.col(0),v=b+.8*amp*T.col(4);
    Mat I=Mat::Identity(p,p);
    double first=(solve(Y*w0,v,R,0)-w0).norm();
    double same=(solve(Y*w0,w0,R,1)-w0).norm();
    double single=(solve(Y*w0,v,Mat::Ones(p,p),1)-w0).norm();
    Vec unit_ref=b+U*(H+I.topLeftCorner(p-1,p-1)).ldlt().solve(U.transpose()*(A*(w0-b)+(v-b)));
    double unit=(solve(Y*w0,v,I,1)-unit_ref).norm();
    ensure(std::max({first,same,single,unit})<1e-12,"negative control");
    diag<<"lambda0 "<<first<<" same_prior "<<same<<" one_cluster "<<single<<" identity "<<unit
        <<"\nmax_coordinate_residual "<<maxRes<<" max_identity_residual "<<maxSample
        <<" max_population_difference_in_mcse "<<maxStd<<"\n";
    // For a boundary stress use X=sqrt(n)I with padding, A=(1+eta)I, c=1 as before.
    Vec a(p);a<<.2,.2,.01,.19,.2,.2;
    Vec prior(p);prior<<.5,.5,0,0,0,0;
    Mat A0=(1+eta)*I;
    Mat K=A0+R;
    Vec h=A0*a+R*prior;
    Vec fixed=b+U*(U.transpose()*K*U).ldlt().solve(U.transpose()*(h-K*b));
    Vec actual=enumerate(K,h);
    ensure(fixed.minCoeff()<-.01&&actual.minCoeff()==0&&(enumerate(A0,A0*a)-a).norm()<1e-12,"counterexample");
    diag<<"boundary_unconstrained "<<fixed.transpose()<<"\nboundary_feasible "<<actual.transpose()
        <<"\nboundary_norm_difference "<<(actual-fixed).norm()<<"\n";
    ensure(diag&&f,"file");
}catch(std::exception&e){std::cerr<<e.what()<<'\n';return 1;}

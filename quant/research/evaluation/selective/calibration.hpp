#pragma once
#include "io.hpp"

namespace replay {
// Chronological reveal. Inputs and errors are private to one fund and decision clock.
struct Forecast {
    Clock decision=0,visible=0;
    double estimate=NA,anchor=NA;
    size_t base=0,location=0;
};
struct Error {
    Clock visible,decision;
    double log_true_minus_hat,abs_anchor;
    string version={};
};
struct Status {
    size_t n=0,n_R=0;
    Clock last_visible=0,oldest_decision=0,last_decision=0;
    double q=NA,qH=NA,lower=NA,upper=NA,mae=NA,median_R=NA;
};
struct Tape {
    deque<Error> errors;
    set<Clock> initial;
    tuple<Clock,Clock,string> last_key{};
    deque<double> risks;
    Status weekly;
    void ingest(Error next) {
        check(next.visible>next.decision&&next.decision%1000000==150500,"error clock");
        auto key=make_tuple(next.visible,next.decision,next.version);
        check(last_key<key,"error order");
        last_key=key;
        if(!initial.insert(next.decision).second)return;
        check(isfinite(next.log_true_minus_hat)&&isfinite(next.abs_anchor)&&next.abs_anchor>=0,"error");
        errors.push_back(next);
        if(errors.size()>126)errors.pop_front();
    }
    void update(Clock rel) {
        V z;
        vector<rule::Sample> history;
        weekly={};
        for(auto e:errors) {
            if(e.visible>rel)continue;
            if(!weekly.oldest_decision)weekly.oldest_decision=e.decision;
            weekly.last_visible=e.visible;
            weekly.last_decision=e.decision;
            history.push_back({e.decision,e.visible,abs(e.log_true_minus_hat),e.abs_anchor});
            z.push_back(e.log_true_minus_hat);
        }
        auto fixed=rule::calibrate_pair(history,rel);
        check(fixed.status=="ok"||fixed.status=="history_short","bad calibration");
        check(size_t(fixed.n)==z.size(),"duplicate residual");
        weekly.n=z.size();
        if(z.size()<60)return;
        weekly.q=fixed.q;
        weekly.qH=fixed.qH;
        sort(z.begin(),z.end());
        weekly.lower=z[(5*z.size()+99)/100-1];
        weekly.upper=z[(95*z.size()+99)/100-1];
        weekly.mae=0;
        for(double x:z)weekly.mae+=abs(x)/z.size();
    }
    rule::NetDecision decide(double point,double lo,double hi) {
        weekly.n_R=risks.size();
        weekly.median_R=rule::median({risks.begin(),risks.end()});
        auto choice=rule::nav_score(point,lo,hi,weekly.q,weekly.qH,weekly.median_R);
        if(isfinite(choice.R)){
            risks.push_back(choice.R);
            if(risks.size()>126)risks.pop_front();
        }
        return choice;
    }
};
} // namespace replay

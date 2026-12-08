#pragma once

BENCH_NOINLINE Int object_member_write_fallback(Int n) {
    Payload a={{1,2,3}},b={{4,5,6}};
    struct State {Payload *active,*spare;std::string label;} state{&a,&b,"init"};
    Int sum=0;
    for(Int i=0;i<n;++i) {
        auto previous=state.active;state.active=state.spare;state.spare=previous;
        state.label=i%2==0?"even":"odd";
        (*state.active)[i%3]=((*state.active)[i%3]+i+Int(state.label.size()))%997;
        sum=(sum+(*state.active)[(i+1)%3]+(*state.spare)[(i+2)%3])%1000003;
    }
    return sum+(*state.active)[0]*3+(*state.active)[1]*5+(*state.spare)[2]*7+Int(state.label.size());
}

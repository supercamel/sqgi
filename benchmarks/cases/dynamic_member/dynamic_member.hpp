#pragma once

struct PayloadBox {
    Payload *payload;
    std::string label;
    Int swap_with(PayloadBox &other,const std::string &next_label) {
        auto previous=payload;payload=other.payload;label=next_label;other.payload=previous;
        return (*payload)[0]+(*other.payload)[1];
    }
};
BENCH_NOINLINE Int dynamic_member(Int n) {
    const std::array<std::string,3> keys={{"x","y","z"}};
    struct State {
        std::unordered_map<std::string,Int> fields{{"x",3},{"y",5},{"z",7}};
        PayloadBox *active=nullptr;
        std::string label="init";
    } state;
    Payload a={{1,2,3}},b={{4,5,6}};
    PayloadBox boxes[]={{&a,"a"},{&b,"b"}};
    Int sum=0;
    for(Int i=0;i<n;++i) {
        const auto &key=keys[i%3];Int old=state.fields.at(key);
        state.fields.at(key)=old+i%17;state.active=&boxes[i%2];state.label=key;
        auto &box=*state.active;
        sum=(sum+box.swap_with(boxes[(i+1)%2],key))%1000003;
        (*box.payload)[i%3]=((*box.payload)[i%3]+state.fields.at(key)+i)%997;
        sum=(sum+(*box.payload)[(i+2)%3]+state.fields.at(key))%1000003;
    }
    return sum+state.fields.at("x")*3+state.fields.at("y")*5+state.fields.at("z")*7+(*boxes[0].payload)[0]*11+(*boxes[1].payload)[2]*13;
}

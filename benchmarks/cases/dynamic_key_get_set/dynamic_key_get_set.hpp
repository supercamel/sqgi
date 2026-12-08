#pragma once

BENCH_NOINLINE Int dynamic_key_get_set(Int n) {
    const std::array<std::string,4> keys={{"a","b","c","d"}};
    std::unordered_map<std::string,Int> state{{"a",1},{"b",2},{"c",3},{"d",4}};
    Int acc=0;
    for(Int i=0;i<n;++i) {
        const auto &key=keys[i%4],&next_key=keys[(i+1)%4];Int current=state.at(key);
        Int next_value=(current+i*3+7)%1000003;
        state.at(key)=next_value;acc=(acc+state.at(next_key)+next_value)%1000003;
    }
    return acc+state.at("a")*3+state.at("b")*5+state.at("c")*7+state.at("d")*11;
}

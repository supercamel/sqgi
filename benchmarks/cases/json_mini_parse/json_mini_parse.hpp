inline Int json_skip_ws(const char *s, Int p, Int len) {
    while (p < len) {
        Int c = static_cast<unsigned char>(s[p]);
        if (c == 32 || c == 9 || c == 10 || c == 13) p++;
        else break;
    }
    return p;
}

inline Int json_parse_value(const char *s, Int &pos, Int len) {
    Int p = json_skip_ws(s, pos, len);
    pos = p;
    if (p >= len) return 0;
    Int c = static_cast<unsigned char>(s[p]);
    if (c == 123) {
        pos = p + 1;
        Int h = 17;
        while (true) {
            p = json_skip_ws(s, pos, len);
            pos = p;
            if (p >= len || s[p] == '}') { pos = p + 1; break; }
            Int kh = json_parse_value(s, pos, len);
            p = json_skip_ws(s, pos, len);
            if (p < len && s[p] == ':') p++;
            pos = p;
            Int vh = json_parse_value(s, pos, len);
            h = (h * 31 + kh * 7 + vh) & 0x3fffffff;
            p = json_skip_ws(s, pos, len);
            if (p < len && s[p] == ',') pos = p + 1;
            else { pos = p + 1; break; }
        }
        return h;
    }
    if (c == 91) {
        pos = p + 1;
        Int h = 23;
        while (true) {
            p = json_skip_ws(s, pos, len);
            pos = p;
            if (p >= len || s[p] == ']') { pos = p + 1; break; }
            Int vh = json_parse_value(s, pos, len);
            h = (h * 29 + vh) & 0x3fffffff;
            p = json_skip_ws(s, pos, len);
            if (p < len && s[p] == ',') pos = p + 1;
            else { pos = p + 1; break; }
        }
        return h;
    }
    if (c == 34) {
        p++;
        Int h = 0;
        while (p < len) {
            Int ch = static_cast<unsigned char>(s[p]);
            if (ch == 92 && p + 1 < len) {
                p++;
                h = (h * 13 + static_cast<unsigned char>(s[p])) & 0x3fffffff;
                p++;
                continue;
            }
            if (ch == 34) { p++; break; }
            h = (h * 13 + ch) & 0x3fffffff;
            p++;
        }
        pos = p;
        return h;
    }
    if (c == 116) { pos = p + 4; return 101; }
    if (c == 102) { pos = p + 5; return 102; }
    if (c == 110) { pos = p + 4; return 103; }
    Int neg = 0;
    if (c == 45) { neg = 1; p++; }
    Int num = 0;
    while (p < len && s[p] >= '0' && s[p] <= '9') {
        num = num * 10 + (s[p] - '0');
        p++;
    }
    pos = p;
    return neg ? -num : num;
}

inline Int json_mini_parse(Int n) {
    static const std::string docs[4] = {
        R"({"id":42,"ok":true,"tags":["jit","llvm"],"meta":{"v":3,"n":null}})",
        R"({"user":"sam","scores":[10,25,-7,99],"active":false,"esc":"a\"b"})",
        R"([{"x":1,"y":2},{"x":3,"y":4},{"x":5,"y":6}])",
        R"({"cfg":{"mode":"fast","threads":8,"flags":[true,false,null]}})"
    };
    Int total = 0;
    for (Int i = 0; i < n; i++) {
        const std::string &d = docs[i & 3];
        Int pos = 0;
        total = (total + json_parse_value(d.data(), pos, static_cast<Int>(d.size()))) & 0x3fffffff;
    }
    return total;
}

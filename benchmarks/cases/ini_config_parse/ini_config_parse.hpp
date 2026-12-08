inline Int ini_config_parse(Int n) {
    static const std::string configs[2] = {
        "# server config\n[server]\nhost = localhost\nport = 8080\n[jit]\nenabled = true\nthreshold = 16\n",
        "[app]\nname = sqgi\n# comment line\nmode = release\n[cache]\nsize = 1024\nttl = 60\n"
    };
    Int total = 0;
    for (Int i = 0; i < n; i++) {
        const std::string &text = configs[i & 1];
        Int len = static_cast<Int>(text.size());
        Int pos = 0, entries = 0, acc = 0;
        Int sec_len = 0;
        while (pos < len) {
            std::size_t nl = text.find('\n', static_cast<std::size_t>(pos));
            Int end = nl == std::string::npos ? len : static_cast<Int>(nl);
            Int a = pos;
            while (a < end && text[a] == ' ') a++;
            Int b = end;
            while (b > a && text[b - 1] == ' ') b--;
            if (b > a && text[a] != '#') {
                if (text[a] == '[' && text[b - 1] == ']') {
                    sec_len = (b - 1) - (a + 1);
                } else {
                    std::size_t eqp = text.find('=', static_cast<std::size_t>(a));
                    if (eqp != std::string::npos && static_cast<Int>(eqp) < b) {
                        Int eq = static_cast<Int>(eqp);
                        Int ke = eq;
                        while (ke > a && text[ke - 1] == ' ') ke--;
                        Int vs = eq + 1;
                        while (vs < b && text[vs] == ' ') vs++;
                        entries++;
                        acc += sec_len * 3 + (ke - a) * 5 + (b - vs) * 7 +
                               static_cast<unsigned char>(text[a]) + static_cast<unsigned char>(text[vs]);
                    }
                }
            }
            pos = end + 1;
        }
        total += acc + entries * 11;
    }
    return total;
}

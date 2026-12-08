def ini_config_parse_kernel(n):
    configs = [
        "# server config\n[server]\nhost = localhost\nport = 8080\n[jit]\nenabled = true\nthreshold = 16\n",
        "[app]\nname = sqgi\n# comment line\nmode = release\n[cache]\nsize = 1024\nttl = 60\n",
    ]
    total = 0
    for i in range(n):
        text = configs[i & 1]
        nlen = len(text)
        pos = 0
        sec = ""
        entries = 0
        acc = 0
        while pos < nlen:
            nl = text.find("\n", pos)
            end = nlen if nl == -1 else nl
            a = pos
            while a < end and ord(text[a]) == 32:
                a += 1
            b = end
            while b > a and ord(text[b - 1]) == 32:
                b -= 1
            if b > a and ord(text[a]) != 35:
                if ord(text[a]) == 91 and ord(text[b - 1]) == 93:
                    sec = text[a + 1:b - 1]
                else:
                    eq = text.find("=", a)
                    if eq != -1 and eq < b:
                        ke = eq
                        while ke > a and ord(text[ke - 1]) == 32:
                            ke -= 1
                        vs = eq + 1
                        while vs < b and ord(text[vs]) == 32:
                            vs += 1
                        key = text[a:ke]
                        val = text[vs:b]
                        entries += 1
                        acc += len(sec) * 3 + len(key) * 5 + len(val) * 7 + ord(key[0]) + ord(val[0])
            pos = end + 1
        total += acc + entries * 11
    return total

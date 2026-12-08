def string_case_ascii_kernel(n):
    samples = [
        'HelloWorld_JIT_2026',
        'SquirrelBytecodeLLVM',
        'MixedCase_String_Bench',
        'QuickBrownFox12345',
    ]
    total = 0
    for i in range(n):
        s = samples[i & 3]
        lo = s.lower()
        hi = lo.upper()
        length = len(hi)
        total += ord(lo[0]) + ord(hi[0]) + ord(lo[length - 1]) + ord(hi[length - 1]) + (1 if lo == hi else 0)
    return total

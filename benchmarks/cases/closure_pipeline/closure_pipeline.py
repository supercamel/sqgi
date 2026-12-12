def closure_pipeline_kernel(n):
    def make_stage(bias):
        state = bias
        def stage(v):
            nonlocal state
            state = (state * 5 + v + bias) & 4095
            return state
        return stage

    stages = [make_stage(1), make_stage(3), make_stage(7), make_stage(9)]
    total = 0
    for i in range(n):
        if (i & 31) == 31:
            stages[(i >> 5) & 3] = make_stage(total & 255)
        v = i & 127
        for stage in stages:
            v = stage(v)
        total = (total + v) & 0x3fffffff
    return total

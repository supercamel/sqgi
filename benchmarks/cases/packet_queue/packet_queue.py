def packet_queue_kernel(n):
    empty = {"value": 0}
    queue = [empty] * 16
    total = 0
    for i in range(n):
        slot = i & 15
        old = queue[slot]
        packet = {"value": (i * 37 + total) & 1023}
        if (packet["value"] & 3) == 1:
            packet["extra"] = i & 31
        queue[slot] = packet
        delta = old["extra"] if "extra" in old else 0
        total = (total + old["value"] + delta) & 0x3fffffff
    return total + queue[0]["value"]

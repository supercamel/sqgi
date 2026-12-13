def station_totals_kernel(n):
    stations = {}
    for i in range(n):
        station = (i * 29) % 113
        if station not in stations:
            stations[station] = [0, 0]
        row = stations[station]
        row[0] += 1
        row[1] += (i * 17) % 61 - 30
    total = 0
    for station in range(113):
        if station in stations:
            count, value = stations[station]
            total += (station + 1) * (31 * count + value)
    return total

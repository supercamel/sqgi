def order_amendments_kernel(n):
    orders = {}
    settled = 0
    for i in range(n):
        order = (i * 47) % 251 - 125
        units = (i * 13) % 31 + 1
        if order not in orders:
            orders[order] = units
        elif i % 5 == 0:
            settled += orders.pop(order)
        else:
            orders[order] += units
    for order in range(-125, 126):
        if order in orders:
            settled += (order + 126) * orders[order]
    return settled

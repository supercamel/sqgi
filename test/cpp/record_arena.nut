// A cold or rejected setup loop can precede a hot native final loop.
// The two allocations have different literal layouts. Keep aliases live
// across compound stores and use the expression results independently.
function bin_changes(count, config, rates) {
    local bins = []
    for (local i = 0; i < count; ++i) {
        if (i & 1) bins.append({ amount = i, hits = 0 })
        else bins.append({ hits = 1, amount = -i })
    }
    local bump = config.bias, sum = 0
    for (local i = 0; i < count; ++i) {
        local x = bins[i], alias = x
        local before = (x.amount -= bump)
        local after = (alias.amount *= rates.bias)
        x.hits += config.step
        sum += before + after + alias.hits
    }
    return sum
}
local settings = { bias = 6, step = -2 }, other = { bias = -3 }
foreach (n in [16, 2048, 2119, 3081, 0, 3]) {
    settings.bias -= 1
    print("VALUE " + bin_changes(n, settings, other) + "\n")
}

// A callback invoked through an array receives that array as "this".
// Warm the last loop first, then make the rejected setup loop hot too.
function total_stock(n, size, policy) {
    local stock = []
    for (local i = 0; i < size; ++i) {
        if (i % 3 == 1) stock.append({ units = i, price = 5 })
        else stock.append({ price = 7, units = i + 1 })
    }
    local start = policy.offset, sum = 0
    for (local i = 0; i < n; ++i) {
        local row = stock[i % size]
        row.units += 1
        sum = sum + row.units * row.price + start
    }
    return sum
}
function stock_callback(n, size, policy) { return total_stock(n, size, policy) }
local jobs = [stock_callback]
foreach (size in [7, 7, 1430, 1841, 2592, 4]) {
    print("VALUE " + jobs[0](4091, size, { offset = size % 5 }) + "\n")
}

// Same closure, alternate input layout, delegated key, then missing key.
// A failed entry must leave the original lookup for the VM to perform.
local proxy = { step = 2 }
proxy.setdelegate({ bias = 9 })
foreach (config in [{ step = 1, bias = 0.25 }, proxy, { step = 5 }, settings]) {
    try {
        local value = bin_changes(13, config, other)
        print("VALUE " + typeof value + " " + value + "\n")
    } catch (e) {
        if (config != proxy && !("bias" in config)) print("VALUE missing\n")
        else throw e
    }
}

// These calls must preserve the actual receiver and visible table writes.
function with_receiver(config) {
    local item = { units = config.units }
    item.units += this[1]
    config.units = item.units
    return item.units
}
local tasks = [with_receiver, 5], item = { units = 1 }
for (local i = 0; i < 4; ++i) {
    tasks[1] -= 2
    local value = tasks[0](item)
    print("VALUE " + value + " " + item.units + "\n")
}

// A visible write through the input cannot be converted to a private store.
function apply_credit(account) {
    local credit = { amount = account.units + 1 }
    account.units += credit.amount
    return account.units
}
for (local i = 0; i < 3; ++i) {
    local value = apply_credit(item)
    print("VALUE " + value + " " + item.units + "\n")
}

// The selected key may already be present or may require insertion.
function select_slot(n) {
    local row = { left = 9 }, s = 0
    for (local i = 0; i < n; ++i) {
        local name = i % 3 == 0 ? "right" : "left"
        if (!(name in row)) row[name] <- i + 17
        else row[name] = row[name] + 2
        s += row[name]
    }
    return s
}
foreach (n in [0, 1, 2, 5, 4099, 8, 511])
    print("VALUE " + select_slot(n) + "\n")

// The same allocation cannot use a string layout for integer membership.
function mixed_keys(index) {
    local row = { label = 11 }, alias = row
    if (index in alias) return 0
    return row.label
}
for (local i = 0; i < 4; ++i)
    print("VALUE " + mixed_keys(i) + "\n")

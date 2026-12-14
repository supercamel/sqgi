class ResponseFields {
    fields = null
    constructor() { fields = [] }
    function addField(key, value) { fields.append([key, value]); return this }
}

function response_pairs_kernel(n) {
    local response = ResponseFields(), total = 0
    for (local i = 0; i < n; ++i) {
        if ((i & 7) == 0) response.fields.clear()
        response.addField("id", i & 255).addField("year", 1900 + (i & 127))
        local index = 2 * (i & 7)
        local a = response.fields[index], b = response.fields[index + 1]
        a[1] += 1
        total = (total * 17 + a[0].len() + a[1] * 7 + b[1] + response.fields[0][1]) & 65535
    }
    return total + response.fields.len()
}

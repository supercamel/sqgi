local Pb = import("GdkPixbuf"), Gio = import("Gio")

// Apply orientation before fitting the image into a landscape frame.
local function place(canvas, path, x, y) {
    local image = Pb.Pixbuf.new_from_file_at_scale(path, 320, 320, true)
        .apply_embedded_orientation()
    local w = image.get_width(), h = image.get_height()
    local scale = h > 240 ? 240.0 / h : 1.0
    w = (w * scale).tointeger()
    h = (h * scale).tointeger()
    if (w < 1) w = 1
    x += (320 - w) / 2
    y += (240 - h) / 2
    image.composite(canvas, x, y, w, h, x, y, scale, scale, Pb.InterpType.bilinear, 255)
}

local function render(paths) {
    if (paths.len() < 1 || paths.len() > 24) throw "Choose between 1 and 24 images"
    local columns = paths.len() < 3 ? paths.len() : 3
    local rows = (paths.len() + columns - 1) / columns
    local canvas = Pb.Pixbuf.new(Pb.Colorspace.rgb, false, 8, columns * 336 + 32, rows * 256 + 32)
    canvas.fill(0x15191eff)
    foreach (i, path in paths) {
        local x = 24 + (i % columns) * 336, y = 24 + (i / columns) * 256
        canvas.new_subpixbuf(x, y, 320, 240).fill(0x252b33ff)
        place(canvas, path, x, y)
    }
    return canvas
}

local function save(image, path) {
    if (path.len() < 5 || path.slice(-4).tolower() != ".png") throw "Choose a .png output file"
    local bytes = image.save_to_bufferv("png", [], [])
    local file = Gio.File.new_for_path(path)
    local stream = file.create(Gio.FileCreateFlags.none, null)
    try {
        stream.write_all(bytes, null)
        stream.close(null)
    } catch (e) {
        try { stream.close(null) } catch (_) {}
        try { file.delete(null) } catch (_) {}
        throw e
    }
}

return {render = render, save = save}

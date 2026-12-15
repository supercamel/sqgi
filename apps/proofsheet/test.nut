local sheet = import("sheet.nut")
local GLib = import("GLib"), Gio = import("Gio"), Pb = import("GdkPixbuf")
local dir = GLib.dir_make_tmp("proofsheet-XXXXXX")
local function path(name) { return GLib.build_filenamev([dir, name]) }
local function fails(fn) {
    try { fn() } catch (e) { return }
    throw "Expected an error"
}
local function sample(name, w, h, color) {
    local p = Pb.Pixbuf.new(Pb.Colorspace.rgb, true, 8, w, h)
    p.fill(color)
    p.savev(path(name), "png", [], [])
    return path(name)
}
local function red(p, x, y) {
    return p.read_pixel_bytes().get_data()[y * p.get_rowstride() + x * p.get_n_channels()] & 255
}
local wide = sample("wide view.png", 80, 20, 0xcc8833ff)
local tall = sample("tall.png", 20, 80, 0x3388ccff)
local clear = sample("clear.png", 20, 20, 0xff000000)
local target = path("sheet.png")
fails(@() sheet.render([]))
fails(@() sheet.render(array(25, wide)))
fails(@() sheet.render([path("missing")]))
local single = sheet.render([wide])
assert(single.get_width() == 368 && single.get_height() == 288)
fails(@() sheet.save(single, path("wrong.jpg")))
sheet.save(sheet.render([wide, tall, clear, tall]), target)
fails(@() sheet.save(single, target))
local result = Pb.Pixbuf.new_from_file(target)
assert(result.get_width() == 1040 && result.get_height() == 544)
assert(red(result, 184, 144) == 0xcc && red(result, 184, 32) == 0x25)
assert(red(result, 520, 144) == 0x33 && red(result, 380, 144) == 0x25)
assert(red(result, 856, 144) == 0x25 && red(result, 184, 400) == 0x33)
assert(red(result, 520, 400) == 0x15)
foreach (file in [wide, tall, clear, target, dir]) Gio.File.new_for_path(file).delete(null)
print("PASS Proofsheet layout, transparency, bounds and exclusive output\n")

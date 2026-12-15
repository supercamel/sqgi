local sheet = import("sheet.nut")
if (vargv.len() < 2 || vargv[0] == "--help") {
    print("Usage  Proofsheet OUTPUT.png INPUT [INPUT ...]\n")
    print("Choose 1 to 24 local images in display order and a new output file.\n")
    if (vargv.len() == 1 && vargv[0] == "--help") return
    throw "Missing output or input"
}

local image = sheet.render(vargv.slice(1))
sheet.save(image, vargv[0])
print("Wrote " + vargv[0] + " (" + image.get_width() + " x " + image.get_height() + ")\n")

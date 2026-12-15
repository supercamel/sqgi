# Proofsheet

Turn a selection of local photos into one PNG contact sheet. Images stay in argument order. Portraits rotate according to embedded orientation, transparent areas show the tile background, and the last row can be partly filled. The output contains no filenames.

## Try it

Use SQGI with Gio and GdkPixbuf. From this folder in the SQGI checkout, run the following once with a fresh output path.

~~~sh
sqgi main.nut sample.png ../../images/sqgi_icon.png ../../images/sqgi_logo.png
~~~

For your own collection, copy this directory anywhere and run `sqgi main.nut proofs.png "first photo.jpg" second.png`. Use trusted local images supported by the installed GdkPixbuf loaders. The program decodes images one at a time at thumbnail scale and accepts 1–24 inputs. The decoder can still need substantial memory for large files. A failed input leaves the destination untouched. Choose a new filename on every run.

## Change it

- `main.nut` handles arguments and prints the result dimensions.
- `sheet.nut` exposes `render(paths)` and `save(image, path)`. The output stream uses exclusive creation so an original cannot be overwritten.
- `test.nut` creates its own temporary fixtures, decodes the saved image and checks actual pixels. It needs no display, network or photos.

~~~sh
sqgicheck main.nut test.nut
sqgi test.nut
~~~

A first extension is to let users choose the number of columns. Keep the no-option output unchanged and check the last row in `test.nut`.

## Package

Use [sqgipkg3](https://sqgi.readthedocs.io/en/latest/packaging/desktop/). The `svg` feature brings in GdkPixbuf and its loaders. For Windows, use `-p windows` in both commands and run `Proofsheet-console.exe` with the same arguments.

~~~sh
sqgipkg3 check -p linux -a x86_64 --json
sqgipkg3 build -p linux -a x86_64
~~~

Read the output directory's `sqgipkg-build.json` for the artifact path. Exercise it from another directory with absolute input and output paths.

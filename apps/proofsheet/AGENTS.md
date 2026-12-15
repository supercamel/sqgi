# Proofsheet development

Keep CLI parsing in `main.nut` and image operations in `sheet.nut`. Preserve argument order, aspect ratios and exclusive output creation. Use the [GdkPixbuf recipes](https://sqgi.readthedocs.io/en/latest/recipes/gdkpixbuf/) for SQGI method names.

Run `sqgicheck main.nut test.nut` and `sqgi test.nut` here. For CLI changes run `sqgi main.nut --help` and generate a fresh PNG as shown in the README. Extend the synthetic pixel assertions when changing layout.

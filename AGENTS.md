# SQGI development

Start in [llms.txt](llms.txt). The reusable [SQGI skill](skills/sqgi/SKILL.md) covers app development. [Proofsheet](apps/proofsheet/README.md) is a complete small CLI. Use `import` and check the matching GI recipes in `docs/recipes` for calling conventions.

- For runtime work configure `cmake -S . -B build` and run `cmake --build build -j 4`. Use the resulting `build/sqgi` and `build/sqgicheck` so tests exercise this checkout.
- For module resolution run `ctest --test-dir build -R 'import|sqgicheck' --output-on-failure`. Keep runtime and checker precedence in sync. Add a failing fixture for behavior changes.
- For a script run `build/sqgicheck --format=json path/to/main.nut` and launch it with the same module root from a clean working directory. Test failure handling and shutdown.
- For docs run `python3 -m mkdocs build --strict`. Update `llms.txt` when moving a linked page. The build writes `llms-full.txt`.

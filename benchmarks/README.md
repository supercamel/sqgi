# SQGI Cross-Runtime Benchmarks

This directory contains the consolidated 40-case cross-runtime benchmark suite comparing **SQGI (LLVM JIT)** against **Node.js**, **GJS**, **Python**, and **C++ (`-O3 -march=native`)**.

## Layout

- `manifest.json`: Single source of truth listing every benchmark case's name, iteration scale factor, correctness `check_n`, expected checksum, tolerance, and numeric type.
- `cases/<name>/`: Individual, self-contained implementations of each benchmark:
  - `<name>.nut` — Squirrel / SQGI
  - `<name>.js` — JavaScript (Node.js & GJS)
  - `<name>.py` — Python 3
  - `<name>.hpp` — C++ baseline
- `harnesses/`: Language runners that load benchmark cases from `cases/<name>/` and verify checksums:
  - `sqgi_runner.nut`
  - `js_runner.js` (runs on both Node.js and GJS)
  - `python_runner.py`
  - `cpp_runner.cpp` (compiled as CMake target `sqgi_bench_cpp_kernels`)

## Running Benchmarks

Run the full 5-runtime comparison (5 rounds, pinned to CPU 0):

```bash
cmake --build build --target sqgi-bin sqgi_bench_cpp_kernels
python3 tools/run_runtime_benchmarks.py \
  --sqgi build/sqgi \
  --cpp build/sqgi_bench_cpp_kernels \
  --runs 5 --iterations 20000 --warmups 5 --cpu 0 \
  --output /tmp/sqgi-benchmarks.json
```

Run a single benchmark case in any runtime using `--case=<name>`:

```bash
./build/sqgi benchmarks/harnesses/sqgi_runner.nut --bench --iterations=20000 --warmups=5 --case=mandelbrot
node benchmarks/harnesses/js_runner.js 20000 5 --case=mandelbrot
gjs benchmarks/harnesses/js_runner.js 20000 5 --case=mandelbrot
python3 benchmarks/harnesses/python_runner.py 20000 5 --case=mandelbrot
./build/sqgi_bench_cpp_kernels 20000 5 --case=mandelbrot
```

## Adding a New Benchmark Case

1. Create `benchmarks/cases/<name>/` with `<name>.nut`, `<name>.js`, `<name>.py`, and `<name>.hpp`.
2. Add an entry to `benchmarks/manifest.json`.
3. Include `<name>.hpp` and add its table entry in `benchmarks/harnesses/cpp_runner.cpp`.

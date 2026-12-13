# Can SQGI's handwritten x86-64 JIT beat LLVM?

**Updated 13 December 2026 · Linux x86-64 · working tree based on `749d880`**

## Method updates

Over **138 warmed cases**, x86-64 used **0.860× Node’s time** by geometric mean. Each runtime won 69 cases. The median ratio was **1.005×**. [Individual measurements](../../demo/benchmarks/results/bytecode-jit-methods-2026-12-13.json) show where the average hides slower workloads. The [ARM comparison](jit-audit-2026-12-11.md#shared-method-loops) uses a separate Node baseline on an Orange Pi.

| Group | Geometric mean of SQGI / Node | Median ratio | SQGI wins |
|---|---:|---:|---:|
| Classic subset | 0.855× | 1.012× | 45/92 |
| All kernels | 0.896× | 1.015× | 59/122 |
| Application components | 0.827× | 1.093× | 3/8 |
| Persistent state | 0.472× | 0.729× | 7/8 |
| All cases | 0.860× | 1.005× | 69/138 |

The kernel run used five alternating pairs, 80,000 base iterations and eight warmups. Applications and persistent state used seven rotating rounds and five warmups at 80,000 and 40,000 iterations respectively. All ran on CPU 2 of an Intel Core i7-12700 with Node 26.14.0 and SQGI threshold 1,000. Each case contributes once. Excluding the [two new kernels](../../benchmarks/README.md#method-updates) gives 0.856× on the previous 136. Large remaining ratios include `sparse_matvec` at 2.16×, `envelope_bank` at 2.01× and `records_4096` at 2.01×.

These separate focused runs used seven rotating rounds, six warmups and 400,000 iterations. Entries are median nanoseconds per iteration. The previous binary predates integer negation in the record compiler, literal selection with SIMD masks and the field optimization.

| Case | Previous x86-64 | Current x86-64 | Node | LLVM | C++ | Python |
|---|---:|---:|---:|---:|---:|---:|
| `pressure_control` | 3.840 | 2.423 | 1.803 | 38.477 | 0.760 | 97.124 |
| `till_pairs` | 3.502 | 2.298 | 2.402 | 73.733 | 0.982 | 147.924 |
| `segment_bounds` | 2.480 | 2.178 | 1.531 | 23.025 | 1.049 | 134.668 |
| `envelope_bank` | 10.372 | 9.957 | 4.864 | 81.998 | 4.914 | 503.025 |

V8’s [inlining heuristic](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-inlining-heuristic.cc#L282-L303) reserves room for small functions. Its [escape analysis](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/escape-analysis.cc) tracks fields through stores and loads. SQGI can apply a narrower optimization after inlining. When one receiver accounts for every instance access and execution cannot leave mid-loop, the emitter can keep updated doubles in registers and write them back once. The indexed transfers in `till_pairs` keep their ordered stores because their receivers can alias.

## Scalar math

Across **136 warmed cases**, x86-64 used **0.874× Node’s time** by geometric mean. The median case took **1.035×** Node’s time. SQGI won 63 cases and Node won 73. A few large wins matter to the geometric mean. The [measurement archive](../../demo/benchmarks/results/bytecode-jit-scalar-2026-12-13.json) includes per-case samples, interpreter checksums, build hashes and separate comparisons against the previous x86-64 build.

| Group | Geometric mean of SQGI / Node | Median ratio | SQGI wins |
|---|---:|---:|---:|
| Classic subset | 0.873× | 1.043× | 41/92 |
| All kernels | 0.909× | 1.043× | 54/120 |
| Application components | 0.878× | 1.160× | 2/8 |
| Persistent state | 0.482× | 0.773× | 7/8 |
| All cases | 0.874× | 1.035× | 63/136 |

Each ratio divides the median x86-64 time by the median Node time for one case. Each case has equal weight. Removing the [two new kernels](../../benchmarks/README.md#scalar-math) gives 0.874× for the previous 134 cases. The classic subset is included once. The largest remaining gaps include `sparse_matvec` (2.49×), `envelope_bank` (2.19×), `records_4096` (2.08×) and `heat_stencil` (1.98×).

The Linux Release builds used 64-bit integers and doubles on CPU 2 of an Intel Core i7-12700. Node was v26.14.0. The JIT threshold was 1,000. Kernels used five alternating pairs at 80,000 base iterations and eight warmups. Applications and persistent state used seven rotating rounds with five warmups at 80,000 and 40,000 base iterations respectively. Other cores ran tests and builds. All checksums matched the interpreter, exactly for integers and within absolute or relative tolerance 1e-10 for floats.

### Math operations and loop entry

[V8’s Maglev builder](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L7096-L7131) checks for hardware rounding support before emitting a rounding operation. SQGI now checks SSE4.1 support for floor and ceiling, keeps live scalar values in registers and shares adjacent sine and cosine calls when their inputs are provably identical. A separate fix lets a loop re-enter native code when a prepared method call restores the same receiver on every backedge. See the [regression details](jit-audit-2026-12-11.md#scalar-math-and-native-loop-entry).

The focused comparison used seven rotating rounds, eight warmups and 240,000 base iterations. Times are **median nanoseconds per iteration**. The previous build includes the earlier range and AArch64 changes. The two existing workloads each ran separately.

| Case | Previous x86-64 | New x86-64 | Node | LLVM | C++ | Python |
|---|---:|---:|---:|---:|---:|---:|
| `interval_bins` | 24.925 | 2.000 | 1.868 | 10.462 | 1.614 | 120.968 |
| `rotor_mix` | 22.163 | 7.137 | 9.745 | 16.588 | 6.807 | 112.414 |
| `math_intrinsic` | 25.112 | 9.304 | 9.252 | 13.467 | 8.515 | 167.308 |
| `math_variable` | 45.029 | 26.875 | 28.539 | 37.458 | 26.170 | 156.706 |

To reproduce the new pair with three separate SQGI builds, run

```sh
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --sqgi-llvm build-llvm/sqgi --sqgi-baseline build-old/sqgi \
  --cpp build-x64/sqgi_bench_cpp_kernels --kernel-set scalar \
  --iterations 240000 --warmups 8 --runs 7 --threshold 1000 \
  --cpu 2 --output /tmp/scalar.json
```

Use `--kernel-set ranges118` to replay the previous kernel selection. For either existing math workload, replace `--kernel-set scalar` with `--case math_intrinsic` or `--case math_variable`.

### Regressions and warmup

Five alternating pairs against the previous x86-64 build at 80,000 base iterations and five warmups gave **0.940×** by geometric mean, 82 wins and two ties over 120 kernels. The median ratio was 0.986×. Ten longer isolated pairs at 240,000 base iterations confirmed a slowdown in `string_split_join` (+10.4%). They also showed slower `tariff_switch` (+8.0%) and `curve_length` (+3.4%) results. The initial slowdowns in `sparse_matvec` and `oo_dynamic_ast` did not repeat.

The persistent suite showed a slowdown in `persist_scene_graph` (+11.2%) that repeated at 100,000 base iterations (+10.2%). In a separate six-build check the median rose from 110.57 ns immediately before the literal pool change to 122.87 ns after it. The measurements do not establish a cause.

The [warmup driver](../../tools/run_jit_warmup.py) ran five alternating pairs of fresh processes per profile over all 120 kernels at 8,000 base iterations. Compiler timers ran in separate processes and include rejected attempts. The two backends can compile different portions of the program.

| Median time | x86-64 | LLVM |
|---|---:|---:|
| First pass, summed calls | 672.00 ms | 2,274.64 ms |
| Second pass, summed calls | 161.36 ms | 735.20 ms |
| First pass, compiler time | 13.30 ms | 623.49 ms |
| Both passes, compiler time | 68.35 ms | 1,014.70 ms |
| Whole process for both passes | 853.46 ms | 3,029.56 ms |

## Ranges and distances

On **134 warmed cases**, SQGI took **0.890× Node’s time** by the equal-weight geometric mean. The median case took **1.096×** as long. Node won 72 cases and SQGI won 62. The [measurement archive](../../demo/benchmarks/results/bytecode-jit-ranges-2026-12-13.json) contains raw samples, interpreter checksums and validation counts. All 118 kernels matched the interpreter in a separate six-runtime check at 4,099 base iterations.

| Group | SQGI / Node | SQGI wins |
|---|---:|---:|
| Classic subset | 0.896× | 41/92 |
| All kernels | 0.926× | 53/118 |
| Application components | 0.913× | 2/8 |
| Persistent state | 0.480× | 7/8 |
| All cases | 0.890× | 62/134 |

The run used CPU 2 and Node v26.14.0. Kernels ran for five alternating pairs at 80,000 iterations and eight warmups. Applications ran for seven rounds at 80,000 iterations and persistent state at 40,000, both with five warmups. Other cores ran builds and tests. Excluding the two new cases gives 0.882× across the previous 132. The largest remaining individual gaps included `math_intrinsic` (2.78×), `oo_entity_simulation` (2.21×) and `sparse_matvec` (2.17×).

### Floating-point selections

[V8’s x64 double maximum](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/backend/x64/code-generator-x64.cc#L2124-L2148) treats unordered values and signed zeros explicitly. SQGI’s [comparison rules](../../Squirrel3/squirrel/sqvm.cpp) first compare the raw bits of two floats. If the bits differ, only an ordered less-than comparison gives a negative result. For a conditional copy between the compared values, the [graph emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_graph_emit.inc) chooses the operand order of `MINSD` or `MAXSD` so that the required value wins on equal or unordered inputs. It also emits `MAXSD(-x, x)` for a conditional negation when the comparison literal is dead. [Regression checks](jit-audit-2026-12-11.md#conditional-updates-on-floating-point-values) compare exact output bits.

### Paired runs and cross-runtime comparisons

In [the two new cases](../../benchmarks/README.md#ranges-and-distances) and two earlier workloads, seven pairs compared the changed x86-64 backend with a clean build of `749d880`. A second run included the corrected LLVM backend. Each run used 240,000 base iterations, eight warmups and CPU 2. Medians are **nanoseconds per iteration**. The first two columns are the paired measurement. All remaining columns come from the second run.

| Case | Previous x86-64 | New x86-64 | Repeat x86-64 | Node | LLVM | C++ | Python |
|---|---:|---:|---:|---:|---:|---:|---:|
| `segment_bounds` | 2.846 | 2.617 | 2.508 | 1.582 | 23.296 | 1.054 | 136.742 |
| `taxicab_tracks` | 3.071 | 3.138 | 2.962 | 1.835 | 43.446 | 2.050 | 170.189 |
| `envelope_bank` | 12.767 | 10.667 | 10.575 | 4.990 | 84.596 | 4.896 | 508.643 |
| `stock_blend` | 3.350 | 3.408 | 3.350 | 2.155 | 26.838 | 1.060 | 147.970 |

Nine longer paired rounds at 640,000 iterations and five warmups showed the same directions. `segment_bounds` fell from 2.714 to 2.500 ns (7.9%) and `envelope_bank` from 12.714 to 10.550 ns (17.0%). `taxicab_tracks` rose from 2.928 to 2.995 ns (2.3%) and `stock_blend` from 3.266 to 3.302 ns (1.1%). The samples do not establish the cause of the small slowdowns. Node was faster on all four workloads.

### First-pass compilation

Across 118 kernels at 8,000 base iterations, the median time spent compiling was **12.93 ms for handwritten x86-64 and 592.60 ms for LLVM**. LLVM measured 597.39 ms before the constant arithmetic fix. Seven rounds used fresh processes on CPU 2, threshold 1,000, the [warmup driver](../../tools/run_jit_warmup.py) and an interpreter reference. Compiler timers include unsuccessful attempts. Process startup and time executing the kernels are outside these totals. Different backends compile different sets of functions and loops.

## Periodic inputs and conditional returns

Across 132 warmed cases, SQGI took **0.848× and 0.859× Node’s time** in two runs using the geometric mean of per-case time ratios. Node won a small majority of cases in each run. The median ratios were 1.026× and 1.030×. The [measurement archive](../../demo/benchmarks/results/bytecode-jit-cycles-2026-12-13.json) includes the samples, checksums, verification results and executable hashes.

| Group | First SQGI / Node | Repeat | SQGI wins on repeat |
|---|---:|---:|---:|
| Classic subset | 0.870× | 0.886× | 42/92 |
| All kernels | 0.890× | 0.894× | 55/116 |
| Application components | 0.750× | 0.885× | 2/8 |
| Persistent state | 0.476× | 0.473× | 7/8 |
| All cases, equal weights | 0.848× | 0.859× | 64/132 |

On CPU 2, each kernel had five pairs of fresh processes, eight warmups and 80,000 base iterations. Applications had seven rounds at 80,000 iterations and persistent state had seven at 40,000, each with five warmups. Other cores ran builds and tests. Node’s median on `pricing_events` changed from 16.99 ns to 4.03 ns between runs. Excluding `persist_poly_ast` gives overall ratios of 0.862× and 0.874×. These observations describe warmed execution on this machine. They exclude startup and compilation costs.

### Isolated comparisons

These medians are **nanoseconds per iteration**. The two [periodic workloads](../../benchmarks/README.md#periodic-inputs-and-conditional-returns) ran for seven rounds at 240,000 iterations and eight warmups. The previous and new x86-64 columns come from a paired run with a clean build of the staged sources. LLVM comes from a separate run with the same bytecode changes. The application rows used 160,000 iterations and six warmups in a separate comparison with the same clean build.

| Case | Previous x86-64 | New x86-64 | Node | LLVM | C++ | Python |
|---|---:|---:|---:|---:|---:|---:|
| `shock_absorber` | 4.417 | 2.358 | 1.730 | 42.546 | 1.497 | 61.806 |
| `cycle_offsets` | 2.188 | 1.754 | 1.164 | 2.104 | 0.767 | 59.304 |
| `filter_stream` | 5.281 | 3.350 | 1.890 | — | — | 78.987 |
| `route_balanced` | 4.063 | 3.300 | 3.096 | — | — | 74.490 |
| `route_skewed` | 4.006 | 3.506 | 2.864 | — | — | 72.384 |
| `pricing_events` | 6.269 | 5.519 | 3.981 | — | — | 119.639 |

[V8’s signed remainder reduction](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/machine-operator-reducer.cc#L1384-L1408) uses a mask for powers of two and accounts for negative dividends. SQGI can observe a loop-invariant period when compiling a hot loop. The [x86-64 compiler](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp) checks the actual divisor and the sign of the dividend before using that mask. A different divisor or negative dividend takes the signed path. Divisors zero and −1 still return to the VM for Squirrel’s error and overflow semantics.

The [leaf emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_leaf.cpp) preserves floating-point registers on branches with independent returns. Every return puts the result and surviving caller values in the same registers. Branches with a common successor retain the ordinary spill path. The first experiment improved `filter_stream` but left `shock_absorber` at 4.31 ns. Traces showed the warmed caller switched from a compiled loop to [whole-function compilation](../../Squirrel3/squirrel/jit/sqjit_backend_x64_arena.inc). Reusing the leaf emitter there avoided spilling both the estimate and running total on every update.

The two new cases still trail Node. On the wider suite the largest repeat gaps were `math_intrinsic` (2.79×), `envelope_bank` (2.54×) and `sparse_matvec` (2.48×).

## Computed string keys

**Across 130 warmed cases, the final x86-64 build took 0.858× Node’s time by geometric mean. Node won 68 cases.** The median time ratio was 1.047×. An unusually slow Node result on `persist_poly_ast` affects the mean. Excluding it gives 0.883×. The [measurement archive](../../demo/benchmarks/results/bytecode-jit-string-keys-2026-12-13.json) includes sample times, interpreter checksums, source and executable hashes, native traces and test counts.

| Group | First SQGI / Node | Repeat | Final build | Final SQGI wins |
|---|---:|---:|---:|---:|
| Classic 92 | 0.889× | 0.899× | 0.876× | 42 |
| All 114 kernels | 0.904× | 0.918× | 0.896× | 53 |
| 8 application components | 1.036× | 1.024× | 1.013× | 2 |
| 8 persistent workloads | 0.474× | 0.470× | 0.389× | 7 |
| Previous 128 cases | 0.890× | 0.900× | 0.871× | 60 |
| All 130 cases | 0.876× | 0.887× | 0.858× | 62 |

The first two comparisons used the new string implementation. The last includes the [graph compiler corrections](jit-audit-2026-12-11.md#native-callbacks-and-computed-keys). Each case has equal weight. The classic and previous rows overlap the other groups. In the three comparisons, Node’s median for the persistent AST was 21.81, 24.81 and 103.01 ns. A fourth run of the persistent suite alone gave 72.54 ns. The published ratios retain all samples. The slowest remaining cases relative to Node in the final run were `filter_stream` (2.81×), `math_intrinsic` (2.74×) and `envelope_bank` (2.51×).

### String workloads

The [two new cases](../../benchmarks/README.md#computed-string-keys) stress overlapping slices, dynamically generated names and deletion across two tables. The original word index still builds its input by joining an array. In a paired seven-round comparison against the previous x86-64 build, word indexing fell from 246.86 to 18.36 ns per iteration. Trigram ranking fell from 114.08 to 16.22 ns and session expiry from 138.73 to 34.55 ns. The following medians in **nanoseconds per iteration** come from separate seven-round runs with the final x86-64 and LLVM builds.

| Case | x86-64 | Node | LLVM | C++ | Python | GJS |
|---|---:|---:|---:|---:|---:|---:|
| `word_freq_index` | 18.18 | 76.08 | 193.60 | 12.06 | 258.78 | 72.20 |
| `trigram_rank` | 16.51 | 58.26 | 22.62 | 9.15 | 130.10 | 36.79 |
| `session_expiry` | 36.25 | 101.59 | 49.52 | 44.95 | 156.96 | 131.06 |

[V8’s slice reducer](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-call-reducer.cc#L1165-L1205) guards the receiver and integer endpoints before specializing the operation. SQGI keeps Squirrel's own negative-index and error behavior. The [x86-64 string helpers](../../Squirrel3/squirrel/jit/sqjit_arena_strings.inc) can now use an immutable view directly for lookup. Insertion copies the key into storage that survives temporary string reuse. An immediately following operation on the same table and view can reuse the previous lookup, including the insertion position on a miss. Deletion, growth and temporary storage reuse invalidate that position.

### Repeating the 130-case comparison

Use the [three suite commands](#implementation-and-reproduction) on CPU 2 with threshold 1,000. Use `--kernel-set all`, 80,000 base iterations, eight warmups and five alternating rounds for kernels. The interpreter ran separately at the same size with zero warmups. Applications and persistent workloads used 80,000 and 40,000 iterations respectively with five warmups and seven rounds. The extra baseline for those two groups was LLVM in the first comparison, the earlier x86-64 build in the repeat and the build with string keys in the final run. Builds and tests ran on other cores. These timings exclude startup, compilation and GLib dispatch latency.

For the isolated measurements run this command, then replace `--kernel-set keys` with `--case word_freq_index` and change the output path. The control used all 114 kernels with 4,099 base iterations, one warmup and one round.

```sh
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --sqgi-baseline build-llvm/sqgi --cpp build-x64/sqgi_bench_cpp_kernels \
  --kernel-set keys --iterations 240000 --warmups 8 --threshold 1000 \
  --runs 7 --cpu 2 --output /tmp/keys.json
```

## Floating-point arrays and objects

**The handwritten backend took 0.929× and 0.924× Node’s time by geometric mean across 128 cases. Node won 67 cases in each run.** The median case took SQGI 1.076× and 1.066× as long. The aggregate advantage depends on the workload mix. Neither run measures startup, compilation or GLib event latency.

| Workload | SQGI / Node | Repeat | SQGI wins in order |
|---|---:|---:|---:|
| Classic 92 kernels | 0.941× | 0.938× | 41, 40 |
| All 112 kernels | 0.968× | 0.963× | 52, 52 |
| 8 application components | 1.029× | 1.029× | 2, 2 |
| 8 persistent workloads | 0.472× | 0.469× | 7, 7 |
| Previous 126 cases | 0.918× | 0.913× | 61, 61 |
| All 128 cases | 0.929× | 0.924× | 61, 61 |

Each ratio uses the median warm time per case. The overall geometric mean gives each case one vote. The classic and previous rows overlap the other groups. Removing `delegate_proxy_props` alone gives 0.957× and 0.952×. Removing `oo_state_machine` and `closure_map_reduce` together gives 0.937× and 0.932×. The [results file](../../demo/benchmarks/results/bytecode-jit-float-arrays-2026-12-13.json) contains all observations used for timing, interpreter checksums and executable hashes.

### Where the time went

The [new cases](../../benchmarks/README.md#floating-point-arrays-and-objects) combine indexed access, branches in methods, mixed numeric types and state updates. The following medians in **nanoseconds per iteration** compare the previous and current x86-64 builds in the same seven rounds. The first two cases ran at 240,000 iterations and persistent particles at 40,000.

| Case | Previous x86-64 | Current x86-64 | Node | Speedup over previous |
|---|---:|---:|---:|---:|
| `envelope_bank` | 636.83 | 12.74 | 5.00 | 50.0× |
| `stock_blend` | 186.10 | 3.37 | 2.17 | 55.3× |
| `persist_ecs_particles` | 145.88 | 19.08 | 20.13 | 7.6× |

Particles had taken 7.42× Node’s time in the preceding study. This time SQGI took 0.988× and 0.948× Node’s time. The new kernels still took about 2.55× and 1.55× Node’s time. Word indexing, filtering and math intrinsics remained slower by factors of 3.27–3.32, 2.76 and 2.73–2.83 respectively.

The separate seven-round comparison against LLVM used the [numeric ordering fix](jit-audit-2026-12-11.md#llvm-numeric-ordering). Times are nanoseconds per iteration.

| Case | x86-64 | Node | LLVM | C++ | Python | GJS |
|---|---:|---:|---:|---:|---:|---:|
| `envelope_bank` | 13.02 | 5.10 | 80.76 | 5.12 | 523.78 | 33.16 |
| `stock_blend` | 3.43 | 2.21 | 27.50 | 1.10 | 153.95 | 3.08 |

### Representations and guards

[Maglev’s handling of doubles](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L1485-L1528) provided a reference for using existing floating-point values directly and converting constants early. The [x86-64 emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_graph_emit.inc) keeps doubles in SSE2 registers and converts integer operands when required. In array loops it counts actual bytecode reads, gives nested calls their caller’s loop weight and lets a read-only argument use the caller’s register. A conditional choice between two double constants can use a conditional move.

The [graph compiler](../../Squirrel3/squirrel/jit/sqjit_graph_loop.inc) checks element types, array lengths, class identities and the delegates for `len()` and `tofloat()` on entry. It can combine reads through aliased objects with writes to numeric fields. Mixed arrays and unsupported mutations fall back. The [audit](jit-audit-2026-12-11.md#float-arrays-across-glib-callbacks) covers native execution in GLib timers, a changed array after collection, and recovery from a bad index. Gemini 4 Neon independently prototyped array and float handling. Its differential cases also ran against this build. The timings above use the main checkout.

### Repeating the 128-case comparison

Use the [three suite commands](#implementation-and-reproduction) with `--kernel-set pools112` for kernels and seven rounds for applications and persistent state. The first run used LLVM as the extra baseline for the last two suites. The second used the previous x86-64 build. Both used CPU 2 on the same Core i7-12700 with Node v26.14.0 and threshold 1,000. Other cores ran builds and tests. Kernel checks used a separate interpreter pass at 80,000 base iterations without warmup. A separate control checked all 112 kernels against six runtimes and the interpreter at 4,099 base iterations, one warmup and one round.

```sh
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --sqgi-baseline build-llvm/sqgi --cpp build-x64/sqgi_bench_cpp_kernels \
  --kernel-set pools --iterations 240000 --warmups 8 --threshold 1000 \
  --runs 7 --cpu 2 --output /tmp/pools.json
```

## Linked object graphs

**SQGI took 0.907×, 0.904× and 0.918× Node’s time by geometric mean across 126 cases.** Node won 69, 67 and 70 individual cases. The median ratio favored Node in all three runs at 1.061×, 1.068× and 1.122×. These are warmed results for the selected algorithms. They exclude compilation time, startup and GLib event latency.

| Workload | First SQGI / Node | Repeat | Final build | SQGI wins in order |
|---|---:|---:|---:|---:|
| Classic 92 kernels | 0.904× | 0.903× | 0.920× | 40, 41, 40 |
| All 110 kernels | 0.925× | 0.921× | 0.938× | 49, 51, 48 |
| 8 application components | 1.036× | 1.027× | 1.019× | 2, 2, 2 |
| 8 persistent workloads | 0.605× | 0.614× | 0.614× | 6, 6, 6 |
| Previous 124 cases | 0.898× | 0.896× | 0.911× | 57, 59, 56 |
| All 126 cases | 0.907× | 0.904× | 0.918× | 57, 59, 56 |

Each case contributes one ratio of median times. The classic and previous rows are overlapping subsets. Removing `delegate_proxy_props` alone gives 0.935×, 0.932× and 0.946×. Omitting `oo_state_machine` and `closure_map_reduce` together gives 0.929×, 0.938× and 0.940×. The [samples, controls, executable hashes and interpreter checks](../../demo/benchmarks/results/bytecode-jit-graph-loops-2026-12-13.json) retain all cases.

### What changed

The [dispatcher](../../Squirrel3/squirrel/jit/sqjit_counted_loop.inc) tries the straight-line record compiler first. When that cannot handle a body with branches or nested loops, the [graph compiler](../../Squirrel3/squirrel/jit/sqjit_graph_loop.inc) follows the reachable instances and specializes calls and field operations. Up to eight plans can share a header. Each validates all live callback identities. Gemini 4 Neon developed the first version in a separate build. The [audit](jit-audit-2026-12-11.md#linked-objects-and-callback-identity) covers the subsequent aliasing, lifetime and fallback checks.

[Maglev’s treatment of mutable properties](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L5001-L5077) informed the invalidation rules. SQGI discards assumptions about a field when a store or inlined call could change it. The [x86-64 emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_graph_emit.inc) can reuse a successful table probe on a single incoming path, select between two fields of a known receiver and forward an adjacent integer store to a read. For a closed group of plain instances with no allocations or table operations, it reconciles reference counts on exit. All original links retain their owners until then.

These are paired median **nanoseconds per iteration** from seven rounds. The new [graph cases](../../benchmarks/README.md#linked-object-graphs) ran separately at 240,000 iterations. The two existing persistent cases ran at 40,000 in their usual suite.

| Case | Previous x86-64 | New x86-64 | Node | Speedup over previous |
|---|---:|---:|---:|---:|
| `decision_dag` | 636.66 | 13.44 | 9.59 | 47.4× |
| `job_splice` | 143.20 | 3.24 | 1.72 | 44.2× |
| `persist_bst_ops` | 391.60 | 7.05 | 7.16 | 55.5× |
| `persist_lru_cache` | 663.50 | 54.45 | 46.76 | 12.2× |

The final standalone comparison used the [repaired LLVM constructor path](jit-audit-2026-12-11.md#llvm-constructor-side-exit). The earlier LLVM controls in the samples predate this fix. Times are nanoseconds per iteration.

| Case | x86-64 | Node | LLVM | C++ | Python | GJS |
|---|---:|---:|---:|---:|---:|---:|
| `decision_dag` | 13.11 | 9.39 | 153.72 | 6.19 | 560.35 | 20.86 |
| `job_splice` | 3.16 | 1.68 | 29.16 | 0.76 | 93.36 | 6.87 |

The final run still took **7.42× Node’s time on persistent particles**, 3.21× on word indexing, 2.74× on filtering and 2.72× on math intrinsics. Binary search tree traversal was within 4% of Node across all three comparisons. The LRU cache still took 14–17% longer.

### Repeating the comparison

Use the [three suite commands](#implementation-and-reproduction) with `--kernel-set graphs110` for kernels and `--runs 7` for applications. The same threshold of 1,000 and CPU 2 were used throughout on an Intel Core i7-12700. Node v26.14.0 ran V8 14.6.202.34-node.58. The first and repeat runs used the same x86-64 executable. The final build removed a duplicate layout check during compilation. Other cores ran tests and builds. Each kernel run was also checked against a separate interpreter run without warmup. The multi-runtime driver includes its own interpreter run. Use this command for the new pair, or change the selection to `graphs110` with 4,099 iterations, one warmup and one round for the 110-kernel correctness control.

```sh
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --sqgi-baseline build-llvm/sqgi --cpp build-x64/sqgi_bench_cpp_kernels \
  --kernel-set graphs --iterations 240000 --warmups 8 --threshold 1000 \
  --runs 7 --cpu 2 --output /tmp/graphs.json
```

## Nested method calls

**SQGI took 0.978× and 0.956× Node’s time across 124 equally weighted cases.** Node won more individual cases in both runs. The median ratio was 1.085× and 1.084×, respectively. The result depends on workload choice. Removing just `delegate_proxy_props` changes the means to 1.009× and 0.986×.

| Workload | First SQGI / Node | Repeat | SQGI wins, first | SQGI wins, repeat |
|---|---:|---:|---:|---:|
| Classic 92 kernels | 0.942× | 0.917× | 40/92 | 39/92 |
| All 108 kernels | 0.954× | 0.928× | 49/108 | 48/108 |
| Application components | 0.960× | 0.997× | 3/8 | 2/8 |
| Persistent state | 1.395× | 1.363× | 5/8 | 5/8 |
| Previous 122 cases | 0.982× | 0.960× | 55/122 | 53/122 |
| All 124 cases | 0.978× | 0.956× | 57/124 | 55/124 |

The [samples, interpreter checks and test results](../../demo/benchmarks/results/bytecode-jit-nested-methods-2026-12-13.json) contain both runs. Each case contributes the ratio of its median warmed times once. The classic and previous selections overlap the full suite. Excluding the two cases with variable Node times in the [previous study](#repeat-comparison-after-the-async-fixes) gives 0.988× and 0.979×. The main results include them. Other cores ran tests and builds during parts of the measurements.

### Receiver paths and method identity

[Maglev’s property tracking](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L5001-L5077) provided a useful rule for aliasing. A store through one object can invalidate a load through another. SQGI’s [loop compiler](../../Squirrel3/squirrel/jit/sqjit_record_loop.inc) now binds nested objects in parent order each time a loop starts. It checks every class and method and loads invariant integer fields once in read-only loops. Loops that write keep field accesses in program order. Repeated visits to the same call site can use different classes. The last binding is the one left in the interpreter’s cache.

An early whole-function compilation used to replace a successful loop with code that called each method again. The [promotion policy](../../Squirrel3/squirrel/jit/sqjit.cpp) now checks for a successful final loop even when a short setup loop came first. Ordinary call counts can still trigger whole-function compilation.

The [two new cases](../../benchmarks/README.md#nested-method-calls) ran in isolation at 240,000 iterations, eight warmups and seven rounds. Times are nanoseconds per iteration. The before column uses a separate run at the same settings. The C++ signal stages use static types.

| Case | Previous x86-64 | Current x86-64 | Node | LLVM | C++ | Python | GJS |
|---|---:|---:|---:|---:|---:|---:|---:|
| `signal_path` | 426.93 | 1.83 | 2.63 | 40.75 | 0.87 | 262.53 | 1.28 |
| `shared_meters` | 249.78 | 2.21 | 2.63 | 42.49 | 1.47 | 176.12 | 3.25 |

In a paired seven-round run the existing `oo_dynamic_ast` fell from 31.09 to 2.44 ns, with Node at 18.07 ns. In the persistent repeat, `persist_poly_ast` fell from 60.20 to 2.00 ns, with Node at 23.23 ns. The repeat still showed large gaps on binary search trees (52.76× Node’s time), LRU caches (14.31×) and particles (6.95×). The general graph compiler under investigation with Gemini 4 Neon is excluded from these results.

### Reproduction

Use the [three comparison commands](#implementation-and-reproduction) with `--kernel-set trees108` for kernels and seven rounds for applications and persistent state. The first run used the LLVM executable as the additional baseline for those two suites. The repeat used the previous x86-64 executable. The 108 kernels also passed a separate one-round comparison with all six runtimes and the interpreter at 4,099 iterations. To reproduce the isolated pair, run the following command.

```sh
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --sqgi-baseline build-llvm/sqgi --cpp build-x64/sqgi_bench_cpp_kernels \
  --kernel-set trees --iterations 240000 --warmups 8 --threshold 1000 \
  --runs 7 --cpu 2 --output /tmp/trees.json
```

## Repeat comparison after the async fixes

Two complete comparisons on identical executables measured 0.998× and 1.030× Node’s time. Node won 70 and 68 of the 122 cases respectively. The median case took SQGI 13–16% longer. Persistent state showed the largest gap.

| Workload | First run | Repeat | SQGI wins, first | SQGI wins, repeat |
|---|---:|---:|---:|---:|
| Original 92 kernels | 0.927× | 0.973× | 40/92 | 39/92 |
| All kernels | 0.942× | 0.977× | 46/106 | 48/106 |
| Application components | 1.024× | 1.028× | 2/8 | 2/8 |
| Persistent state | 2.104× | 2.094× | 4/8 | 4/8 |
| All cases, equal weight | 0.998× | 1.030× | 52/122 | 54/122 |

These [samples, controls and execution traces](../../demo/benchmarks/results/bytecode-jit-async-checks-2026-12-13.json) use the [same settings](#indexed-tables-and-temporary-strings) as the indexed table study. The original 92 are a subset of the 106 kernels. Each run uses a separate set of per-case medians. This comparison checks ordinary synchronous performance after the [async changes](jit-audit-2026-12-11.md#async-methods-suspension-and-glib-callbacks). It does not measure GLib dispatch latency.

Two Node medians moved substantially between runs. The state machine changed from 14.83 to 1.74 ns per iteration and closure map-reduce from 60.23 to 9.26 ns. SQGI measured 2.69 and 2.64 ns for the state machine and 1.94 and 1.89 ns for map-reduce. Nine isolated rounds gave Node medians of 1.85 and 9.74 ns. As a sensitivity check, excluding those two cases yields **1.042× and 1.041×** for the remaining 120. That subset differs from the historical 120 cases, which exclude the new table kernels. The table above includes both variable cases.

On the repeat, binary search trees took 53.76× Node’s time, LRU caches 13.76×, particles 6.86× and expression trees 2.42×. The isolated indexed pair measured 0.821× Node’s time and 1.945× C++ time. Both new executables passed the 106-kernel interpreter check with Node, C++, Python and GJS. In a separate five-round rotation, the revised LLVM build took 0.980× its predecessor’s time on applications and 0.985× on persistent state. The variation between runs limits what can be attributed to the code changes.

## Indexed tables and temporary strings

**SQGI and Node were close on the geometric mean, with Node faster on 67 of 122 cases.** SQGI took **1.014× Node’s time** when each warmed case counted once. The median case took 1.091×. Restricting the comparison to the same 120 cases as the [previous study](#indexed-records-and-persistent-callbacks) gives 1.018× with 53 wins, compared with 1.154× and 48 wins previously. The two new table workloads account for only a small part of the change.

| Suite | Base iterations | Warmups | Rounds | SQGI / Node time | Median ratio | SQGI wins |
|---|---:|---:|---:|---:|---:|---:|
| Kernels | 80,000 | 8 | 5 | 0.959× | 1.066× | 49/106 |
| Application components | 80,000 | 5 | 5 | 1.041× | 1.372× | 2/8 |
| Persistent state | 40,000 | 5 | 7 | 2.070× | 1.543× | 4/8 |

The [samples and interpreter checks](../../demo/benchmarks/results/bytecode-jit-indexed-tables-2026-12-13.json) use the median time per iteration for each runtime and case on CPU 2 of an Intel Core i7-12700. SQGI used Release int64/double and a threshold of 1,000. Node v26.14.0 used V8 14.6.202.34-node.58. All three suites ran afresh after a reboot interrupted a kernel run. Other cores ran tests and builds, and CPU frequency varied. The earlier build measured 1.031× in a separate comparison. The small overall difference is sensitive to the case mix and run conditions.

The original 92 kernels measured 0.956× with 41 wins. Removing the Squirrel delegate versus JavaScript Proxy case changes the 106-kernel ratio to 0.995× and the overall ratio to 1.048×. Persistent state still matters disproportionately for programs that walk trees or update caches. The binary search tree took 56.75× Node’s time, the LRU cache 14.25×, the particle system 6.75× and the expression tree 2.29×.

### Which operations improved

Times are median nanoseconds per iteration. Each rotation included the previous handwritten executable, using the same Squirrel source as the candidate. The first three rows come from the application suite and the last from the persistent suite.

| Case | Previous x86-64 | New x86-64 | Node |
|---|---:|---:|---:|
| 64 records | 96.78 | 3.53 | 10.90 |
| 4,096 records | 110.10 | 15.50 | 7.08 |
| Word count | 73.63 | 3.84 | 20.60 |
| Mixed objects and strings | 332.28 | 3.15 | 17.08 |

At 640,000 updates the 4,096-row case took 6.55 ns against Node’s 5.95 ns. A separate diagnostic split construction, 80,000 updates and clearing the local reference into timed phases. With 4,096 rows those phases took 527, 479 and 152 µs respectively, compared with 7, 274 and 2 µs for 64 rows. Construction alone took longer than the update loop in the larger case. The split changes function boundaries and compilation, so these timings only help locate costs. They are excluded from the comparison.

The [counted loop compiler](../../Squirrel3/squirrel/jit/sqjit_record_loop.inc) resolves table slots by key at entry and checks every reachable row before writing. This supports differing insertion orders, changed layouts and multiple indexes referring to one row. A proven strided index uses a wrapping cursor. Missing keys leave insertion to the interpreter. Temporary strings used only for their length can be represented by the lengths of the pieces, including the decimal width of signed integers. The compiler checks the actual delegate functions and declines uses that require the bytes. [Maglev’s indexed access selection](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L4737-L4802) was a design reference. The [audit](jit-audit-2026-12-11.md#indexed-tables-and-length-only-strings) describes the guards and regression tests.

### Independent table cases

The [new pair](../../benchmarks/README.md#indexed-tables) ran at 240,000 iterations, eight warmups and seven rounds. Times are median nanoseconds per iteration. The previous x86-64 column comes from a separate run at the same settings. C++ uses structs and preserves row aliasing.

| Case | Previous x86-64 | New x86-64 | Node | LLVM | C++ | Python | GJS |
|---|---:|---:|---:|---:|---:|---:|---:|
| `quota_refill` | 97.33 | 2.70 | 3.74 | 104.76 | 1.47 | 167.68 | 10.68 |
| `bin_transfer` | 91.44 | 2.37 | 2.45 | 54.98 | 1.15 | 128.27 | 3.40 |

In separate five-round comparisons against LLVM bytecode, handwritten x86-64 took 0.094× its time on the applications and 0.182× on persistent state. Those suites have Python and JavaScript ports. The C++ kernel comparison covers both new cases. A one-round check at 4,099 iterations verified all 106 kernels across all six runtimes. The timed runs also matched interpreter checksums at their actual lengths. Integer checks were exact and floating values used a relative or absolute tolerance of 1e-10.

To reproduce the 122-case comparison, use the [three commands below](#implementation-and-reproduction) with `--kernel-set indexed106` in place of `--kernel-set records104`. To repeat the isolated table comparison, run the following command.

```sh
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --sqgi-baseline build-llvm/sqgi --cpp build-x64/sqgi_bench_cpp_kernels \
  --kernel-set indexed --iterations 240000 --warmups 8 --threshold 1000 \
  --runs 7 --cpu 2 --output /tmp/indexed.json
```

## Indexed records and persistent callbacks

**V8 still leads across the broader workload mix.** On this Intel Core i7-12700, the handwritten x86-64 backend took **1.154× Node’s time** by geometric mean when each of the 120 cases counted once. It won 48 cases and Node won 72. The median case took 1.186× Node’s time. The 104 kernels dominate this weighting. Applications that spend most of their time updating a cache or walking trees will see a different balance.

| Suite | Base iterations | Warmups | Rounds | SQGI / Node time | Median ratio | SQGI wins |
|---|---:|---:|---:|---:|---:|---:|
| All kernels | 80,000 | 8 | 5 | 0.977× | 1.102× | 45/104 |
| Application components | 80,000 | 5 | 5 | 3.092× | 2.162× | 0/8 |
| Persistent state | 40,000 | 5 | 7 | 3.712× | 4.569× | 3/8 |

The [samples, checksums, controls and test results](../../demo/benchmarks/results/bytecode-jit-record-loops-2026-12-12.json) come from fresh processes pinned to CPU 2 with a threshold of 1,000, Release int64/double SQGI and Node v26.14.0 with V8 14.6.202.34-node.58. Other builds and tests ran on separate cores during part of the measurements. CPU pinning does not isolate system load or boost frequency. Each ratio divides the median SQGI time per iteration by the median Node time for the same case. The comparison measures warm execution. It gives no estimate of startup time or peak memory. An earlier build before the final guard and diagnostic changes measured 1.124× with 49 wins. Its samples are kept separately.

The original 92 kernels in this run measured 0.970× Node with 39 wins. The previous 102 measured 0.974× with 45 wins. One especially large win was [Squirrel delegates versus JavaScript Proxy](../../benchmarks/cases/delegate_proxy_props/delegate_proxy_props.js), at 2.46 vs 119.80 ns. Removing that case from the full 104 changes the kernel ratio to **1.015×**. At 240,000 iterations, eight warmups and seven rounds, the ten stateful steps alone measured 0.921× with six wins. The same ten measured 1.020× in the shorter full run. Both the group composition and run length matter.

### Where the time went

The previous x86-64 executable was included in each rotation of the persistent suite. Times are medians in nanoseconds per step. The two SQGI builds ran identical Squirrel source. Across these eight cases the new build was **6.63× faster** than the previous one by geometric mean. At the earlier length of 8,000 iterations and five rounds the gain was 6.49×, with SQGI taking 3.765× Node’s time.

| Persistent case | Previous x86-64 | New x86-64 | Node | SQGI / Node |
|---|---:|---:|---:|---:|
| Method chain | 350.48 | 3.60 | 5.64 | 0.638× |
| Event bus | 134.53 | 1.73 | 6.05 | 0.285× |
| Scene graph | 410.53 | 122.25 | 141.85 | 0.862× |
| Expression tree | 1,068.33 | 62.38 | 27.56 | 2.263× |
| Particle system | 1,327.50 | 146.43 | 21.30 | 6.874× |
| LRU cache | 662.35 | 658.05 | 46.71 | 14.087× |
| Mixed objects and strings | 329.95 | 342.93 | 17.42 | 19.687× |
| Binary search tree | 380.30 | 389.90 | 7.31 | 53.332× |

The tree and string cases also took longer than the earlier x86-64 build. The application components as a group were almost unchanged at 1.001× the previous build's time. In a separate five-round persistent comparison the new x86-64 build took 0.334× LLVM’s time, losing on the tree, cache and string cases. These three cases remain priorities. The eight application components and eight persistent cases have Python and JavaScript ports. The C++ comparison below covers the indexed kernels.

### Independent checks on indexed objects

The [two new cases](../../benchmarks/README.md#indexed-records) stress overlapping updates through a callback and an array of objects selected by a rotating index. These are the isolated comparison medians in nanoseconds per step at 240,000 iterations, eight warmups and seven rounds. The previous x86-64 column comes from a separate five-round run.

| Case | Previous x86-64 | New x86-64 | Node | LLVM | C++ | Python | GJS |
|---|---:|---:|---:|---:|---:|---:|---:|
| `histogram_decay` | 202.17 | 2.92 | 2.62 | 42.13 | 1.14 | 164.01 | 3.35 |
| `phase_wheel` | 111.33 | 2.18 | 2.07 | 21.84 | 1.19 | 133.74 | 2.83 |

SQGI took 1.083× Node’s time on this pair. Individual rounds ranged from 0.937× to 1.116×. A shorter all-runtime check at 4,099 iterations verified all 104 kernels against the interpreter. The full timed Node comparison and longer step runs also matched a separate interpreter pass at their actual lengths. Integer outputs must match exactly and floating outputs use a relative or absolute tolerance of 1e-10.

### Implementation and reproduction

[Maglev’s inlining code](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L5998-L6045) provided a reference for carrying call arguments and context into a nested computation. SQGI’s [counted loop compiler](../../Squirrel3/squirrel/jit/sqjit_record_loop.inc) handles bounded trees of ordinary calls over integer records. It checks the complete reachable index range, live classes, method bindings, closed captures and stack window before the first write. Ordered stores preserve aliasing. A later read can reuse an earlier field value only until a potentially aliasing write. A positive constant modulus can use a wrapping cursor initialized from the current loop counter.

The [callback policy](../../Squirrel3/squirrel/jit/sqjit.cpp) lets a different callback retry a previously rejected loop header. A compiled loop keeps at most four versions. The [method tracer](../../Squirrel3/squirrel/jit/sqjit_trace_record.inc) also handles dynamic integers, indexed reads, captured cells and mixed numeric expressions in larger nested paths. It validates the recorded path before publishing state. Gemini 4 Neon developed the initial trace extension in a separate build. Interpreter comparisons caught errors in its handling of aliased unary operands and reversed clamp bounds. The [audit](jit-audit-2026-12-11.md#indexed-records-and-method-traces) describes the regressions and remaining gaps.

Use the commands below for the three suites in the 120-case comparison. Supply the previous executable to include the before-and-after control. For the indexed group add `--kernel-set records --iterations 240000 --warmups 8 --runs 7 --cpp build-x64/sqgi_bench_cpp_kernels` to the runtime driver with `--sqgi-baseline build-llvm/sqgi` and the default kernel suite.

```sh
python3 tools/run_sqgi_node_benchmarks.py --sqgi build-x64/sqgi \
  --kernel-set records104 --iterations 80000 --warmups 8 --threshold 1000 \
  --runs 5 --cpu 2 --output /tmp/all-node.json
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --sqgi-baseline /path/to/previous/sqgi --suite applications \
  --iterations 80000 --warmups 5 --threshold 1000 --runs 5 --cpu 2 \
  --output /tmp/applications.json
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --sqgi-baseline /path/to/previous/sqgi --suite persistent \
  --iterations 40000 --warmups 5 --threshold 1000 --runs 7 --cpu 2 \
  --output /tmp/persistent.json
```

## Stateful method benchmarks

### Earlier 102-kernel comparison with Node.js

On an i7-12700, the warmed x86-64 build took **0.972× Node's time** across 102 kernels. Node won 57 of them. SQGI's largest win, `delegate_proxy_props`, compares Squirrel delegates and metamethods with JavaScript Proxy. That case alone moves the geometric mean from 1.010× for the other 101 cases to 0.972× for the full set. Both figures use the same samples. The application and persistent-state suites favor Node by a wider margin.

| Workloads | Base iterations | Warmups | Rounds | SQGI / Node time | Median ratio | SQGI wins |
|---|---:|---:|---:|---:|---:|---:|
| All kernels | 80,000 | 8 | 5 | 0.972× | 1.137× | 45/102 |
| Core in that run | 80,000 | 8 | 5 | 0.933× | 1.072× | 34/76 |
| Extended in that run | 80,000 | 8 | 5 | 1.132× | 1.257× | 5/16 |
| Stateful steps in that run | 80,000 | 8 | 5 | 1.041× | 0.976× | 6/10 |
| Stateful steps run separately | 240,000 | 8 | 7 | 0.916× | 0.899× | 6/10 |
| Application components | 80,000 | 5 | 5 | 2.882× | 2.200× | 0/8 |
| Persistent state | 8,000 | 5 | 5 | 18.705× | 29.795× | 0/8 |

All comparisons used fresh processes on CPU 2 with a threshold of 1,000, Release binaries, 64-bit integers and doubles, and Node v26.14.0 with V8 14.6.202.34. Each time ratio divides the median SQGI time for a case by its Node median. The suite summary is the equal-weight geometric mean of those ratios. The median ratio describes the middle case. Win counts exclude ties. The 102 kernels comprise the core, extended and stateful groups. The longer stateful run repeats the same ten cases. The application and persistent suites use different warmup counts and state lifetimes. Startup, peak memory and end-to-end application performance remain unmeasured here.

Across the five individual rounds of the 102-kernel comparison, SQGI won 43 to 48 cases. Its geometric mean ranged from 0.920× to 0.974× Node’s time. Excluding [the proxy case](../../benchmarks/cases/delegate_proxy_props/delegate_proxy_props.js) gives a range of 0.955× to 1.011×. The small lead changes with workload selection. The application and persistent suites favored Node in every round, with geometric means of 2.76–3.13× and 10.24–20.43× respectively. These ranges describe the observed runs.

[Per-run samples, checksums, build hashes, controls and test coverage](../../demo/benchmarks/results/bytecode-jit-node-parity-2026-12-12.json) include the intermediate build before array-receiver support. On the unchanged 92 classic kernels that build took 0.973× the original x86-64 build's time and 0.936× Node's time in separate five-pair tests. Some kernels regressed. The largest slowdown, `heat_stencil`, went from 32.29 to 36.70 ns. A longer nine-pair check at 320,000 iterations reduced that gap to 33.81 vs 35.05 ns. Its cause remains open.

### Where the stateful steps improved

The [two additions](../../benchmarks/README.md#stateful-steps) exercise a nullable calibration with a valid zero offset and two vector reflections using overloaded operators and a default argument. All eight previous steps and all 92 classic cases retained their workloads. These are medians in **nanoseconds per step** for the longer, alternating SQGI and Node comparison.

| Workload | x86-64 | Node | SQGI / Node |
|---|---:|---:|---:|
| `stereo_dynamics` | 5.44 | 7.35 | 0.740× |
| `brush_history` | 8.75 | 15.22 | 0.575× |
| `sensor_bank` | 9.53 | 6.00 | 1.588× |
| `tariff_switch` | 3.40 | 1.97 | 1.725× |
| `curve_length` | 79.66 | 200.56 | 0.397× |
| `spring_ring` | 35.17 | 43.70 | 0.805× |
| `kinematic_arm` | 47.76 | 37.96 | 1.258× |
| `parcel_batches` | 5.85 | 5.30 | 1.103× |
| `drift_monitor` | 2.94 | 3.23 | 0.911× |
| `ray_reflect` | 7.12 | 8.02 | 0.887× |

The six-runtime comparison below used 80,000 steps, five warmups and six rounds in rotating order. Each sample matched an independent SQGI interpreter run within the harness tolerance. The initial x86-64 build ran the same ten workloads for three rounds. The speedup from the initial to the current x86-64 medians was **23.23×** by geometric mean. The new build took 0.084× LLVM's time (10/10 wins), 2.023× C++ (1/10), 0.017× Python (10/10) and 0.314× GJS (10/10). The shorter run gave 0.721× Node's time. Node's ray-reflection timings clustered around 9 and 54 ns, with three processes in each group. The 31.50 ns median falls between those groups. The longer comparison above is more stable, with all seven Node measurements between 7.78 and 8.16 ns.

| Nanoseconds per step | x86-64 | LLVM | Node | C++ | Python | GJS |
|---|---:|---:|---:|---:|---:|---:|
| `stereo_dynamics` | 5.48 | 404.78 | 12.44 | 4.03 | 810.57 | 31.59 |
| `brush_history` | 8.71 | 150.75 | 16.23 | 2.21 | 342.07 | 13.57 |
| `sensor_bank` | 9.38 | 189.94 | 6.88 | 5.17 | 385.02 | 39.52 |
| `tariff_switch` | 3.39 | 38.11 | 1.98 | 1.93 | 154.28 | 8.20 |
| `curve_length` | 79.79 | 887.19 | 199.02 | 96.29 | 12559.60 | 762.76 |
| `spring_ring` | 35.29 | 143.08 | 50.56 | 4.62 | 1832.97 | 119.08 |
| `kinematic_arm` | 47.90 | 137.62 | 38.25 | 28.43 | 1380.15 | 82.79 |
| `parcel_batches` | 6.01 | 39.87 | 6.18 | 2.04 | 258.51 | 14.44 |
| `drift_monitor` | 2.92 | 28.84 | 3.23 | 1.96 | 118.13 | 4.72 |
| `ray_reflect` | 7.06 | 169.64 | 31.50 | 4.91 | 991.29 | 38.38 |

### How the compiler handles these workloads

* [Object planning](../../Squirrel3/squirrel/jit/sqjit_object_plan.cpp) tracks identities through nested calls and scalarizes eligible constructions. A loop-carried reference can keep an independent snapshot when writes cannot affect its source. The planner rejects ambiguous mutable aliases. The x86-64 emitter checks builtin identity before lowering square root and absolute value directly.
* The [private arena](../../Squirrel3/squirrel/jit/sqjit_backend_x64_arena.inc) rewinds scratch allocations at a single outer loop header if no new object escapes. For small live graphs, [bounded copying](../../Squirrel3/squirrel/jit/sqjit_backend_x64_survivors.inc) preserves shared references and cycles. If the live graph is too large, the arena keeps its usual growth policy. This applies only to private offsets while the VM continues to use its existing object ownership rules.
* Optional doubles keep a separate tag, preserving signed zero, infinity and NaN. A fused null branch can read only the tag. Inlined calls name floating registers by physical frame offset. Array iteration can reuse a cursor when every reachable callee leaves storage stable. Any operation that could reallocate the array or its descriptor disables that shortcut.
* V8's [escape analysis](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/escape-analysis.cc#L604-L667) and [Maglev property tracking](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L5001-L5077) informed the experiments. A separate field-value cache helped the arm but slowed the sensor and spring cases in paired runs, so it was dropped. Gemini 4 Neon investigated assembly in a separate build. Its suggestions informed the shared floating literal pool, comparisons with nonzero finite constants, register use across dispatch, and spills confined to cold paths.

### Array receivers and long-lived state

Calling a function via an array element supplies the array as its receiver. The [x86-64 call planner](../../Squirrel3/squirrel/jit/sqjit_backend_x64_calls.cpp) can now inline a receiver-independent helper found on the closure root. At loop entry it checks the array, default delegate, root binding and leaf prototype. A changed receiver, shadowing delegate or replacement helper causes a guarded retry. The following figures compare the intermediate build and this change in **nanoseconds per event**.

| Application component | Before | After | Node after | SQGI speedup |
|---|---:|---:|---:|---:|
| `route_balanced` | 54.75 | 3.92 | 2.80 | 13.95× |
| `route_skewed` | 52.49 | 3.84 | 2.80 | 13.68× |
| `pricing_events` | 79.74 | 6.17 | 3.74 | 12.91× |
| `filter_stream` | 64.88 | 5.12 | 1.87 | 12.66× |
| `records_64` | 95.16 | 95.19 | 10.79 | 1.00× |
| `records_4096` | 108.58 | 107.86 | 7.22 | 1.01× |
| `word_count` | 74.22 | 74.64 | 20.81 | 0.99× |
| `graph_walk` | 3.24 | 3.24 | 2.80 | 1.00× |

The geometric mean across these eight components fell from 9.932× to 2.882× Node’s time at a threshold of 1,000. Before that change, lowering the compilation threshold from 1,000 to one still gave 10.48× Node's time for applications and 17.37× for persistent state. Trace diagnostics showed helper bodies running natively while their callers stayed in the VM. The updated build entered the routing, pricing and filter loops natively. Record updates and word counting still fell back.

The [persistent harness](../../benchmarks/persistent/harnesses/sqgi_persistent_runner.nut) keeps objects alive across calls. At 8,000 iterations the recorder rejected both outer callback loops and all eight step entry points. Some inner methods did run natively. The largest gaps include ECS particles (63.5× Node) and method chains (59.2×). Bitwise operations appear in several rejected paths. Timings alone do not establish how much any one rejected operation costs.

### Reproduction and verification

Run the following from the repository root with the corresponding Release builds. Use `--kernel-set steps --iterations 240000 --runs 7` in the Node comparison for the isolated long run. For the persistent suite use `--suite persistent --iterations 8000` in the application command.

```sh
python3 tools/run_sqgi_node_benchmarks.py --sqgi build-x64/sqgi \
  --kernel-set prior --iterations 80000 --warmups 8 --threshold 1000 \
  --runs 5 --cpu 2 --output /tmp/all-node.json
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --sqgi-baseline build-llvm/sqgi --cpp build-x64/sqgi_bench_cpp_kernels \
  --kernel-set steps --iterations 80000 --warmups 5 --threshold 1000 \
  --runs 6 --cpu 2 --output /tmp/steps.json
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --suite applications --iterations 80000 --warmups 5 --threshold 1000 \
  --runs 5 --cpu 2 --output /tmp/applications.json
```

The [arena fixtures](../../test/cpp/arena_lifetimes.nut) exercise long-running allocations, aliases, cycles, live arrays, nullable arithmetic, dynamic method targets, independent object fields and special floating-point values. [Direct native entry tests](../../test/cpp/test_sqjit_object_plan.cpp) compare with an interpreter VM, check unchanged outputs on guard failures and retry on valid inputs. The [leaf tests](../../test/cpp/test_sqjit_leaf.cpp) replace a root function and shadow it on the default delegate. The [benchmark tests](../../test/test_benchmark_kernels.py) require native execution of all ten enclosing kernels and direct traces for the nine eligible methods. The short calibration method is below the trace threshold.

At 4,099 base iterations, all 102 checksums agreed with the interpreter across x86-64, LLVM, Node, GJS, C++ and Python. The harness used one warmup per runtime and none for the reference interpreter. Integer checksums matched exactly. Floating checksums used a relative or absolute tolerance of `1e-10`.

All 182 x86-64 Release tests passed on Linux under Xvfb. The first headless run passed 181 tests and failed the legacy sqgipkg GTK smoke test because it could not open a display. Both backends also passed their JIT suites with AddressSanitizer and UndefinedBehaviorSanitizer. The handwritten backend passed 42 Release and 40 sanitizer tests. LLVM passed 48 in each build. Nine Win64 smoke tests passed under Wine and four AArch64 smoke tests passed under QEMU. The [coverage follow-up](jit-audit-2026-12-11.md#follow-up-on-the-handwritten-x86-64-backend) details the remaining gaps.

### Earlier eight-step baseline

This section records the earlier manifest. The command now selects ten cases.

The three new [stateful workloads](../../benchmarks/README.md#stateful-steps) expose a substantial performance gap even when the handwritten JIT executes the entry method directly. On the new cases, x86-64 took **6.58× to 28.47× Node's time**. Across all eight steps, it beat LLVM on three and Python on six. Node and C++ were faster on all eight.

These are warmed medians in **microseconds per step**, with lower values faster. The experiment used six rounds on CPU 2 of an i7-12700, fresh processes in rotating order, 80,000 steps per invocation, five full warmups and a JIT threshold of 1,000. SQGI used Release builds with 64-bit integers and doubles. Node was v26.14.0, Python was 3.12.2 and the C++ baseline used GCC 13.3.0. Some short timings varied substantially, especially Node's stereo and sensor cases. The [raw samples, ranges, checksums, build settings and diagnostics](../../demo/benchmarks/results/bytecode-jit-method-trees-2026-12-12.json) identify x86-64 as `sqgi` and LLVM as `sqgi_baseline`.

| Workload | x86-64 | LLVM | Node.js | C++ | Python | GJS |
|---|---:|---:|---:|---:|---:|---:|
| Spring ring | 0.47348 | 0.14011 | 0.05195 | 0.00461 | 1.83045 | 0.12152 |
| Kinematic arm | 0.25212 | 0.13610 | 0.03831 | 0.02832 | 1.39142 | 0.08246 |
| Parcel batches | 0.17365 | 0.03839 | 0.00610 | 0.00174 | 0.25834 | 0.01425 |
| Stereo dynamics | 0.13876 | 0.39771 | 0.00777 | 0.00394 | 0.82072 | 0.03184 |
| Brush history | 0.88244 | 0.15289 | 0.01468 | 0.00218 | 0.33804 | 0.01361 |
| Sensor bank | 0.14876 | 0.18965 | 0.00895 | 0.00512 | 0.38892 | 0.03976 |
| Tariff switch | 0.19896 | 0.03669 | 0.00193 | 0.00177 | 0.15152 | 0.00829 |
| Curve length | 0.45987 | 0.85179 | 0.19693 | 0.09536 | 12.63445 | 0.75887 |

Each timed checksum matched a separate interpreter run within the driver's tolerance. A separate single round at 4,099 base iterations and one warmup verified all 100 kernels against the interpreter on the same six runtimes. Only the eight steps received the six-round timing comparison.

In separate x86-64 diagnostic processes, each new method was called 480,513 times including the 513-call checksum and warmups. The direct native path completed 479,505 calls to `coupleNodes`, 479,513 to `stepPose` and 471,949 to `packBatch`. The last method recorded 7,513 guard failures. This makes changes of wrapping policy and batch completion worth profiling. The counters do not isolate the cost of guard failures, allocation, caller loops or dispatch.

```sh
python3 tools/run_runtime_benchmarks.py --sqgi build-x64/sqgi \
  --sqgi-baseline build-llvm/sqgi --cpp build-x64/sqgi_bench_cpp_kernels \
  --kernel-set steps --iterations 80000 --warmups 5 --threshold 1000 \
  --runs 6 --cpu 2 --output /tmp/sqgi-steps.json
```

### Method-tree regressions

The [CTest driver](../../test/cpp/test_sqjit_method_trees.cpp) runs [24 Squirrel cases](../../test/cpp/method_trees.nut) in fresh interpreter, JIT and instrumented JIT VMs. Each case makes 256 calls per phase, changing inputs or state and then returning to the initial input pattern. Each VM checks 18,432 checkpoints against explicit expectations. Both JIT runs also compare the scalar tags and bits with the interpreter. Identity checks compare objects within one VM.

| Cases | Behavior checked |
|---|---|
| N01–N05 | Nested return values, live caller locals, receiver binding, repeated calls and conditional calls |
| T01–T06 | Short-lived and chained objects, returned instances, strong and weak owners, shared and independent results |
| S01–S06 | Accumulation, external inputs, threshold crossings, field replacement, changing aliases and exactly-once writes |
| L01–L06 | Depth, breadth, balanced call trees, shared helpers, temporary subtrees and ordered state updates |
| I01 | A pipeline with persistent state, retained results, alternative branches and two caller frame sizes |

The final 32 calls of every phase must run natively on x86-64, ARM64 and LLVM. Both handwritten backends require direct execution of a method trace. LLVM permits direct or frame execution. N05, S03, S05, S06 and I01 also require a guard failure on each handwritten backend at the first transition. The intermediate calls may run in the interpreter. The test does not infer full native coverage from matching output.

In the original x86-64 study, all JIT-labelled CTests passed in Linux Release (42 x86-64, 48 LLVM) and ASan/UBSan builds (40 x86-64, 48 LLVM). The 24 cases also passed in Win64 under Wine. AArch64 under QEMU passed the value checks with no successful native entry observed for these methods. The [ARM64 emitter](../../Squirrel3/squirrel/jit/sqjit_backend_aarch64_trace_emit.inc) added in 0.3.11 now passes the same direct execution checks under QEMU.

GCC coverage for the 40 JIT-labelled tests in a separate x86-64 Debug build reached **1,168 / 1,212 executable lines (96.4%)** in the three method-trace files. The new method-tree test alone covered 774 lines. The combined count includes 308 / 328 runtime lines, 648 / 672 recorder lines and 212 / 212 emitter lines. The 44 uncovered lines include diagnostic, rejection, final-release and allocation-failure paths. These counts do not measure branches in emitted machine code.

## Tracing nested methods

### Why a larger compilation unit helped

The earlier build accelerated individual constructors and arithmetic methods. Profiling still showed frequent returns to the VM between those methods. A value such as the result of a vector addition could live for just one call, yet still require an allocation and multiple reference-count updates. Compiling the enclosing method makes these lifetimes visible.

The design draws on [V8 escape analysis for virtual objects](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/escape-analysis.cc#L604-L667) and [Maglev field loads](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L3750-L3789). The source study used V8 12.4.254.21. The benchmark ran the V8 14.6 build shipped with Node 26.14.0.

1. The [recorder](../../Squirrel3/squirrel/jit/sqjit_trace_record.inc) follows a bounded path through ordinary instance methods, nested calls, constructors, arithmetic metamethods, array iteration and selected built-ins. It tracks fields of virtual objects, forwards reads after writes and records the branch outcomes to check. It never invokes arbitrary script functions during compilation.
2. The [x86-64 emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_trace_emit.inc) shares repeated numeric expressions, discards unused results and keeps live values in volatile XMM registers. SSE2 operations preserve operand order. Comparisons respect Squirrel's different signed-zero rules for equality and ordering.
3. The [runtime](../../Squirrel3/squirrel/jit/sqjit_method_trace.cpp) validates classes, aliases, native bindings, captured values, member-cache owners and the caller's storage window. A failed check returns to bytecode before publishing any writes. On success the runtime creates escaping objects, preserves their aliases, publishes final fields and restores the caller-visible slots. Release hooks, weak references and other owners can prevent storage reuse.
4. A fully overwritten scalar instance can supply storage for its replacement when the old reference is unique, its identity cannot escape and the class matches. The ordinary allocation path remains available when an owner is shared. Reference counting stays enabled.

The fallback accepts at most 50,000 recorded instructions and 32 levels of inlining. Alternative paths are bounded to eight installed versions and fourteen attempts per method. Dynamic changes to branches, integer values, collection lengths or callees can cause replay. Debug hooks, active write logs, unsupported native code and unsafe final releases also force ordinary VM execution. Cold compilation and unstable control flow are separate costs from the steady-state result.

### Routing and filtering checks

A first implementation slowed calls in the routing and filtering controls. The revised VM transfers the owned result with a swap, keeps the call-window checks inline and avoids resetting an already-clear guard counter. Measured time ratios below use the previous instance-return binary as the denominator. A ratio below one means less time. Both execution orders contributed the same number of samples on CPU 2.

| Control | Base iterations | Paired runs | Geometric mean of median time ratios |
|---|---:|---:|---:|
| 92 kernels | 80,000 | 10 | 1.0067× |
| 8 applications | 240,000 | 14 | 0.9722× |

The aggregate change was small for the kernels, with **0.7% more time**, and favorable for the applications, with **2.8% less time**. The largest kernel slowdown, 4.2% on `array_read`, did not repeat in isolation. At 320,000 iterations the two builds had identical reported medians in nine pairs per order. These comparisons include timing noise.

The [object-plan tests](../../test/cpp/test_sqjit_object_plan.cpp) require successful direct x86-64 execution for separate mixer, palette and ledger programs. They cover shared and weak owners, partial reuse failure, alias changes, class and global replacement, a changed capture, cache reset, signed zero, data-dependent loops and replay after an assertion or division error. The tests run with the JIT disabled and enabled. The control checksums were verified against fresh interpreter runs. The measurements used `tools/run_execution_benchmarks.py` with threshold 1,000, seed 17, five pairs per order for the default kernel set and seven per order for `--suite applications`.

The [generated arithmetic test](../../test/test_jit_method_traces.py) builds 64 methods with a fixed random seed, repeated operands and 65 live numeric values per method. It requires a direct native hit for every method and checks 2,560 return values and mutation counts against the interpreter with diagnostics on and off. Run it with `ctest --test-dir build-AUTO -R sqgi_test_jit_method_traces --output-on-failure`.

Running `sqgi_test_cpp_sqjit_object_plan` alone under gcov gave line coverage of **1,152 / 1,212 (95.0%)** across the three new files. The recorder covered 635 / 672, the emitter 212 / 212, and the runtime 305 / 328. This is source-line coverage of the C++ implementation. It leaves gaps in defensive rejection, diagnostics and allocation failure handling. It gives no exhaustive guarantee about emitted machine-code branches. [Per-line counts, control samples and checksums](../../demo/benchmarks/results/bytecode-jit-x64-trace-controls-2026-12-12.json)

## Methods that return instances

### Implementation

[V8 Maglev's constructor reduction](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L8175-L8255) checks the target before specializing allocation and calling a known function. SQGI has an additional constraint. A method can return a real, mutable, reference-counted instance to an interpreted caller. The private object arena requires a scalar result.

* The VM now heats constructor calls after `StartCall` has installed the receiver and expanded defaults. The [initializer](../../Squirrel3/squirrel/jit/sqjit_backend_x64_initializer.inc) follows a forward path selected by scalar tags and validates numeric conversions against the live delegate. It checks class lookups even when the left operand of `instanceof` is known to be scalar. Replacing the right operand with a non-class must still raise. The plan publishes the fields, VM temporary and live caller slots, preserving the receiver on a void return.
* The [method compiler](../../Squirrel3/squirrel/jit/sqjit_backend_x64_factory.inc) checks the observed classes, field tags, integer branch inputs and constructor binding, emits x86-64 floating-point arithmetic and calls the ordinary instance allocator. It can inline a two-parameter forwarding method. Weak identities validate mutable methods and classes. Root lookup checks the receiver, `_get`, default delegate and closure root. A replaced binding, an observable last release or an unsafe stack window returns to bytecode before the first write.
* The current method path requires a constructor with a verified numeric conversion that leaves a known VM temporary. Loops, arbitrary constructor side effects and unproven reference-valued intermediates stay on other paths. A separate [class fix](../../Squirrel3/squirrel/sqclass.cpp) invalidates the scalar default flag when static replacement adds a reference to a locked class. Reusing an instance must retain that reference.

### Regression checks

The [object-plan test](../../test/cpp/test_sqjit_object_plan.cpp) checks native entry, fresh identity, defaults, integer dispatch, arithmetic, changed field types, class and constructor replacement, captured classes, numeric delegate effects, debugging and instance reuse. A fresh Debug build with GCC `--coverage -fprofile-update=atomic` and that test alone covered **209/209** executable lines in the initializer and **287/287** in the method compiler. `gcov -jbt` recorded **755/1,212** taken branch outcomes, including compiler-generated edges. The line counts cover the two new files only. They do not measure the emitted machine code.

On CPU 2, two five-pair comparisons at 80,000 iterations reversed the starting binary between rounds. Pooling samples per kernel before dividing medians gave **1.007×** the previous build's time across the unchanged 92 kernels. The separate rounds measured 1.010× and 1.003×. The eight application controls at 240,000 iterations took **0.965×** previous time over two seven-pair rounds. Every checksum and iteration count matched the interpreter. [Samples, coverage and hashes](../../demo/benchmarks/results/bytecode-jit-x64-instance-controls-2026-12-12.json)

`template_render` took 5.4% longer in nine isolated pairs at 320,000 iterations and 5.8% longer in eleven pairs with reversed order. `string_case_ascii` took 4.5% longer in the first isolated run, 0.3% longer with reversed order and 4.1% longer at 960,000 iterations. Both are worth profiling separately.

## Mixed numeric arrays and temporary queues

Across the unchanged 92 kernels the handwritten backend took **0.971× Node/V8's time** and **0.674× LLVM bytecode time**. It won 39 of 92 against V8. The median kernel took 1.176× V8's time, so the geometric mean reflects some large wins. [Samples, interpreter checksums, warmup, traces and hashes](../../demo/benchmarks/results/bytecode-jit-x64-numeric-arrays-2026-12-12.json)

| Kernels | New / previous x86-64 | New / V8 | Wins vs V8 | New / LLVM | Wins vs LLVM |
|---|---:|---:|---:|---:|---:|
| Original 76 | 0.985× | 0.953× | 34/76 | 0.827× | 37/76 |
| Added 16 | 0.705× | 1.062× | 5/16 | 0.254× | 13/16 |
| All 92 | 0.930× | 0.971× | 39/92 | 0.674× | 50/92 |

Each ratio is an equal-weight geometric mean of per-kernel time ratios. Lower is better. The two five-pair V8 rounds measured 0.969× and 0.973× overall. We pooled the ten observations per engine and kernel before dividing medians. The 16 added kernels measured 0.976× V8's time when run alone, so process history matters. The largest remaining gaps in the full run were word indexing (3.25×), entity simulation (2.82×) and math intrinsics (2.80×). Fifteen of the 16 extended functions returned natively. Only a loop ran natively for word indexing.

### Longer isolated runs

| Isolated kernel | Previous x86-64 | New x86-64 | Speedup | New x86-64 / Node |
|---|---:|---:|---:|---:|
| `mixed_samples` | 89.125 ns | 4.747 ns | 18.78× | 0.579× |
| `sheet_recalc` | 1,438.619 ns | 44.166 ns | 32.57× | 0.791× |
| `sparse_matvec` | 25.013 ns | 17.012 ns | 1.47× | 2.387× |

These medians are per iteration from nine alternating pairs at 320,000 iterations on CPU 8. Node ratios come from separate pairs. At 80,000 iterations the spreadsheet took 316.787 ns before and 44.425 ns after in isolation (7.13×). Its previous cost varied with process history, reaching 201.375 ns in the full suite. The much larger gain at 320,000 includes avoiding a fallback. At 131,069 iterations both builds returned natively. At 131,070, growing the descriptor table exceeded the arena's 64 MiB spill budget. The old build replayed the entire function in the interpreter. The new one reuses the queue and stays native.

### Native code and limits

V8's Maglev distinguishes [exact and lossy numeric conversions](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L1551-L1582) and [array element representations](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L4562-L4591). The reference source is version 12.4.254.21. The timed runtime was Node 26.14.0 with V8 14.6.202.34-node.58.

* A private mixed array stores a separate type word beside each 64-bit payload. Only mixed arrays pay this extra space cost. Control-flow joins retain the actual tag. Integer pairs add, subtract and multiply as integers. A floating operand triggers conversion. Null arithmetic replays in the VM. This first implementation requires fixed-size, nonescaping arrays created with `array(count, fill)`. Iteration with `foreach`, resizing, compound updates and ambiguous array aliases use existing paths.
* An array descriptor can stay at a fixed address while the buffer grows. The compiler tracks all possible receivers of append and pop, reloads mutable lengths and data pointers, and emits an inline append when capacity permits. A single loop-local array can reuse its storage when no alias outlives the iteration and no inner backedge can allocate it twice. Tests cover growth past inline capacity, aliasing, and retaining the previous iteration's array.
* Floating-point accumulators can stay in registers across a loop whose header computes the bound before comparing. Carrying too many values slowed `ray_sphere` and `biquad_dsp` in a trial build. The extension now applies to at most two live floats. Nine longer pairs measured 1.001× and 0.995× the previous build's times. `spatial_grid` was 2.3% slower in the same check.

### Warmup

Median milliseconds per 320,000-iteration invocation across five fresh processes on CPU 8. Compiler time covers six invocations in separate instrumented runs. Long first calls still include interpreter work before native entry.

| Kernel | Backend | First call | Sixth call | Compiler time |
|---|---|---:|---:|---:|
| Mixed samples | x86-64 | 29.453 | 1.413 | 0.234 |
| Mixed samples | LLVM | 30.393 | 12.644 | 6.670 |
| Spreadsheet | x86-64 | 464.261 | 14.121 | 0.358 |
| Spreadsheet | LLVM | 494.000 | 14.380 | 8.486 |
| Sparse matrix | x86-64 | 12.363 | 5.817 | 0.205 |
| Sparse matrix | LLVM | 131.232 | 102.292 | 13.388 |

### Controls and verification

The full runs used 80,000 base iterations, five warmups and threshold 1,000. We used [the benchmark drivers](../../benchmarks/README.md) with Node on CPU 4, LLVM on CPU 6 and the previous [closure build](#closure-pipelines-and-higher-order-calls) on CPU 2. Runs on different cores overlapped. Both SQGI comparisons used five pairs. The other 89 kernels, excluding the three in the isolated table, took 0.980× their previous time.

Against the closure build the eight application workloads took 0.993× at 240,000 iterations and 0.998× at 480,000 (seven pairs each). A nine-pair repeat on CPU 8 measured 1.001×. Against the older build before the closure work, the same nine-pair comparison measured 1.024× overall, with balanced and skewed routing still 5.4% and 5.9% slower. The helper `route_step` runs natively while `route_events` stays interpreted.

All 180 Release tests passed, including 40 JIT tests. The 47 LLVM JIT tests, eight Windows x64 checks under Wine and three AArch64 checks under QEMU passed. A concurrent sanitizer run hit the 30-second object-plan test timeout. The serial rerun passed all 38 tests, including that test in 17.65 seconds. The direct native tests check precision above 2⁵³, fractional branches, missing values, guard failures and the spreadsheet cutoff. At thresholds 1 and 1,000, 16,384 generated result pairs matched the interpreter on x86-64, LLVM and the sanitized build. The result JSON includes the generator and checksums.

## Closure pipelines and higher-order calls

Both closure workloads that previously fell back now return from native x86-64 code. In nine isolated pairs at 320,000 iterations, the pipeline ran **83.4× faster** than the [previous x86-64 build](#private-records-and-array-updates) and map/reduce ran **34.3× faster**. All four closure kernels beat V8 in these runs. [Timings, checksums, trace excerpts and source hashes](../../demo/benchmarks/results/bytecode-jit-x64-closures-2026-12-12.json)

| Isolated kernel | Previous x86-64 | New x86-64 | New x86-64 / V8 |
|---|---:|---:|---:|
| `closure_pipeline` | 297.778 ns | 3.572 ns | 0.360× |
| `closure_map_reduce` | 69.416 ns | 2.022 ns | 0.202× |
| `closure_event_bus` | 6.022 ns | 6.059 ns | 0.822× |
| `closure_stateful_prng` | 2.016 ns | 2.016 ns | 0.277× |

Times are per iteration from the old/new pairs. The V8 column uses separate pairs on the same CPU. The 320k runs help account for the wide spread in V8 timings for these two workloads at 80k. The table below uses only full-suite observations.

| Workloads | New / previous x86-64 | x86-64 / V8 | Wins vs V8 | x86-64 / LLVM | Wins vs LLVM |
|---|---:|---:|---:|---:|---:|
| Original 76 | 0.951× | 0.978× | 33/76 | 0.838× | 38/76 |
| Added 16 | 0.763× | 1.490× | 3/16 | 0.355× | 13/16 |
| All 92 | 0.915× | 1.052× | 36/92 | 0.722× | 51/92 |

The ratios compare elapsed times, so lower is better. The two five-pair V8 rounds measured 1.051× and 1.042× overall. Pooling all ten samples per engine and kernel before dividing medians gives **1.052× V8’s time**, down from 1.104×. Each of the 92 kernels contributes equally to the geometric mean. The median kernel took 1.205× V8’s time. The LLVM and previous-build comparisons used five pairs each. A separate five-pair run of just the 16 additions took 1.486× V8’s time.

The two large closure gains account for most of the change. The median kernel took 0.997× the previous build’s time. Across the eight application controls, the new build took 1.020× the previous time at 240,000 iterations and 1.014× at 480,000. A nine-pair repeat at 480,000 on CPU 8 measured 1.013×. The two routing cases were about 5% slower on that repeat. Both builds ran `route_step` natively and interpreted `route_events`. The reason for this regression remains open.

With the two improved closure kernels excluded, the geometric mean for the other 90 kernels was 0.997× the previous build. A 14% slowdown for `oo_bst_dynamic` in the suite did not recur in nine longer pairs (0.946×). String operations proved sensitive to code layout during this work. The new build moves scratch page management out of the common allocation path and aligns the byte search helper on GCC and Clang. In the longer pairs, INI parsing took 1.003× the previous time, slice/search 0.994× and ASCII case conversion 1.031×.

The pipeline brings the trace for the 16 additions to **14 native functions**, up from 13. Only a loop ran natively in `word_freq_index`. Neither a function nor a loop did in `mixed_samples`, which is now the largest gap at 5.86× V8’s time. The next largest is `sheet_recalc` at 3.92×.

### How the speedups work

V8’s [inlining heuristic for newly created closures](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-inlining-heuristic.cc#L126-L147) can identify shared bytecode across distinct closure instances. SQGI can also prove that some instances stay private for their entire lifetime. Its pipeline optimization keeps separate storage for each callback’s captured variables and expands a single straight-line `foreach` over up to eight callbacks. A replacement checks the full-width index and changes only the selected callback’s cells. If a saved reference could observe the old callback, this optimization declines the function.

For map/reduce, the inliner expands the higher-order helper while keeping the factory calls available for closure analysis. It guards the identities of both root bindings. The compiler can then move an invariant callback choice out of a short, fixed-trip integer loop. It evaluates each branch symbolically as a scale and offset applied to one input. Only a single live result may leave the loop. Variable trip counts, floating point, unsupported control flow and observable state changes keep the ordinary execution path.

### First call and compiler time

These are median milliseconds across five fresh processes per engine for one kernel at 320,000 iterations. The compiler totals come from separate instrumented runs over six calls. The first call still includes interpreter execution before the whole function becomes hot.

| Kernel | Backend | First call | Sixth call | Compiler time across six calls |
|---|---|---:|---:|---:|
| `closure_pipeline` | x86-64 | 91.462 | 1.122 | 0.254 |
| `closure_pipeline` | LLVM | 87.704 | 30.711 | 15.142 |
| `closure_map_reduce` | x86-64 | 22.108 | 0.643 | 0.237 |
| `closure_map_reduce` | LLVM | 24.902 | 12.257 | 11.016 |

The pipeline’s first x86-64 call took slightly longer than LLVM’s. Most of that first call runs before the native function is ready. Its speedup appears on the following calls. The compiler totals include unsuccessful compilation attempts.

### Correctness checks

The previous x86-64 and LLVM binaries both accepted an invalid environment in `function[env](x)` when the body ignored its receiver. The VM raises an error during creation. Both backends now preserve that check. [Binding regressions](../../test/test_exception_closures.nut) exercise direct closures, nested factories, array callbacks, reductions and valid receiver access. [Native entry tests](../../test/cpp/test_sqjit_object_plan.cpp) check replacement boundaries, aliases, ignored results, helper rebinding, integer wraparound and callbacks with mutable state.

The x86-64 release suite passed 180/180 tests. The JIT suites passed on x86-64 (40/40), LLVM (47/47) and x86-64 with ASan and UBSan (38/38). Eight Win64 probes passed under Wine and three AArch64 probes passed under QEMU.

All timed checksums agreed with the interpreter. All 92 kernels also agreed at threshold 1. In a separate comparison, 16 pipelines and 16 reductions produced 32,768 results matching the interpreter on x86-64, LLVM and the sanitizer build at thresholds 1 and 1,000. The JSON includes the generator and result digest. Each of the 32 functions ran natively on x86-64 at threshold 1.

### Running the closure comparisons

Use the [full-suite commands](#reproduction) and the [previous-build and application commands](#verification-and-reproduction) with the new executables. Full comparisons shared the same host and ran concurrently on separate cores, with some overlap with tests. The isolated closure and warmup commands used CPU 8. Use the same old/new command with the individual control names in the results file to repeat those comparisons.

```sh
python3 tools/run_execution_benchmarks.py --baseline "$BEFORE" --candidate "$X64" --suite applications --iterations 480000 --runs 9 --threshold 1000 --cpu 8 --output apps-repeat.json
for k in closure_pipeline closure_map_reduce closure_event_bus closure_stateful_prng; do
  python3 tools/run_execution_benchmarks.py --baseline "$BEFORE" --candidate "$X64" --case "$k" --iterations 320000 --runs 9 --threshold 1000 --cpu 8 --output "$k-before.json"
  python3 tools/run_sqgi_node_benchmarks.py --sqgi "$X64" --case "$k" --iterations 320000 --runs 9 --threshold 1000 --cpu 8 --output "$k-node.json"
  SQGI_JIT=1 SQGI_JIT_TRACE=1 SQGI_JIT_THRESHOLD=1000 "$X64" benchmarks/harnesses/sqgi_runner.nut --bench --case="$k" --iterations=320000 --warmups=5
done
for k in closure_pipeline closure_map_reduce; do
  python3 tools/run_jit_warmup.py --x64 "$X64" --llvm "$LLVM" --case "$k" --iterations 320000 --passes 6 --runs 5 --threshold 1000 --cpu 8 --output "$k-warmup.json"
done
```

## Private records and array updates

The handwritten backend took **15.1% less time** than the [previous x86-64 build](#expanded-92-kernel-suite) across the same 92 kernels. Its gap to V8 narrowed from 29.8% to **10.4%**. Five newly native functions account for most of the improvement. The median kernel used 1.2% less time than the previous build. The eight application controls changed by less than 0.2% on geometric mean at both input sizes.

| Workloads in the full run | New / previous x86-64 | x86-64 / V8 | Wins vs V8 | x86-64 / LLVM | Wins vs LLVM |
|---|---:|---:|---:|---:|---:|
| Original 76 | 0.988× | 0.989× | 32/76 | 0.878× | 36/76 |
| Added 16 | 0.413× | 1.865× | 2/16 | 0.469× | 12/16 |
| All 92 | 0.849× | 1.104× | 34/92 | 0.787× | 48/92 |

Each column uses its own paired comparison. Lower time ratios are better. The two V8 rounds measured 1.104× and 1.132× overall. The table pools ten samples per engine and kernel before dividing medians and taking the equal-weight geometric mean. The median kernel took 1.220× V8’s time. The previous-build and LLVM comparisons used five pairs each. Running the 16 additions alone gave 2.022× V8’s time. [Samples, checksums, hashes, traces and warmup data](../../demo/benchmarks/results/bytecode-jit-x64-private-records-2026-12-12.json)

### Five functions that now run natively

| Kernel | Speedup over previous x86-64 | New time / V8 | What changed |
|---|---:|---:|---|
| `record_shapes` | 30.36× | 0.20× | Literal field offsets and a presence bitmap |
| `undo_history` | 29.06× | 1.86× | Integer fields and nullable links in the same record |
| `path_normalize` | 13.70× | 1.31× | Guarded array pop and reuse of temporary arrays and text |
| `window_distinct` | 11.65× | 1.15× | Checked integer updates in a fixed-size array |
| `spatial_grid` | 7.70× | 1.29× | Compact private records in a growable arena |

The [V8 field load analysis](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/load-elimination.cc#L931-L994) checks the offset and representation of a field before reusing knowledge about it. SQGI can assign a common layout to private tables when every accessed name is known and there are at most 32 fields. Each field has a presence bit so a missing slot stays distinct from zero or null. Handles are offsets that survive arena growth. Computed keys, iteration and deletion disable this layout. Guards send missing reads, invalid assignments, out-of-range updates and empty pops back to the VM.

The string allocator now reserves a header and its bytes together. Nine paired runs at 320,000 base iterations showed 10.0% less time for ASCII case conversion and 8.2% less for string construction. The three largest apparent slowdowns in the full run were about 4%. At 320,000 iterations, `heat_stencil`, `oo_method_loop` and `nbody_step` measured 0.980×, 0.990× and 1.007× the previous build.

### Remaining gaps

A separate trace recorded **13 of 16** native functions, up from eight. Only a loop ran natively in `word_freq_index` (3.33× V8). Neither a loop nor a function ran natively in `mixed_samples` (5.62×) or `closure_pipeline` (11.82×). V8’s closure timings varied between 0.0096 and 0.0824 μs per iteration in the full comparison. Nine longer pairs running just that kernel measured **29.27×** V8’s time. The previous-build comparison showed only a 1.9% improvement on that kernel. Closures remain the largest opportunity. Among native functions, `sheet_recalc` took 3.79× V8’s time and 4.02× LLVM’s.

### Warmup on the 16 additions

| Median of five fresh processes | x86-64 | LLVM |
|---|---:|---:|
| First pass through all 16 | 472.23 ms | 681.63 ms |
| Sixth pass | 113.63 ms | 206.33 ms |
| Compiler time during the first pass | 0.59 ms | 37.42 ms |
| Compiler time across all six passes | 1.82 ms | 137.49 ms |

Pass times sum the timed calls, giving longer kernels more weight. Separate processes measured compiler time with tracing enabled. The first pass includes work done by the interpreter before native execution begins. Compiler time alone explains only part of the warmup cost.

### Verification and reproduction

All timed checksums matched the interpreter. All 92 also passed at JIT threshold 1. The [object plan tests](../../test/cpp/test_sqjit_object_plan.cpp) require direct native returns for the five functions, including zero and one iteration, 65,537 iterations of `spatial_grid` and 300,000 of `path_normalize`. Probes cover prefix and postfix results, aliases, array bounds, delegate replacement, presence checks, relocation and views retained across iterations. Another 32,768 inputs matched the interpreter on both JITs at thresholds 1 and 1,000.

Use the [full-suite commands below](#reproduction) with the new binaries and CPU 8 for the isolated 16. The host, 80,000 base iterations, threshold of 1,000 and five warmups were unchanged. The previous x86-64 binary matches the hash from the expanded-suite run. LLVM was rebuilt. Comparisons and some validation jobs overlapped on different cores, so small differences deserve caution. The additional comparisons used these commands.

```sh
python3 tools/run_execution_benchmarks.py --baseline "$BEFORE" --candidate "$X64" --cpu 2 --runs 5 --iterations 80000 --threshold 1000 --output before.json
for n in 240000 480000; do
  python3 tools/run_execution_benchmarks.py --suite applications --baseline "$BEFORE" --candidate "$X64" --cpu 2 --runs 7 --iterations "$n" --threshold 1000 --output "apps-$n.json"
done
python3 tools/run_jit_warmup.py --x64 "$X64" --llvm "$LLVM" --kernel-set extended --cpu 4 --runs 5 --iterations 80000 --threshold 1000 --passes 6 --output warmup.json
python3 tools/run_sqgi_node_benchmarks.py --sqgi "$X64" --case closure_pipeline --cpu 4 --runs 9 --iterations 320000 --threshold 1000 --output closure.json
for k in string_case_ascii string_concat_build path_normalize heat_stencil oo_method_loop nbody_step; do
  cpu=4
  case "$k" in heat_stencil|oo_method_loop|nbody_step) cpu=6 ;; esac
  python3 tools/run_execution_benchmarks.py --baseline "$BEFORE" --candidate "$X64" --case "$k" --cpu "$cpu" --runs 9 --iterations 320000 --threshold 1000 --output "$k.json"
done
```

## Expanded 92-kernel suite

At 80,000 base iterations the handwritten x86-64 backend used **1.298× V8’s time** on the expanded suite. The original 76 remained close to parity. The [16 additions](../../benchmarks/README.md#extended-cases) expose larger gaps on workloads with dynamic records, allocation, callbacks and mixed numeric types. The same SQGI executables ran both sets in each process. [Samples, checksums, hashes and trace excerpts](../../demo/benchmarks/results/bytecode-jit-x64-expanded-2026-12-12.json)

| Workloads in the full run | x86-64 / V8 time | x86-64 wins | x86-64 / LLVM time | x86-64 wins |
|---|---:|---:|---:|---:|
| Original 76 | 0.996× | 32/76 | 0.884× | 36/76 |
| Added 16 | 4.573× | 1/16 | 1.136× | 7/16 |
| All 92 | 1.298× | 33/92 | 0.923× | 43/92 |

The two five-pair V8 rounds measured 1.321× and 1.290× across all 92. The table pools the ten observations per engine and kernel before taking medians. The LLVM comparison used five pairs. For each comparison we divided the two medians for each kernel and took the geometric mean of those ratios. Lower is better. The median kernel took 1.266× V8’s time. Changing the mix changes the conclusion about parity. A real application can weight these operations very differently.

### Where the time goes

| Added workload | x86-64 / V8 time | x86-64 / LLVM time | x86-64 native execution observed |
|---|---:|---:|---|
| `undo_history` | 49.76× | 1.67× | Neither |
| `closure_pipeline` | 23.81× | 2.61× | Neither |
| `path_normalize` | 17.61× | 1.66× | Neither |
| `window_distinct` | 14.09× | 0.93× | Neither |
| `spatial_grid` | 9.85× | 1.59× | Neither |
| `record_shapes` | 5.89× | 2.85× | Neither |
| `mixed_samples` | 5.84× | 0.65× | Neither |
| `sheet_recalc` | 3.83× | 4.39× | Function |
| `sparse_matvec` | 3.46× | 0.08× | Function |
| `word_freq_index` | 3.18× | 1.35× | Loop only |
| `heat_stencil` | 2.72× | 0.88× | Function |
| `timer_heap` | 1.71× | 1.27× | Function |
| `union_find` | 1.56× | 1.19× | Function |
| `varint_delta` | 1.16× | 0.88× | Function |
| `csv_quoted` | 1.15× | 0.70× | Function |
| `pointer_chase` | 0.89× | 1.00× | Function |

Ratios come from the full runs. A separate five-pair comparison running only the 16 additions measured 4.814× V8’s time with 1/16 x86-64 wins. These samples stay separate because earlier workloads can affect compiler and allocator state.

Tracing was off during measurement. An additional run of the 16 cases with the same iteration and warmup settings recorded successful native execution of eight kernel functions on x86-64 and 14 on LLVM. A function entry can still hit guards or call the interpreter. “Loop only” means a loop ran natively inside an interpreted function. “Neither” means neither kind of execution appeared in the trace. The seven largest gaps to V8 were all in this last group. In particular, the x86-64 trace shows no native function or loop execution in `undo_history`, `path_normalize` or `window_distinct`. Node recorded TurboFan optimization for all three. This identifies candidates for further work without assigning the whole timing gap to fallback.

### Reproduction

The host was an i7-12700 running Linux with Node v26.14.0 and V8 14.6.202.34-node.58. The Node pairs ran on CPU 4 and the LLVM pairs on CPU 6, with overlapping runs. Each pair used fresh processes in alternating order. Both processes in a pair used the same core in turn. Each kernel received five warmups. Input construction inside the kernel counts toward its time. The commands below run the comparisons sequentially. For the same overlap, start the LLVM comparison on CPU 6 while the Node rounds run on CPU 4.

```sh
for round in 1 2; do
  python3 tools/run_sqgi_node_benchmarks.py --sqgi "$X64" --kernel-set all --cpu 4 --runs 5 --iterations 80000 --threshold 1000 --output "v8-$round.json"
done
python3 tools/run_execution_benchmarks.py --baseline "$LLVM" --candidate "$X64" --kernel-set all --cpu 6 --runs 5 --iterations 80000 --threshold 1000 --output llvm.json
python3 tools/run_sqgi_node_benchmarks.py --sqgi "$X64" --kernel-set extended --cpu 4 --runs 5 --iterations 80000 --threshold 1000 --output added.json
SQGI_JIT=1 SQGI_JIT_TRACE=1 SQGI_JIT_THRESHOLD=1000 "$X64" benchmarks/harnesses/sqgi_runner.nut --bench --kernel-set=extended --iterations=80000 --warmups=5
```

All timed checksums matched a separate SQGI interpreter run. SQGI with each backend, Node, GJS, Python and C++ also agreed with the interpreter across all 92 at 4,099 base iterations and on the 16 additions at 80,000. JIT-labelled CTests passed on x86-64 (40/40) and LLVM (47/47).

For earlier 76-kernel measurements below, add `--kernel-set core` to the kernel commands. The default now runs 92.

## Receiver addresses and indexed fields

At 24,000 base iterations the handwritten x86-64 JIT took **0.889× Node/V8’s time** and **0.795× LLVM’s time** across all 76 kernels. [The previous build](#hot-loops-and-private-array-storage) measured 0.919× and 0.827×. The biggest change was `oo_method_loop`. It improved **2.29×** against the previous x86-64 executable. The gap to V8 fell from 4.89× to **2.11×**. [Measurements, input hashes, code changes and native traces](../../demo/benchmarks/results/bytecode-jit-x64-arena-fields-2026-12-12.json)

### Steady-state comparison

The ratios divide x86-64 time by the other engine’s time. Lower is better. For each engine and kernel, the combined column takes the median of all measured times before division. The geometric mean gives each kernel equal weight.

| Reference | Round 1 | Round 2 | Separate check | Combined | x86-64 wins | Median kernel ratio |
|---|---:|---:|---:|---:|---:|---:|
| Node/V8 at 24k | 0.889× | 0.860× | 0.871× | **0.889×** | 37/76 | 1.044× |
| LLVM at 24k | 0.794× | 0.793× | 0.789× | **0.795×** | 40/76 | 0.981× |
| Node/V8 at 8k | 0.764× | 0.528× | 0.699× | **0.723×** | 44/76 | 0.905× |
| LLVM at 8k | 0.676× | 0.881× | 0.687× | **0.682×** | 42/76 | 0.959× |

At 24k, the first two rounds used five alternating pairs each. With other validation and benchmark jobs finished, the separate check added ten V8 and five LLVM pairs. At 8k, the first two rounds used three pairs each. The second 8k round overlapped builds and tests on other cores and differed substantially from the first, so we ran six additional pairs per reference. The table retains every sample. The longer 24k runs are the primary comparison.

At 24k, x86-64 beat both engines on 20 kernels. Node won 39 individual comparisons. The x86-64 wins in `delegate_proxy_props`, `oo_dynamic_ast` and `generator_stream` carry considerable weight. Removing just those three would put the remaining 73 at 1.001× V8 time. The full-suite ratio includes them.

### Longer runs

Both repository drivers default to 80,000 base iterations. We ran another five alternating pairs per engine at that size, with the same five warmups and threshold of 1,000. The Node comparison ran on CPU 4 and the LLVM comparison ran concurrently on CPU 6. Each engine pair shared a core. These samples are separate from the 24k and 8k results.

| Reference at 80k | x86-64 time / reference | x86-64 wins | Median kernel ratio | Range across pairs |
|---|---:|---:|---:|---:|
| Node/V8 | **0.978×** | 32/76 | 1.063× | 0.940–0.967× |
| LLVM | **0.875×** | 37/76 | 1.029× | 0.855–0.886× |

At 80k, V8 won 44 kernels. The largest gap was `closure_map_reduce` at 6.80× V8 time. In a separate trace, SQGI recorded 479,258 successful direct calls to `apply_sum16`. The enclosing function failed to compile because of an unsupported callee or receiver. Node reported TurboFan optimization for both functions. The trace identifies a candidate for follow-up. It does not isolate how much time each decision costs.

### What changed in the generated code

The [V8 load elimination pass](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/load-elimination.cc#L931-L994) checks whether a prior field access has a compatible representation. Its [loop analysis](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/load-elimination.cc#L1285-L1365) discards facts that a store could invalidate. The source study used V8 12.4.254.21. The measured runtime was Node v26.14.0 with V8 14.6.202.34-node.58.

The [SQGI arena emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_arena.inc) already inlined the solver method. Disassembly showed it still resolved the receiver and its array three times per iteration. The new code keeps the receiver address in R10 and the array length and data pointer in R9 and R11. The solver’s inner loop shrank from 89 machine instructions to 49, including its backedge. Stack-frame references fell from 25 to 8. All three bounds checks remain. Calls, backing storage growth, writes through aliases and control-flow joins invalidate cached addresses. A straight-line loop in an inlined leaf method can retain an already checked address when the compiler proves all incoming paths agree.

The emitter also skips redundant stores of field keys, comparison bounds and unused postfix results. It loads floating-point fields and array elements directly into XMM registers. The [register cache](../../Squirrel3/squirrel/jit/sqjit_backend_x64_emit.h) uses XMM2 through XMM7 on System V. Win64 keeps XMM2 through XMM5 because its ABI requires preserving XMM6 and XMM7. Diagnostic builds showed generated code shrinking from 2,005 to 1,618 bytes for the method loop and from 3,564 to 2,651 bytes for the particle pool.

An experiment that kept floats in registers across a literal loop bound slowed the biquad filter from 0.0666 to 0.0995 microseconds per iteration. With six registers the filter still took 18% longer. Both versions of that loop change were dropped.

### Comparisons against the previous x86-64 build

Geometric mean speedups against the previous x86-64 executable were **1.052× at 24k** and **1.028× at 8k**. At 24k, 61 improved, 1 tied and 14 slowed. Across eight application controls, elapsed time changed by -0.53% at 240k in five pairs and -0.16% at 480k in nine pairs.

Previous and current times are median microseconds per iteration in five pairs on CPU 0 at 24k. Speedup is previous time divided by current time. The last two columns use the separate 24k comparisons on CPU 4.

| Kernel | Previous | Current | Speedup | Time / LLVM | Time / V8 |
|---|---:|---:|---:|---:|---:|
| `oo_method_loop` | 0.0731 | 0.0319 | 2.29× | 0.13× | 2.11× |
| `oo_particle_pool` | 0.0426 | 0.0275 | 1.55× | 0.60× | 1.90× |
| `oo_entity_simulation` | 0.1192 | 0.0917 | 1.30× | 0.61× | 1.11× |
| `oo_scene_graph` | 0.1168 | 0.0971 | 1.20× | 1.00× | 0.34× |
| `oo_bank_ledger` | 0.0106 | 0.0085 | 1.24× | 0.23× | 1.97× |
| `oo_shapes_polymorphic` | 0.0189 | 0.0167 | 1.13× | 1.30× | 1.81× |
| `oo_bst_dynamic` | 0.0151 | 0.0129 | 1.17× | 1.45× | 2.16× |
| `fft_radix2` | 0.5480 | 0.4976 | 1.10× | 0.92× | 1.35× |
| `biquad_dsp` | 0.0678 | 0.0693 | 0.98× | 0.65× | 0.73× |
| `matrix` | 0.0154 | 0.0145 | 1.06× | 0.03× | 1.91× |
| `math_intrinsic` | 0.0262 | 0.0264 | 0.99× | 1.86× | 2.75× |
| `lu_solve_4x4` | 0.1692 | 0.1513 | 1.12× | 1.92× | 2.27× |
| `default_params_varargs` | 0.0100 | 0.0095 | 1.05× | 3.35× | 1.14× |
| `vector` | 0.0609 | 0.0609 | 1.00× | 3.27× | 0.52× |

The isolated rechecks used seven pairs at 64k and fifteen at 128k. In another fifteen pairs at 256k the five largest slowdowns from the 24k run were all within 0.5% of the previous build. Results for polymorphic shapes varied from 0.989× at 128k to 1.133× at 256k.

| Kernel | 24k suite | 64k isolated | 128k isolated |
|---|---:|---:|---:|
| `array_write` | 0.958× | 1.009× | 1.000× |
| `biquad_dsp` | 0.979× | 0.993× | 0.991× |
| `fft_radix2` | 1.101× | 1.082× | 1.163× |
| `oo_bank_ledger` | 1.239× | 1.181× | 1.276× |
| `oo_entity_simulation` | 1.301× | 1.288× | 1.318× |
| `oo_method_loop` | 2.294× | 2.239× | 2.273× |
| `oo_particle_pool` | 1.552× | 1.541× | 1.588× |
| `oo_scene_graph` | 1.203× | 1.250× | 1.174× |
| `oo_shapes_polymorphic` | 1.132× | 1.108× | 0.989× |
| `sieve_primes` | 0.947× | 1.011× | 0.998× |

### First call and compilation

The table reports median milliseconds across five alternating pairs of fresh processes at 24k. Each pass sums all 76 kernel times. Long-running kernels carry more weight here. Process time includes startup and shutdown. Compare rows on the same CPU.

| Comparison and runtime | First pass | Second | Sixth | All six | Process |
|---|---:|---:|---:|---:|---:|
| CPU 2 · x86-64 | 1,820.0 | 365.3 | 327.5 | 3,492.1 | 3,509.5 |
| CPU 2 · LLVM | 5,315.7 | 1,126.0 | 380.7 | 8,223.5 | 8,242.0 |
| CPU 6 · x86-64 | 1,843.6 | 368.0 | 327.8 | 3,531.8 | 3,549.2 |
| CPU 6 · Node/V8 | 620.1 | 356.6 | 356.9 | 2,393.7 | 2,422.7 |

In separately instrumented runs, synchronous compilation in the first pass took **7.43 ms on x86-64 and 435.23 ms on LLVM**. Across six passes the totals were 44.97 ms and 1,130.74 ms. These include rejected attempts and lazy baseline builds. They exclude parsing, interpreter execution and threshold discovery. V8 compilation time was not isolated.

Node completed the first pass in 620 ms compared with 1,844 ms for x86-64 on CPU 6. The sixth pass took 357 ms for Node and 328 ms for x86-64. These sums give heavier workloads more weight, and the first pass includes time spent in the interpreter while the functions warm up.

### Checks and reproduction

The [object tests](../../test/cpp/test_sqjit_object_plan.cpp) require successful native calls through the arena. They cover field replacement through aliases, growth past inline capacity, two different array fields in a loop, guard failures and a successful retry. [Register permutation tests](../../test/cpp/test_sqjit_float_cache.cpp) and [helper-call checks](../../test/cpp/test_sqjit_x64_emit.cpp) exercise all volatile cache registers. Seven generated programs with 4,096 inputs each matched the interpreter on both backends at thresholds 1 and 1,000. All five new functions recorded successful direct calls and zero side exits on x86-64.

All 179 Linux release tests passed. JIT tests passed 39/39 on x86-64 and 46/46 on LLVM, with 37/37 and 46/46 under ASan/UBSan. Eight Win64 tests passed under Wine and three AArch64 tests under QEMU. The x86-64 coverage build exercised 161/161 changed executable lines including the emitter header. The project coverage tool counted 91.65% of JIT lines, 95.19% of functions and 62.88% of branch outcomes in the measured source and include files.

Use the [steady-state commands](#reproducing-the-comparisons) with five warmups and threshold 1,000 and the [warmup commands](#reproduction). Use CPU 0 for the previous-build and application comparisons and CPU 4 for reference engines. Run the 24k rounds before the 8k rounds. After the other jobs finish, use these additional comparisons in order.

```sh
python3 tools/run_sqgi_node_benchmarks.py --sqgi "$X64" --runs 10 --iterations 24000 --cpu 4 --threshold 1000 --output independent-v8.json
python3 tools/run_execution_benchmarks.py --baseline "$LLVM" --candidate "$X64" --runs 5 --iterations 24000 --cpu 4 --threshold 1000 --output independent-llvm.json
python3 tools/run_sqgi_node_benchmarks.py --sqgi "$X64" --runs 6 --iterations 8000 --cpu 4 --threshold 1000 --output independent-8k-v8.json
python3 tools/run_execution_benchmarks.py --baseline "$LLVM" --candidate "$X64" --runs 6 --iterations 8000 --cpu 4 --threshold 1000 --output independent-8k-llvm.json
```

The [archive](../../demo/benchmarks/results/bytecode-jit-x64-arena-fields-2026-12-12.json) contains the initial samples under `measurements`, the additional samples and combined results under `independent_24000` and `independent_8000`, the 80k measurements and driver under `long_80000`, and patches against the previous working tree. All 162 benchmark inputs and drivers matched the previous hashes. The LLVM executable was unchanged.

## Hot loops and private array storage

At 24,000 base iterations the handwritten x86-64 JIT took **0.919× Node/V8’s time** and **0.827× LLVM’s time** on the unchanged 76-kernel suite. This is the first checkpoint where all three rounds favored x86-64 against both engines at 24k. The [previous checkpoint](#integer-registers-branches-and-loop-regions) measured 1.032× and 0.943×. At 8,000 iterations x86-64 took **0.778×** and **0.708×**. [Samples, build hashes, source changes, drivers and checks](../../demo/benchmarks/results/bytecode-jit-x64-arena-slots-2026-12-12.json)

### What the lead means

The geometric mean gives each kernel equal weight. Lower ratios favor x86-64. For each kernel we pool raw samples across rounds, take the median for each runtime and divide the x86-64 time by the reference time. This can give a different result from averaging the ratios of individual rounds.

| 24k reference | First two rounds | Separate check | All rounds | x86-64 wins | Median kernel ratio |
|---|---:|---:|---:|---:|---:|
| Node/V8 | 0.926× | 0.910× | **0.919×** | 35/76 | 1.044× |
| LLVM | 0.827× | 0.834× | **0.827×** | 38/76 | 0.994× |

All 20 V8 pairs and all 15 LLVM pairs favored x86-64 on the geometric mean. Ratios for individual pairs ranged from 0.859 to 0.943 against V8 and from 0.803 to 0.846 against LLVM. At 24k, x86-64 beat both on 19 kernels and tied LLVM on one.

V8 won 41 kernels. The x86-64 wins in `delegate_proxy_props`, `oo_dynamic_ast` and `generator_stream` were particularly large. As a sensitivity check, excluding those three would put the other 73 at 1.036× V8 time. The headline includes every kernel. The largest remaining gaps are `oo_method_loop` at 4.89× V8 time and `default_params_varargs` at 3.46× LLVM time.

The first two rounds used three alternating pairs per round at 8k and five per round at 24k. The separate 24k check added ten V8 pairs and five LLVM pairs after the other measurements, tests and warmup jobs finished.

| Reference | 8k first | 8k repeat | 8k pooled | 24k first | 24k repeat | 24k pooled | x86-64 wins at 8k / 24k in first two rounds |
|---|---:|---:|---:|---:|---:|---:|---:|
| Node/V8 | 0.763× | 0.794× | **0.778×** | 0.920× | 0.919× | **0.926×** | 40 / 33 |
| LLVM | 0.703× | 0.708× | **0.708×** | 0.828× | 0.818× | **0.827×** | 41 / 39 |

The main comparison rebuilt LLVM from the same tree. A separate control against the previous frozen LLVM executable on CPU 6 yielded 0.831× at 24k and 0.703× at 8k.

### How loops and arrays changed

V8’s [escape analysis for fields and elements](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/escape-analysis.cc#L620-L723) tracks values at known offsets in private objects and handles small indexed loads specially. The source study used V8 12.4.254.21. The timed executable was Node v26.14.0 with V8 14.6.202.34-node.58.

* [Loop promotion](../../Squirrel3/squirrel/jit/sqjit.cpp) now accounts for the first visit to a loop header on each invocation. When a loop warmed up across several short calls, native loop execution could stop the backedge count below the threshold for compiling the enclosing function. Matrix and member writes went from zero successful function entries to one regular and four direct native calls each, with no side exits.
* The [local graph compiler](../../Squirrel3/squirrel/jit/sqjit_local_graph.cpp) can index equal-width adjacent rows of private integers. It checks the column before computing a flat index. An invalid column cannot reach a neighboring row. The member-write kernel shrank from 304 to 187 scalar instructions. Restricting the [expanded selection](../../Squirrel3/squirrel/jit/sqjit_backend_x64_scalar.cpp) to local arrays with stores also avoided a 56% increase in time on a read-only string workload in an intermediate build.
* The [arena emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_arena.inc) can address inline array data directly when allocation order and capacity are known and stable. Growing arrays and repeated allocations keep descriptor lookups. Dynamic indices keep full-width bounds checks. Generated matrix code shrank from 5,116 bytes after promotion to 3,332 bytes in the final build.
* The emitter keeps frequently used integer slots in registers, preserves floating-point copies across loop edges and skips redundant literal stores. An early experiment left a stale receiver in an inlined method’s stack slot. The emitter now writes a register-held receiver to slot zero after switching to the callee’s frame. The LRU test exercises that path.

### Workload changes and regression checks

Against the previous x86-64 executable, the geometric mean speedup was **1.138× at 24k** and **1.134× at 8k**. At 24k, 52 kernels improved, 3 tied and 21 slowed. Across eight application controls, time changed by +0.12% in five pairs at 240k and +0.56% in nine pairs at 480k. Pricing events took about 2.8% longer at 480k.

The first two columns show median microseconds per iteration from five pairs at 24k on CPU 0. Speedup divides previous time by current time. The last two columns use the combined reference comparisons on CPU 4.

| Kernel | Previous | Current | Speedup | Time / LLVM | Time / V8 |
|---|---:|---:|---:|---:|---:|
| `object_member_write_fallback` | 0.0328 | 0.0088 | 3.73× | 0.06× | 1.82× |
| `matrix` | 0.0485 | 0.0156 | 3.11× | 0.03× | 2.00× |
| `array_float` | 0.0018 | 0.0008 | 2.19× | 0.07× | 1.63× |
| `nbody_step` | 0.0958 | 0.0525 | 1.83× | 0.40× | 1.46× |
| `grid_2d_life` | 0.6015 | 0.4265 | 1.41× | 1.25× | 0.98× |
| `oo_method_loop` | 0.0839 | 0.0755 | 1.11× | 0.30× | 4.89× |
| `oo_particle_pool` | 0.0544 | 0.0435 | 1.25× | 0.91× | 2.80× |
| `string_hash_parse` | 0.0238 | 0.0152 | 1.56× | 0.52× | 1.05× |
| `hash_table_churn` | 0.0425 | 0.0217 | 1.96× | 0.28× | 0.18× |
| `foreach_array_table` | 0.0331 | 0.0221 | 1.50× | 1.23× | 0.30× |
| `oo_bank_ledger` | 0.0132 | 0.0110 | 1.20× | 0.27× | 2.36× |
| `oo_shapes_polymorphic` | 0.0207 | 0.0201 | 1.03× | 1.47× | 1.89× |
| `array_sort_objects` | 0.3768 | 0.3773 | 1.00× | 1.36× | 1.20× |
| `oo_scene_graph` | 0.1108 | 0.1207 | 0.92× | 1.20× | 0.40× |
| `delegate_proxy_props` | 0.0025 | 0.0025 | 1.00× | 2.07× | 0.02× |
| `oo_dynamic_ast` | 0.0318 | 0.0311 | 1.02× | 0.63× | 0.07× |
| `generator_stream` | 0.0128 | 0.0128 | 1.00× | 2.37× | 0.11× |
| `default_params_varargs` | 0.0112 | 0.0100 | 1.12× | 3.46× | 1.32× |

The same speedup metric below uses seven isolated pairs at 64k and fifteen at 128k.

| Kernel | 24k suite | 64k isolated | 128k isolated |
|---|---:|---:|---:|
| `grid_2d_life` | 1.410× | 1.383× | 1.412× |
| `matrix` | 3.112× | 3.097× | 3.113× |
| `nbody_step` | 1.826× | 1.812× | 1.783× |
| `object_member_write_fallback` | 3.734× | 3.775× | 3.755× |
| `oo_bst_dynamic` | 0.858× | 0.886× | 1.063× |
| `oo_lru_cache` | 1.093× | 1.087× | 1.079× |
| `oo_method_loop` | 1.111× | 1.102× | 1.121× |
| `oo_particle_pool` | 1.251× | 1.267× | 1.247× |
| `oo_scene_graph` | 0.919× | 0.868× | 0.930× |
| `string_hash_parse` | 1.562× | 1.812× | 1.626× |

The five largest slowdowns at 24k were checked again in fifteen isolated pairs each at 256k on CPU 4. The dynamic tree reversed direction (1.121×) and closure map/reduce was nearly even (0.998×). Scene graph (0.935×), string glob matching (0.981×) and template rendering (0.974×) remained slower. Disabling register pinning in all private callees sped up scene graph by 6.6% against the final build at 128k, but slowed the dynamic tree and LRU cache. The seven-kernel geometric mean speedup was 0.982×, so the general change was dropped.

### First call and compilation

The table reports median milliseconds across five alternating pairs of fresh processes at 24k. Each pass sums all 76 kernel times. Long-running kernels carry more weight here. Process time includes startup and shutdown. Compare rows on the same CPU.

| Comparison and runtime | First pass | Second | Sixth | All six | Process |
|---|---:|---:|---:|---:|---:|
| CPU 2 · x86-64 | 1,928.9 | 387.9 | 346.2 | 3,717.8 | 3,736.4 |
| CPU 2 · LLVM | 5,542.0 | 1,197.9 | 397.1 | 8,588.0 | 8,609.3 |
| CPU 6 · x86-64 | 1,919.4 | 389.7 | 349.4 | 3,708.1 | 3,727.4 |
| CPU 6 · Node/V8 | 662.4 | 368.6 | 364.7 | 2,471.9 | 2,509.6 |

In separately instrumented runs, synchronous compilation in the first pass took **8.10 ms on x86-64 and 467.68 ms on LLVM**. Across six passes the totals were 44.82 ms and 1,162.53 ms. These include rejected attempts and lazy baseline builds. They exclude parsing, interpreter execution and threshold discovery. V8 compilation time was not isolated.

Node completed the first pass in 662 ms versus 1,919 ms for x86-64 on CPU 6. The sixth pass took 365 ms for Node and 349 ms for x86-64. Those sums weight long-running cases more heavily than the geometric mean. The first pass also includes time spent interpreting before native code becomes available.

### Native execution and reproduction

The [native tests](../../test/cpp/test_sqjit_object_plan.cpp) added direct entry checks for ten more benchmark programs, including zero-trip calls. They exercise a loop heated over multiple calls, receiver handoff, aliased growth past inline capacity, negative and oversized indices, guard failures that preserve output and a subsequent successful retry. Six generated programs with 4,096 inputs each matched the interpreter on both backends at thresholds 1 and 1,000. All five new storage probes also recorded direct x86-64 execution with zero side exits.

All 179 Linux release tests passed. The JIT suites passed 39/39 on x86-64 and 46/46 on LLVM, and 37/37 and 46/46 under ASan/UBSan. Eight Win64 tests passed under Wine and three AArch64 tests under QEMU. The 37-test x86-64 coverage run exercised 202/202 changed executable lines. Across measured JIT code it covered 91.59% of lines, 95.17% of functions and 62.67% of branch outcomes.

Use the [steady-state commands](#reproducing-the-comparisons) with five warmups and threshold 1,000, and the [warmup commands](#reproduction). For this checkpoint run both 24k rounds first on CPU 4, then the 8k rounds. Use CPU 0 for comparisons against the previous x86-64 executable and the application controls. Validation and warmup jobs used separate cores during parts of the initial rounds. After those jobs finish, run these two additional comparisons in order.

```sh
python3 tools/run_sqgi_node_benchmarks.py --sqgi "$X64" --runs 10 --iterations 24000 --cpu 4 --threshold 1000 --output independent-v8.json
python3 tools/run_execution_benchmarks.py --baseline "$LLVM" --candidate "$X64" --runs 5 --iterations 24000 --cpu 4 --threshold 1000 --output independent-llvm.json
```

The [archive](../../demo/benchmarks/results/bytecode-jit-x64-arena-slots-2026-12-12.json) records the build configuration, prior and current executable hashes, comparison drivers, per-kernel samples, native traces, differential programs and source changes relative to the previous checkpoint. The independent samples and pooled 24k results are under `independent_24000`. The kernel sources, harnesses and manifest hashes match the preceding checkpoint.

## Integer registers, branches and loop regions

At 24,000 base iterations the handwritten x86-64 backend took **1.032× Node/V8’s time** and **0.943× LLVM’s time** across all rounds. The [previous build](#method-inlining-table-access-and-floating-point-loops) took 1.174× and 1.069×. At 8,000 iterations the two ratios fell to **0.840×** and **0.817×**. [Raw samples, compiler changes, build hashes and test inputs](../../demo/benchmarks/results/bytecode-jit-x64-registers-2026-12-12.json)

### How close is the result?

Each ratio divides x86-64 time by the other engine’s time. Lower is better. Each of the 76 kernels has equal weight in the geometric mean. The initial two rounds used three alternating pairs per round at 8k and five at 24k. Each process used five warmups. The pooled calculation takes each engine’s median for each kernel across rounds before dividing.

| Reference | 8k first | 8k repeat | 8k pooled | 24k first | 24k repeat | 24k pooled | x86-64 wins at 8k / 24k |
|---|---:|---:|---:|---:|---:|---:|---:|
| Node/V8 | 0.844× | 0.863× | **0.840×** | 1.011× | 1.016× | **0.995×** | 37 / 31 |
| LLVM | 0.802× | 0.822× | **0.817×** | 0.944× | 0.940× | **0.939×** | 37 / 34 |

The first two 24k rounds each favored V8 by 1–2%. Pooling flipped the order by half a percent because taking medians across rounds can change each kernel’s ratio. To check this result we ran another ten V8 pairs and five LLVM pairs after the other test and warmup jobs finished. The combined column uses all 20 pairs for V8 and 15 for LLVM.

| Reference at 24k | Initial pool | Separate check | Combined | x86-64 wins | Median kernel ratio |
|---|---:|---:|---:|---:|---:|
| Node/V8 | 0.995× | 1.074× | **1.032×** | 31/76 | 1.141× |
| LLVM | 0.939× | 0.953× | **0.943×** | 35/76 | 1.072× |

V8 was faster on a majority of the kernels. Large x86-64 wins in delegate access and stateful closures pull the geometric mean down. Member writes, matrix arithmetic and method calls in loops still take more than five times as long on x86-64 as they do on V8. The aggregate comparison does not establish a consistent lead over V8.

### What changed in the compiler

I studied how V8 Maglev [checks liveness at branch targets](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-regalloc.cc#L144-L199), [chooses when to spill](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-regalloc.cc#L902-L941) and [protects inputs that an instruction can overwrite](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-regalloc.cc#L1334-L1367). This source reference is V8 12.4.254.21. The benchmark used Node v26.14.0 with V8 14.6.202.34-node.58.

* The [x86-64 backend](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp) can now assign eight registers to private integer slots in call-free bodies. Two slots can share a register when their live ranges and writes permit it. Loop uses get priority. Indexed cells stay in memory, and division keeps its scratch registers.
* [Scalar cleanup](../../Squirrel3/squirrel/jit/sqjit_backend_x64_scalar.cpp) folds known dispatch conditions, forwards copies and removes unreachable code and dead assignments. It retains operations that can trigger an interpreter retry. The expression evaluator shrank from 315 instructions to 56 and from 3,402 generated bytes to 519. The delegate kernel shrank from 4,525 bytes to 407.
* [Conditional moves](../../Squirrel3/squirrel/jit/sqjit_backend_x64_select.inc) cover short, nontrapping integer expressions with one live result. A trial that also converted division made the GCD kernel take 30% longer. Excluding division recovered that loss. Call-free loop regions can also keep floating-point values in registers, which helped Mandelbrot.

### Kernel and application controls

Compared with the previous x86-64 build, the geometric mean speedup was **1.129× at 24k** and **1.121× at 8k**. At 24k, 43 kernels improved, 4 tied and 29 slowed. The median speedup was 1.001×. Across the eight applications, elapsed time changed by +0.22% in five pairs at 240k and +0.47% in nine pairs at 480k. Word count was about 2% slower at both sizes.

Times below are median microseconds per iteration in five pairs at 24k. Speedup divides the previous time by the current time. The two rightmost columns use the separate combined engine comparisons.

| Kernel | Previous | Current | Speedup | Time / LLVM | Time / V8 |
|---|---:|---:|---:|---:|---:|
| `delegate_proxy_props` | 0.0153 | 0.0026 | 5.92× | 2.10× | 0.02× |
| `oo_expr_ast_eval` | 0.0159 | 0.0034 | 4.72× | 1.92× | 0.23× |
| `bitwise_crc32` | 0.3361 | 0.0913 | 3.68× | 2.19× | 0.21× |
| `oo_ring_queue` | 0.0698 | 0.0287 | 2.43× | 0.33× | 1.04× |
| `mandelbrot` | 0.0815 | 0.0438 | 1.86× | 1.11× | 1.62× |
| `oo_state_machine` | 0.0051 | 0.0029 | 1.78× | 1.00× | 1.52× |
| `default_params_varargs` | 0.0177 | 0.0112 | 1.59× | 3.84× | 1.47× |
| `binary_search` | 0.2467 | 0.1596 | 1.55× | 0.97× | 1.20× |
| `array_higher_order` | 0.0337 | 0.0234 | 1.44× | 0.77× | 0.37× |
| `knapsack_01_dp` | 0.9818 | 0.7500 | 1.31× | 0.73× | 0.85× |
| `oo_bst_dynamic` | 0.0136 | 0.0160 | 0.85× | 1.90× | 1.70× |
| `base64_roundtrip` | 0.1923 | 0.2072 | 0.93× | 2.05× | 2.44× |
| `matrix` | 0.0488 | 0.0484 | 1.01× | 0.09× | 6.31× |
| `object_member_write_fallback` | 0.0326 | 0.0330 | 0.99× | 0.23× | 7.00× |
| `oo_method_loop` | 0.0843 | 0.0848 | 0.99× | 0.33× | 5.47× |
| `vector` | 0.0621 | 0.0621 | 1.00× | 3.27× | 0.52× |

The following checks used seven isolated pairs at 64k and fifteen at 128k. Each entry divides previous time by current time. The largest slowdown in the 24k suite was the dynamic tree. It was still slower at 64k, then matched the previous build at 128k. Base64 remained about 1.5% slower at 128k.

| Kernel | 24k suite | 64k isolated | 128k isolated |
|---|---:|---:|---:|
| `oo_bst_dynamic` | 0.854× | 0.902× | 0.999× |
| `base64_roundtrip` | 0.928× | 0.997× | 0.985× |
| `gcd_collatz` | 1.015× | 1.011× | 1.017× |
| `string_hash_parse` | 1.077× | 1.006× | 1.071× |
| `delegate_proxy_props` | 5.920× | 6.050× | 6.084× |
| `oo_expr_ast_eval` | 4.716× | 4.724× | 4.883× |
| `bitwise_crc32` | 3.681× | 3.652× | 3.667× |
| `mandelbrot` | 1.859× | 1.909× | 1.908× |

### First call and compilation

The table reports median milliseconds across five alternating pairs of fresh processes at 24k. Each pass sums all 76 kernel times. Long-running kernels carry more weight here. Process time includes startup and shutdown. Compare rows on the same CPU.

| Comparison and runtime | First pass | Second | Sixth | All six | Process |
|---|---:|---:|---:|---:|---:|
| CPU 2 · x86-64 | 1,941.7 | 420.7 | 379.0 | 3,921.0 | 3,940.0 |
| CPU 2 · LLVM | 5,512.8 | 1,194.6 | 395.0 | 8,547.0 | 8,566.9 |
| CPU 6 · x86-64 | 1,948.0 | 428.1 | 387.5 | 3,926.6 | 3,946.1 |
| CPU 6 · Node/V8 | 670.8 | 368.6 | 365.3 | 2,495.4 | 2,531.5 |

In separately instrumented runs, synchronous compilation in the first pass took **7.41 ms on x86-64 and 467.45 ms on LLVM**. Across six passes the totals were 45.53 ms and 1,171.19 ms. These include rejected attempts and lazy baseline builds. They exclude parsing, interpreter execution and threshold discovery. V8 compilation time was not isolated.

### Return tags, tests and reproduction

An early return in one branch could make the compiler use that branch’s temporary type when emitting another branch’s return. Two short functions that should return integer 43 returned a boolean and an unrelated float. The backend now restores scalar types from a real incoming edge when the previous instruction cannot fall through. The [regressions](../../test/cpp/test_sqjit_float_cache.cpp) check the actual return tag and value, including direct entry into ordinary and scalarized native code. The [integer tests](../../test/cpp/test_sqjit_object_plan.cpp) cover register pressure, zero-trip loops, conditional moves, unsigned masks and a division whose unused result must still raise an error.

All 179 Linux release tests passed. JIT tests passed 39/39 on x86-64 and 46/46 on LLVM, with 37/37 and 46/46 under ASan/UBSan. Eight Win64 tests passed under Wine and three AArch64 tests under QEMU. Five programs with 4,096 inputs each matched interpreter output on both backends at thresholds 1 and 1,000. Kernel and application checksums matched the interpreter. The 37-test x86-64 coverage build covered 224/226 changed executable lines, 91.48% of measured JIT lines, 95.14% of functions and 62.51% of branch outcomes. The two uncovered additions are rejection paths in the conditional move implementation.

Use the [steady-state commands](#reproducing-the-comparisons) and [warmup commands](#reproduction) with the [archived drivers and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-registers-2026-12-12.json). The engine comparisons used CPU 4 and threshold 1,000. Comparisons with the previous x86-64 build used CPU 0. Other validation jobs used separate cores during parts of the first two rounds. Only the corrected x86-64 build appears in the final measurements. The kernels and harnesses were unchanged.

## Method inlining, table access and floating-point loops

At 24,000 base iterations, x86-64 took **1.174× Node/V8’s time** and **1.069× LLVM’s time**. The [previous checkpoint](#string-operations-and-floating-point-registers) measured 1.262× and 1.151×. The shorter 8,000-iteration runs now favor x86-64 against both engines. Both 24,000-iteration rounds still favor V8 and LLVM. [Raw samples, source changes, test inputs and build hashes](../../demo/benchmarks/results/bytecode-jit-x64-methods-2026-12-12.json)

### Repeated comparisons

Each column reports x86-64 time divided by reference time. Lower is better. Each round used three alternating pairs of processes at 8k and five at 24k, with five warmups. For each kernel we pooled the two rounds, took each engine’s median, then divided. The geometric mean gives each of the 76 kernels equal weight.

| Reference | 8k first | 8k repeat | 8k pooled | 24k first | 24k repeat | 24k pooled | x86-64 wins at 8k / 24k |
|---|---:|---:|---:|---:|---:|---:|---:|
| Node/V8 | 0.982× | 0.927× | **0.947×** | 1.156× | 1.225× | **1.174×** | 34 / 27 |
| LLVM | 0.903× | 0.904× | **0.911×** | 1.081× | 1.058× | **1.069×** | 33 / 30 |

x86-64 beat both references on 17 kernels at 8k and 12 at 24k. The pooled 8k advantage relies on a subset of large wins. V8 won more individual kernels at both sizes.

Compared with the previous x86-64 build, the geometric mean speedup was 1.093× at 8k and 1.056× at 24k. In the 24k suite, 33 kernels improved and 43 slowed. The median kernel took 0.6% longer. Across the eight application controls, the geometric mean change in elapsed time was -0.28% in five pairs at 240k and +0.74% in nine pairs at 480k.

Previous and current columns are median microseconds per iteration across five 24k pairs. Speedup divides previous by current. The two reference columns use the separate pooled 24k comparisons.

| Kernel | Previous | Current | Speedup | Time / LLVM | Time / V8 |
|---|---:|---:|---:|---:|---:|
| `biquad_dsp` | 0.2661 | 0.0698 | 3.81× | 0.64× | 0.74× |
| `oo_shapes_polymorphic` | 0.0629 | 0.0202 | 3.12× | 1.56× | 2.08× |
| `oo_bank_ledger` | 0.0324 | 0.0132 | 2.45× | 0.34× | 2.66× |
| `hash_table_churn` | 0.0622 | 0.0420 | 1.48× | 0.61× | 0.34× |
| `rk4_oscillator` | 0.0450 | 0.0328 | 1.37× | 1.39× | 1.15× |
| `oo_dynamic_ast` | 0.0377 | 0.0301 | 1.25× | 0.61× | 0.07× |
| `oo_lru_cache` | 0.0253 | 0.0212 | 1.20× | 0.99× | 0.97× |
| `oo_entity_simulation` | 0.1393 | 0.1187 | 1.17× | 0.78× | 1.99× |
| `template_render` | 0.4287 | 0.3648 | 1.18× | 1.23× | 0.66× |
| `oo_scene_graph` | 0.1189 | 0.1076 | 1.10× | 1.10× | 0.38× |
| `oo_method_loop` | 0.0836 | 0.0821 | 1.02× | 0.33× | 5.38× |
| `oo_expr_ast_eval` | 0.0158 | 0.0176 | 0.90× | 10.20× | 1.12× |
| `oo_bst_dynamic` | 0.0134 | 0.0145 | 0.92× | 1.59× | 2.49× |
| `object_member_write_fallback` | 0.0321 | 0.0330 | 0.97× | 0.23× | 6.82× |
| `matrix` | 0.0470 | 0.0481 | 0.98× | 0.09× | 6.27× |
| `delegate_proxy_props` | 0.0147 | 0.0142 | 1.04× | 12.56× | 0.10× |
| `bitwise_crc32` | 0.3331 | 0.3293 | 1.01× | 7.84× | 0.80× |

### What changed in the compiler

Node’s inlining trace showed the ledger’s transaction, transfer, withdrawal and deposit methods folded into the kernel. V8’s [Maglev inlining policy](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L5902-L5959) checks feedback, cumulative bytecode size, recursion and depth before [building the callee](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L5998-L6035). The source study used V8 12.4.254.21. Timing and traces used Node v26.14.0 with V8 14.6.202.34-node.58.

The [x86-64 emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_arena.inc) can now reuse the caller’s argument slots for a small method or helper when all overwritten slots are dead on return. It gives each inlined body its own branch targets and returns through RAX to a common continuation. Constructors, recursive edges and calls requiring array lifetime tracking keep their own frames. The limits are four levels, 64 instructions per callee, 384 total inlined instructions and 128 slots before scratch space. The method-loop diagnostic shows `advance` inlined while the constructor keeps its own entry.

The ledger and shapes had already expanded to 1,188 and 884 instructions respectively. Their generated code occupied 13,751 and 10,647 bytes. The [selector](../../Squirrel3/squirrel/jit/sqjit.cpp) now tries indexed object storage when eliminating allocations produces more than 512 instructions. It can still use the expanded code if indexed storage is unavailable. Forcing all expansions above 100 instructions off the scalar path cost a factor of 33 on the variable-argument case. That experiment was discarded.

For small private tables, distinct string literals have unique indices within the built-in 32 slots. Computed strings can still match stored keys by bytes, including embedded NULs. Larger sets retain the original hash table. This recovered the previous `hash_table_churn` regression. [Whole-function float lowering](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp) also keeps accumulators in XMM registers through call-free loops and can reuse a dying left operand when aliases permit. The DSP filter and oscillator benefited most.

### Isolated regression checks

The columns give previous x86-64 time divided by current time. The 64k and 128k runs isolate each kernel in seven and fifteen alternating pairs respectively. Values below one indicate a slowdown.

| Kernel | 24k suite | 64k isolated | 128k isolated |
|---|---:|---:|---:|
| `hash_table_churn` | 1.484× | 1.753× | 1.667× |
| `oo_method_loop` | 1.018× | 1.019× | 1.020× |
| `oo_expr_ast_eval` | 0.896× | 0.945× | 1.004× |
| `oo_bst_dynamic` | 0.923× | 0.943× | 1.073× |
| `oo_particle_pool` | 1.038× | 0.975× | 1.026× |
| `string_hash_parse` | 0.720× | 1.080× | 0.960× |

The ledger and shapes also improved by 2.36× and 3.21× in isolated 64k pairs. The tree, expression evaluator and particle pool slowed at 64k, then matched or beat the previous build at 128k. The string hash parser slowed in the 24k suite and by about 4% at 128k but improved at 64k. Its variability remains unresolved. The largest sustained gaps are object member writes and matrix work against V8, and delegates, expression trees and CRC32 against LLVM.

### Warmup and compilation

The table gives median elapsed milliseconds for a complete pass over 76 kernels at 24k. Each comparison used five alternating pairs of fresh processes. A pass sums the kernel times, so long-running kernels contribute more than short ones. Process time includes startup and shutdown.

| Comparison and runtime | First pass | Second | Sixth | All six | Process |
|---|---:|---:|---:|---:|---:|
| CPU 2 · x86-64 | 1,885.7 | 428.2 | 389.5 | 3,873.8 | 3,891.8 |
| CPU 2 · LLVM | 5,433.7 | 1,169.1 | 390.0 | 8,426.8 | 8,445.9 |
| CPU 6 · x86-64 | 1,840.7 | 418.2 | 379.6 | 3,778.4 | 3,795.3 |
| CPU 6 · Node/V8 | 615.5 | 352.5 | 350.8 | 2,362.9 | 2,391.0 |

In separate instrumented runs, synchronous compilation took **7.63 ms on x86-64 and 463.10 ms on LLVM** in the first pass. Across six passes the totals were 44.29 ms and 1,161.68 ms. These include rejected attempts and lazy baseline compilation. Threshold discovery, interpreter execution and source parsing are outside the compilation timer. Node’s compilation cost was not isolated.

### Correctness and reproduction

A new comparison found that an LLVM-inlined countdown could run indefinitely. The [typed IR builder](../../Squirrel3/squirrel/jit/sqjit_ir.cpp) had widened the unsigned operand before interpreting its sign, turning a decrement into an addition of 255. A [bounded test](../../test/cpp/test_sqjit_llvm.cpp) using both prefix and postfix decrements produced 2,001 wrong answers in 10,000 calls at threshold 1,000 before the fix and zero afterward. We repeated all LLVM comparisons and both SQGI warmup sizes after correcting it.

Four programs of 4,096 inputs each matched interpreter output byte for byte on both builds at thresholds 1 and 1,000. Kernel checksums at both sizes and application checksums at 240k also matched. Tests require direct [native object execution](../../test/cpp/test_sqjit_object_plan.cpp), [nested early returns, guard replay and table boundaries](../../test/cpp/test_sqjit_objects.cpp), [correct stack displacements](../../test/cpp/test_sqjit_x64_emit.cpp) and [float results under register pressure](../../test/cpp/test_sqjit_float_cache.cpp).

Linux passed 179/179 release tests. JIT runs passed 39/39 on x86-64 and 46/46 on LLVM, with 37/37 and 46/46 under ASan/UBSan. Eight Win64 tests passed under Wine and three AArch64 tests under QEMU. The 37-test x86-64 coverage build reached 91.33% of JIT lines, 95.09% of functions and 62.22% of branch outcomes. It covered 138/138 changed executable lines. The x86-64 coverage figures exclude LLVM-specific code and generated instructions.

Use the [steady-state commands](#reproducing-the-comparisons) and [warmup commands](#reproduction) with the [archived drivers and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-methods-2026-12-12.json). Workloads and harnesses were unchanged. The steady-state comparisons used CPU 4 and threshold 1,000. Other validation jobs were running on this host during parts of the measurements. Compiler dumps and traces are separate from the timings.

## String operations and floating-point registers

At 24,000 base iterations, the handwritten x86-64 JIT took **1.262× Node/V8’s time** and **1.151× LLVM’s time**. The [previous checkpoint](#warmup-method-calls-and-table-iteration) measured 1.581× and 1.439×. The longer runs still show a gap. [Samples, build hashes, source changes and verification](../../demo/benchmarks/results/bytecode-jit-x64-string-views-2026-12-12.json)

### Results across 76 kernels

Ratios below divide x86-64 time by reference time. A value below 1 favors x86-64. Each kernel has equal weight. Each of two rounds used three alternating process pairs at 8k or five at 24k. The pooled columns take the median across both rounds for each runtime and kernel before computing the geometric mean of the 76 ratios.

| Reference | 8k first | 8k repeat | 8k pooled | 24k first | 24k repeat | 24k pooled | x86-64 wins at 8k / 24k |
|---|---:|---:|---:|---:|---:|---:|---:|
| Node/V8 | 1.014× | 0.971× | **1.020×** | 1.221× | 1.323× | **1.262×** | 35 / 29 |
| LLVM | 0.989× | 0.972× | **0.982×** | 1.152× | 1.153× | **1.151×** | 30 / 26 |

x86-64 beat both on 14 kernels at 8k and 11 at 24k. The 8k comparison is close enough to parity that run-to-run differences matter. Use the longer runs to judge sustained performance.

Against the previous x86-64 build, the geometric mean speedup was 1.237× at 8k and 1.249× at 24k. At 24k, 43 kernels improved, 5 tied and 28 slowed down. The median speedup was 1.012×. The large gains were concentrated in strings and floating-point work. Across eight application controls the geometric mean change in elapsed time was -0.16% in five pairs at 240k and +0.67% in nine pairs at 480k.

Previous and current times are median microseconds per iteration from five 24k pairs. Speedup divides previous time by current time. The reference columns use the separate pooled runs.

| Kernel | Previous | Current | Speedup | Time / LLVM | Time / V8 |
|---|---:|---:|---:|---:|---:|
| `ini_config_parse` | 2.0907 | 0.1522 | 13.74× | 0.95× | 0.89× |
| `string_slice_search` | 0.9127 | 0.0930 | 9.82× | 1.01× | 0.88× |
| `string_rle_encode` | 1.2324 | 0.1689 | 7.30× | 1.00× | 1.13× |
| `string_concat_build` | 0.6210 | 0.1179 | 5.27× | 1.48× | 0.89× |
| `string_split_join` | 0.3397 | 0.0693 | 4.91× | 1.10× | 0.63× |
| `string_case_ascii` | 0.1320 | 0.0287 | 4.60× | 1.20× | 0.74× |
| `template_render` | 1.1594 | 0.3953 | 2.93× | 1.36× | 0.76× |
| `nbody_step` | 0.1436 | 0.0935 | 1.54× | 0.73× | 2.67× |
| `ray_sphere` | 0.0543 | 0.0314 | 1.73× | 1.87× | 2.12× |
| `oo_method_loop` | 0.1180 | 0.0811 | 1.45× | 0.34× | 5.58× |
| `oo_particle_pool` | 0.0702 | 0.0542 | 1.30× | 1.15× | 3.90× |
| `hash_table_churn` | 0.0580 | 0.0632 | 0.92× | 0.85× | 0.55× |
| `oo_bank_ledger` | 0.0315 | 0.0318 | 0.99× | 0.86× | 7.32× |
| `matrix` | 0.0469 | 0.0478 | 0.98× | 0.09× | 6.40× |
| `object_member_write_fallback` | 0.0335 | 0.0320 | 1.05× | 0.23× | 6.94× |
| `oo_shapes_polymorphic` | 0.0631 | 0.0641 | 0.98× | 5.02× | 2.52× |

**Regression.** `hash_table_churn` took 8.9% longer at 24k. It also took 11.2% longer in seven isolated pairs at 64k on CPU 4 and 8.9% longer in fifteen pairs at 128k on CPU 6. The [subsequent table change](#isolated-regression-checks) recovered this loss. The apparent slowdown in `oo_expr_ast_eval` did not repeat in either isolated run. The change for `table_nested_index` reversed from a 1.14× speedup at 24k to a 0.95× speedup in isolation.

### Startup and compilation

Each pass calls the 76 kernels in manifest order at full size. These are median **milliseconds summed over calls** in five alternating fresh-process pairs. Longer kernels have more influence here. Process time includes startup and shutdown. The Node and LLVM pairs ran on separate CPUs.

| Runtime and base iterations | Pass 1 | Pass 2 | Pass 6 | All six passes | Process |
|---|---:|---:|---:|---:|---:|
| x86-64 8k, CPU 2 | 646.2 | 167.2 | 130.4 | 1,335.8 | 1,352.1 |
| LLVM 8k, CPU 2 | 2,020.3 | 590.7 | 156.6 | 3,599.0 | 3,616.5 |
| x86-64 24k, CPU 2 | 1,823.9 | 429.8 | 391.4 | 3,820.5 | 3,837.4 |
| LLVM 24k, CPU 2 | 5,206.8 | 1,111.4 | 376.0 | 8,062.2 | 8,080.3 |
| x86-64 24k, CPU 6 | 1,826.8 | 440.6 | 402.4 | 3,880.5 | 3,896.9 |
| Node/V8 24k, CPU 6 | 616.1 | 353.1 | 352.8 | 2,367.9 | 2,397.1 |

At 24k, LLVM’s first pass took 2.85× as long as x86-64’s. V8 led on both the first and sixth passes. Five separate pairs with compiler timing enabled measured 6.74 ms for x86-64 and 435.15 ms for LLVM on the first pass, then 44.12 ms and 1,110.30 ms cumulatively across all six. The [counters](../../Squirrel3/squirrel/jit/sqjit_compile_timer.h) include synchronous planning, rejected attempts and lazy compilation. First-pass latency also includes execution while the VM waits for hotness thresholds. We did not isolate V8 compilation time.

### Changes and remaining costs

* The [x86-64 string helpers](../../Squirrel3/squirrel/jit/sqjit_arena_strings.inc) keep immutable byte ranges in private storage. Slices borrow bytes, computed keys compare by content and a loop can reuse pages when no live value can reference them. The [planner](../../Squirrel3/squirrel/jit/sqjit_arena_plan.inc) checks types and the [emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_arena.inc) guards builtin identities. The design draws on V8’s [slice](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-call-reducer.cc#L1165-L1209), [index search](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-call-reducer.cc#L5493-L5547) and [first-character search](https://github.com/v8/v8/blob/12.4.254.21/src/strings/string-search.h#L199-L247). SQGI keeps its own bounds errors and embedded-NUL behavior. All seven string workloads in the table ran natively without side exits.
* The private object and array code keeps live doubles in XMM2–XMM5. A [full-register copy](../../Squirrel3/squirrel/jit/sqjit_backend_x64_emit.cpp) avoids the old dependency on the upper half of the destination. In seven isolated pairs at 64k against the same uncached intermediate build, the first version with `MOVSD` took 40% longer on N-body. Switching to `MOVAPS` gave a 1.53× speedup on N-body and 1.72× on ray–sphere intersection. [Encoding tests](../../test/cpp/test_sqjit_x64_emit.cpp) check both argument registers.
* The largest remaining V8 gap was `oo_bank_ledger`. An untimed Node trace shows TurboFan inlining `process_tx`, `transfer_to`, `deposit` and `withdraw` into the kernel. It also inlined multiple implementations of `area`, `perimeter` and `scale` in the shapes case. SQGI ran both kernels natively. The matrix and member-write cases used native loops with six successful executions each. Possible next experiments include [limiting method inlining by bytecode size and depth](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L5902-L5952) and [reusing known array storage](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L4387-L4408) until an operation can change it.

### Regression checks and reproduction

An independent 4,096-input comparison found 1,170 incorrect LLVM rows at threshold 1 and 907 at 1,000. [LLVM](../../Squirrel3/squirrel/jit/sqjit_llvm_strings.inc) now honors the NUL terminator for search and split, distinguishes a missing index from a computed `-1`, and treats an index of zero as false. The first fix rejected a common merge of a search result and an integer. The INI parser lost direct native execution. Guarding the copy restored it. The final comparison excludes the affected builds. [LLVM tests](../../test/cpp/test_sqjit_llvm.cpp) require native success for search, truthiness, the merge and split.

An intermediate x86-64 build also conflated a negated or complemented index with a miss. [Native regression tests](../../test/cpp/test_sqjit_objects.cpp) cover these results, aliasing, delegate changes, multi-page reuse and floats live across branches and calls. Three 4,096-input programs matched the interpreter byte for byte on both backends at thresholds 1 and 1,000. Kernel checksums at both sizes and application checksums at 240k matched the interpreter.

All 179 Linux release tests passed. JIT runs passed 39/39 on x86-64 and 46/46 on LLVM, with 37/37 and 46/46 under ASan/UBSan. Eight Win64 tests passed under Wine and three AArch64 tests under QEMU. The 37-test x86-64 coverage build reached 91.27% of JIT lines, 95.07% of functions and 62.16% of branch outcomes. It covered 413/418 changed executable lines including all 138 lines in the new string helper file. These counts exclude LLVM-specific code and generated instructions.

Use the [steady-state commands](#reproducing-the-comparisons) and [warmup commands](#reproduction) with the builds identified in the [archive](../../demo/benchmarks/results/bytecode-jit-x64-string-views-2026-12-12.json). Workloads and harnesses were unchanged. Runs used five warmups, threshold 1,000 and CPU 4 unless otherwise specified. Other validation jobs ran on the host during parts of the measurements. Source references use V8 12.4.254.21. Timings and diagnostic traces use Node v26.14.0 with V8 14.6.202.34-node.58. The archive includes the separate Node warmup driver and the regression inputs. Diagnostic traces are excluded from timings.

## Warmup, method calls and table iteration

**At 24,000 base iterations the handwritten x86-64 backend took 1.581× Node/V8’s time and 1.439× LLVM’s time.** The previous checkpoint measured 1.764× and 1.669×. The goal remains open. [Full samples, checksums, source changes and build hashes](../../demo/benchmarks/results/bytecode-jit-x64-sequences-2026-12-12.json)

### Sustained performance

Each kernel gets equal weight. We ran the unchanged 76 kernels in two rounds of alternating fresh processes pinned to CPU 4 with five warmups and JIT threshold 1,000. Each round used three pairs at 8k and five pairs at 24k. Pooling takes the median of all six or ten samples per runtime and kernel, then the geometric mean of the 76 x86-64 / reference ratios. Smaller is better. Use the longer runs to judge sustained speed.

| Reference | 8k first | 8k repeat | 8k pooled | 24k first | 24k repeat | 24k pooled | x86-64 wins at 8k / 24k |
|---|---:|---:|---:|---:|---:|---:|---:|
| Node/V8 | 1.265× | 1.364× | **1.262×** | 1.599× | 1.591× | **1.581×** | 25 / 19 |
| LLVM | 1.201× | 1.234× | **1.217×** | 1.425× | 1.452× | **1.439×** | 27 / 23 |

x86-64 beat both on 12 kernels at 8k and 7 at 24k. Against the [previous x86-64 build](#dynamic-objects-arrays-and-parsers) it achieved a 1.172× speedup at 8k and 1.152× at 24k. At 24k, 41 kernels improved, 4 tied and 31 slowed down. The median speedup was 1.001×. Most of the gain came from a few large improvements.

The first two numeric columns give median microseconds per iteration in the 24k before/after run. Speedup divides previous time by current time. The last two columns use the pooled comparisons above.

| Kernel | Previous | Current | Speedup | Time / LLVM | Time / V8 |
|---|---:|---:|---:|---:|---:|
| `foreach_array_table` | 0.4143 | 0.0325 | 12.75× | 2.04× | 0.47× |
| `table_nested_index` | 0.1389 | 0.0131 | 10.58× | 1.54× | 1.35× |
| `hash_table_churn` | 0.5196 | 0.0553 | 9.40× | 0.96× | 0.50× |
| `rk4_oscillator` | 0.3853 | 0.0422 | 9.13× | 1.90× | 1.58× |
| `oo_method_loop` | 0.4235 | 0.1136 | 3.73× | 0.48× | 7.93× |
| `direct_call` | 0.0037 | 0.0036 | 1.03× | 0.57× | 0.96× |
| `branch_call` | 0.0028 | 0.0032 | 0.87× | 0.73× | 1.08× |
| `string_hash_parse` | 0.0183 | 0.0272 | 0.67× | 0.86× | 1.87× |
| `ini_config_parse` | 2.0054 | 2.0053 | 1.00× | 16.29× | 13.08× |
| `string_slice_search` | 0.8755 | 0.8749 | 1.00× | 10.52× | 9.01× |
| `string_rle_encode` | 1.1770 | 1.1831 | 0.99× | 7.47× | 8.31× |
| `delegate_proxy_props` | 0.0149 | 0.0153 | 0.97× | 11.85× | 0.10× |
| `oo_expr_ast_eval` | 0.0166 | 0.0175 | 0.95× | 11.23× | 1.24× |

In seven isolated pairs at 64k, `branch_call` took 20.0% longer. The slowdown in `string_hash_parse` reversed to a 1.135× speedup. The isolated speedups for table iteration, nested indexing, hash churn, the oscillator and the method loop were 12.60×, 9.88×, 8.85×, 8.79× and 3.80×. The eight application controls took 0.69% more time across five pairs at 240k and 0.21% more across nine pairs at 480k. There is no measured application speedup.

### First call and warmup

Each pass invokes all 76 kernels once in manifest order at full size. These are **milliseconds summed over calls**, so longer kernels have more influence. A separate interpreter run supplies checksums. Each row reports medians over five fresh processes, with alternating order within each pair. Process time includes loading sources, output and shutdown. Pass times exclude them. CPU 2 and CPU 6 hosted separate comparisons. Other tests ran on the same host during parts of this study.

| Runtime and base iterations | Pass 1 | Pass 2 | Pass 6 | All six passes | Process |
|---|---:|---:|---:|---:|---:|
| x86-64 8k, CPU 2 | 755.1 | 233.4 | 192.6 | 1,758.3 | 1,776.0 |
| LLVM 8k, CPU 2 | 2,155.8 | 639.4 | 166.6 | 3,859.3 | 3,880.0 |
| x86-64 24k, CPU 2 | 2,062.8 | 593.7 | 555.2 | 4,864.9 | 4,882.4 |
| LLVM 24k, CPU 2 | 5,341.5 | 1,133.9 | 380.1 | 8,246.2 | 8,265.5 |
| x86-64 24k, CPU 6 | 2,119.7 | 601.4 | 556.2 | 4,970.4 | 4,988.8 |
| Node/V8 24k, CPU 6 | 639.3 | 363.7 | 359.3 | 2,422.8 | 2,454.6 |

LLVM’s first pass took 2.59× the handwritten time at 24k. By the sixth pass LLVM was faster. V8 led from the first pass. The largest first-to-sixth reductions on x86-64 in the Node comparison were regex matching, JSON parsing and integer merge sort.

A separate x86-64 control on CPU 6 changed the JIT threshold from 1,000 to 1. The first pass went from 2,044 to 1,054 ms and the sixth from 545 to 550 ms. The first pass was 48% shorter. The sixth took about 1% longer. The main comparisons keep threshold 1,000.

### Compilation cost

The [warmup driver](../../tools/run_jit_warmup.py) measures latency with tracing disabled. Five additional pairs per size and duration use `SQGI_JIT_TRACE=compile`. The [compiler counters](../../Squirrel3/squirrel/jit/sqjit_compile_timer.h) include synchronous planning, rejected attempts and lazy checked mappings. They exclude parsing, waiting for the hotness threshold, loop discovery, executing machine code and VM teardown. The table gives cumulative milliseconds. We did not isolate V8 compilation time.

| Base iterations | x86-64 first pass | LLVM first pass | x86-64 all six | LLVM all six |
|---|---:|---:|---:|---:|
| 8k | 7.43 | 438.27 | 46.83 | 1,140.99 |
| 24k | 7.02 | 425.34 | 43.37 | 1,093.88 |

At 24k LLVM spent 60.6× as long compiling on the first pass. This explains only part of the first-pass latency gap. The [direct compiler probe](../../test/cpp/bench_sqjit_compile.cpp) accepted all seven functions on both backends. Its median compile time was 9.21 µs on x86-64 and 2,577.97 µs on LLVM, taking the median across functions after five process medians of nine compiles each. These small functions are a separate workload.

### What changed

* [V8’s inlining heuristic](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-inlining-heuristic.cc#L207-L222) avoids direct recursion. The [SQGI inliner](../../Squirrel3/squirrel/jit/sqjit_object_inline.cpp) tracks the original caller through expansion on x86-64 so a self-call can use native recursion. In nine alternating isolated pairs, median function and loop compilation for six passes of `oo_bst_dynamic` at 8k fell from 72.21 ms to 0.32 ms.
* [V8’s math reducer](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-call-reducer.cc#L890-L903) converts arguments before lowering numeric operations. SQGI guards the actual native function, receiver and argument types, converts integer inputs and calls the same unary or binary evaluator as the VM. Gemini 4 Neon suggested testing the [scalar compiler](../../Squirrel3/squirrel/jit/sqjit_backend_x64_scalar.cpp) for small math helpers. This keeps simple helper chains in scalar code.
* The [loop entry guard](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp) accepts a dead receiver temporary when its only writes copy the invariant receiver and the existing reference is that identical table. Other reference owners still trigger replay. The isolated second call of `direct_call` at 24k fell from 21.17 ms to 1.77 ms. The tree and receiver comparisons use intermediate builds recorded in the archive.
* The [private container compiler](../../Squirrel3/squirrel/jit/sqjit_backend_x64_arena.inc) shares string keys by content and length, checks for a shadowed `len`, and allows arrays to grow during iteration. For fixed tables it gets the exact key order from a temporary VM table. Each step reads the current value.

### Correctness and coverage

The [LLVM string compiler](../../Squirrel3/squirrel/jit/sqjit_llvm_strings.inc) used its own hash bucket order for `foreach`. The suite’s commutative sum hid this. An order-sensitive loop updating values disagreed with the interpreter on 3,840 of 4,096 inputs at threshold 1 and 3,121 at 1,000. LLVM now derives literal key order through `SQTable::Next` at compile time and reloads each value. If the compiler cannot prove a fixed set of keys it declines that specialization. The [regression](../../test/cpp/test_sqjit_objects.cpp) failed before the fix. It requires successful native execution of the fixed-table loop on both backends. A separate case checks the result after inserting and deleting keys through an alias. All headline LLVM comparisons were rerun after the fix. The archive keeps the earlier samples separately.

Both 4,096-input differential programs matched byte for byte in interpreter mode and at thresholds 1 and 1,000 on both builds. The 76 kernels at both sizes and eight applications at 240k also matched the interpreter. All 179 Linux Release tests passed. JIT runs passed 39/39 on x86-64 and 46/46 on LLVM, with 37/37 and 46/46 respectively under ASan/UBSan. Eight Win64 tests passed under Wine and three AArch64 tests under QEMU.

The 37-test x86-64 coverage run reached 11,793/12,951 JIT lines (91.06%), 745/785 functions (94.90%) and 17,771/28,731 branch outcomes (61.85%). It reached 291/292 changed executable lines. The uncovered line is the failure path for emitting a loop ownership guard. This build excludes LLVM-specific code and generated machine instructions.

### Reproduction

Use the [steady-state commands below](#reproducing-the-comparisons) with the current and previous binaries identified in the [archive](../../demo/benchmarks/results/bytecode-jit-x64-sequences-2026-12-12.json). The source study used V8 12.4.254.21. The timed version was Node v26.14.0 with V8 14.6.202.34-node.58. The additional Node cold-start driver is stored in the archive under `warmup.node_24000.driver`. Run it from the checkout with the x86-64 executable and output JSON path. The threshold control uses the same six passes on CPU 6 in alternating order at thresholds 1,000 and 1.

```sh
python3 tools/run_jit_warmup.py --x64 "$X64" --llvm "$LLVM" --cpu 2 --threshold 1000 --iterations 8000 --runs 5 --output warm.json
python3 tools/run_jit_warmup.py --x64 "$X64" --llvm "$LLVM" --cpu 2 --threshold 1000 --iterations 24000 --runs 5 --output warm-long.json
```

## Dynamic objects, arrays and parsers

**The handwritten backend took 1.405× LLVM's time and 1.398× Node/V8's time** on the same 76 kernels at 8,000 base iterations. **At 24,000 it took 1.669× LLVM's time and 1.764× V8's time.** The previous 8k checkpoint measured 2.45× and 2.48×. Parity remains open. This comparison weighs each kernel equally and excludes application workloads. [Measurements, source deltas and checksums](../../demo/benchmarks/results/bytecode-jit-x64-arena-2026-12-12.json)

### Time ratios and controls

Each 8,000-iteration run used three alternating pairs of fresh processes. Pooling uses the median across six samples **per kernel and per runtime**, followed by the geometric mean of the 76 x86-64 / reference ratios. The 24,000-iteration runs used five pairs each, giving ten samples per kernel and runtime. Use the longer runs to judge sustained performance. Ratios below one favor x86-64.

| Reference | 8k first | 8k repeat | 8k pooled | 24k first | 24k repeat | 24k pooled | Wins out of 76 at 8k / 24k |
|---|---:|---:|---:|---:|---:|---:|---:|
| LLVM | 1.408× | 1.405× | **1.405×** | 1.669× | 1.665× | **1.669×** | 23 / 22 |
| Node/V8 | 1.492× | 1.393× | **1.398×** | 1.740× | 1.767× | **1.764×** | 26 / 19 |

At 8k the handwritten backend beat both on eight kernels. Node's six `recursive_descent_expr` samples ranged from 0.092 to 3.101 µs. Its pooled ratio made x86-64 look 12.6× faster on that kernel. The longer comparison gave an x86-64 / Node ratio of 1.82×. Both sets of samples are retained.

Against the [preceding scalar build](#private-arrays-closures-and-recursive-calls), x86-64 achieved **1.752×** at 8k and **1.751×** at 24k. At 24k, 42 kernels ran faster, 2 tied and 32 ran slower. The median kernel speedup was 1.005×. Large improvements in a subset of workloads account for most of the geometric mean gain.

The eight application controls at 240,000 base iterations used **0.57% more time** overall. Two ran faster, one tied and five ran slower. The largest slowdown was `filter_stream` at 3.4%. At 480,000 base iterations, nine pairs measured a 1.0019× time ratio across the same eight applications. The kernel gains have yet to translate into a general application speedup.

Selected medians below are microseconds per iteration at 24k. Speedup divides the previous handwritten time by the new one. The reference columns use the pooled 24k comparisons.

| Kernel | Previous | Current | Speedup | Time / LLVM | Time / V8 |
|---|---:|---:|---:|---:|---:|
| `oo_dynamic_ast` | 1.0709 | 0.0380 | 28.15× | 0.76× | 0.08× |
| `oo_lru_cache` | 0.5863 | 0.0253 | 23.18× | 1.18× | 1.13× |
| `oo_bst_dynamic` | 0.3661 | 0.0170 | 21.59× | 1.75× | 2.39× |
| `oo_particle_pool` | 1.2635 | 0.0699 | 18.08× | 1.49× | 4.77× |
| `oo_scene_graph` | 2.6030 | 0.1546 | 16.84× | 1.57× | 0.53× |
| `oo_entity_simulation` | 2.4608 | 0.2091 | 11.77× | 1.38× | 1.33× |
| `nbody_step` | 1.5275 | 0.1466 | 10.42× | 1.14× | 4.02× |
| `array_sort_objects` | 3.0831 | 0.3855 | 8.00× | 1.40× | 1.24× |
| `json_mini_parse` | 5.1779 | 0.3481 | 14.88× | 2.03× | 1.72× |
| `recursive_descent_expr` | 2.8588 | 0.1525 | 18.75× | 2.25× | 1.82× |
| `string_glob_match` | 3.6389 | 0.2350 | 15.49× | 0.87× | 1.27× |
| `regex_nfa_match` | 7.1288 | 0.9690 | 7.36× | 1.69× | 1.10× |
| `shunting_yard_eval` | 3.3186 | 0.1978 | 16.78× | 1.36× | 0.84× |
| `quicksort_recursive` | 2.9972 | 0.4768 | 6.29× | 1.33× | 1.31× |
| `array_append` | 0.0257 | 0.0070 | 3.65× | 0.88× | 1.20× |
| `lu_solve_4x4` | 0.4351 | 0.2334 | 1.86× | 2.85× | 3.41× |
| `oo_expr_ast_eval` | 0.0163 | 0.0175 | 0.93× | 11.13× | 1.25× |
| `foreach_array_table` | 0.4221 | 0.4412 | 0.96× | 28.36× | 5.87× |
| `table_nested_index` | 0.1449 | 0.1460 | 0.99× | 16.75× | 14.81× |
| `ini_config_parse` | 2.1221 | 2.1466 | 0.99× | 16.66× | 12.58× |
| `string_slice_search` | 0.9058 | 0.9359 | 0.97× | 10.82× | 8.76× |
| `oo_method_loop` | 0.4493 | 0.4482 | 1.00× | 1.80× | 29.52× |
| `rk4_oscillator` | 0.3943 | 0.4059 | 0.97× | 16.80× | 14.12× |

The two largest kernel regressions in the 24k comparison were `oo_expr_ast_eval` and `foreach_array_table`. Seven isolated pairs at 64k measured 0.993× and 0.989× speedups respectively. The same controls measured 23.77× on the tree, 18.06× on particles, 18.40× on recursive descent, 10.52× on N-body and 11.27× on entities. Branch and float calls tied at the timer's precision.

### How the emitter works

* [V8 Maglev's x64 allocator](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/x64/maglev-assembler-x64.cc#L22-L70) checks the allocation limit inline and calls a runtime helper on overflow. SQGI applies that idea to private storage for a single invocation. The emitted constructor reserves a record and initializes its class and defaults. A byte offset identifies each instance across storage growth. Only scalar results leave the invocation. Reference counting elsewhere is unchanged.
* The [shared analysis](../../Squirrel3/squirrel/jit/sqjit_arena_plan.inc) follows constructors, methods and helpers until argument, field, element and result types settle. The [x86-64 emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_arena.inc) writes machine code directly. It handles derived receivers in base calls, polymorphic method selection, recursion, numeric array updates, guarded square roots, integer-keyed tables, immutable string literals and heap sort with a read-only comparator. LLVM has its own code generator.
* Private calls take an unboxed receiver and arguments from the caller's frame. A failed guard propagates to the wrapper, which destroys private storage before interpreter replay. Calls have a depth limit of 64 including the failing frame. [Storage management](../../Squirrel3/squirrel/jit/sqjit_arena_runtime.inc) limits additional capacity to 64 MiB. A callee can recycle arrays at return only when analysis excludes storing an array in another container or returning it. Strings have retained owners and checked unsigned byte indexing.
* The planner checks each root name used for a function, declines independently rebindable aliases of a class, and propagates short-circuit assignments only along the taken edge. It checks the return following a native tail call. Both backends now guard the correct numeric conversion delegate. LLVM retains dependencies of previously inlined helpers. A review with Gemini 4 Neon also identified an unsorted list of temporary writes from closure expansion. The list is now sorted before LLVM uses binary search.

### Verification

The [native-path tests](../../test/cpp/test_sqjit_objects.cpp) require successful compiled calls and exercise growth, relocation, deletion, nested arrays, recursion limits, method replacement, root aliases, helper replacement, numeric and string delegate changes, and interpreter replay after late faults. The 76 kernel checksums at both sizes and all eight application checksums matched the interpreter at thresholds 1 and 1,000 for both builds. A separate 4,096-row comparison exercised recursive objects, sorting with ties, table deletion, strings and short-lived arrays. All six outputs matched byte for byte.

Linux passed 179/179 Release tests, 39/39 x86-64 JIT tests, 37/37 x86-64 ASan/UBSan JIT tests, 46/46 LLVM JIT tests in both Release and ASan/UBSan builds, and 37/37 coverage tests. Eight Win64 tests passed under Wine and three AArch64 tests under QEMU. JIT line coverage reached 11,561/12,739 (90.75%), function coverage 738/778 (94.86%) and branch coverage 17,357/28,148 (61.66%). The new emitter reached 598/612 lines. Compiler coverage and sanitizers do not instrument the generated machine instructions.

### Where the time remains

At 24k, the method loop took 29.5× V8 time. Its constructor calls the array factory through an instance fallback. The handwritten array factory path currently accepts direct root lookups. The oscillator took 16.8× LLVM time and calls a sine helper four times per iteration. In the separate 24k traces, neither kernel compiled as a whole function. The table kernels below also had zero successful native loop executions.

The [table iteration](../../benchmarks/cases/foreach_array_table/foreach_array_table.nut) and [nested indexing](../../benchmarks/cases/table_nested_index/table_nested_index.nut) cases need string-keyed private tables and iteration. Iteration must preserve Squirrel's observable order. Two string-heavy cases spend time searching and slicing literal input. V8 specializes [slice](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-call-reducer.cc#L1165-L1206) and [indexOf](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-call-reducer.cc#L5493-L5539) after checking input types. A future SQGI implementation must preserve [Squirrel's missing result and invalid-range behavior](../../Squirrel3/squirrel/sqbaselib.cpp#L1456-L1502), including the difference between a match at offset zero and a failed search.

### Reproducing the comparisons

The [archive](../../demo/benchmarks/results/bytecode-jit-x64-arena-2026-12-12.json) identifies the dirty working tree, source patches relative to the previous checkpoint, compiler configurations, binary hashes, unchanged workload hashes, raw timing samples, native execution counters and the differential program. The source study used V8 12.4.254.21. The measured executable was Node v26.14.0 with V8 14.6.202.34-node.58. Use the frozen executables matching the shell variables, with five warmups and the default seed of 17.

```sh
for round in first repeat long long-repeat; do
    runs=3
    iterations=8000
    if [ "$round" = long ] || [ "$round" = long-repeat ]; then
        runs=5
        iterations=24000
    fi
    python3 tools/run_execution_benchmarks.py --baseline "$LLVM" --candidate "$X64" --runs "$runs" --iterations "$iterations" --cpu 4 --threshold 1000 --output "llvm-$round.json"
    python3 tools/run_sqgi_node_benchmarks.py --sqgi "$X64" --runs "$runs" --iterations "$iterations" --cpu 4 --threshold 1000 --output "v8-$round.json"
done
python3 tools/run_execution_benchmarks.py --baseline "$PREVIOUS" --candidate "$X64" --runs 3 --iterations 8000 --cpu 4 --threshold 1000 --output first.json
python3 tools/run_execution_benchmarks.py --baseline "$PREVIOUS" --candidate "$X64" --runs 5 --iterations 24000 --cpu 4 --threshold 1000 --output kernels.json
python3 tools/run_execution_benchmarks.py --baseline "$PREVIOUS" --candidate "$X64" --suite applications --runs 5 --iterations 240000 --cpu 4 --threshold 1000 --output apps.json
python3 tools/run_execution_benchmarks.py --baseline "$PREVIOUS" --candidate "$X64" --suite applications --runs 9 --iterations 480000 --cpu 4 --threshold 1000 --output apps-long.json
```

## Private arrays, closures and recursive calls

The handwritten x86-64 backend is **2.13× faster** than the preceding FFT build across the unchanged 76 kernels at 24,000 base iterations. It still takes **2.45× LLVM's time** and **2.48× Node/V8's time** at 8,000 base iterations. The parity goal remains open. [Timings, source changes, build hashes, checksums and native execution counts](../../demo/benchmarks/results/bytecode-jit-x64-scalar-2026-12-12.json)

### Measurements

Each reference comparison ran twice, with three alternating pairs per run. The pooled column uses each workload's six samples per runtime, divides the median x86-64 time by the reference median, then takes the geometric mean over workloads. Lower is better. The preceding report measured 5.37× LLVM and 5.84× V8.

| Reference | First run | Repeat | Pooled time ratio | Kernels faster on x86-64 |
|---|---:|---:|---:|---:|
| LLVM | 2.45× | 2.46× | **2.45×** | 18/76 |
| Node/V8 | 2.60× | 2.43× | **2.48×** | 21/76 |

Against the previous x86-64 executable, three pairs at 8,000 base iterations measured **2.224×**. Five pairs at 24,000 measured **2.126×** with 56 faster, 1 tied and 19 slower. Across eight application controls, five pairs at 240,000 measured **0.14% less time**. The x86-64 backend beat both references on 9 kernels, including `recursive_tak`, `mergesort_int` and `array_write`. Every workload receives equal weight. The median kernel speedup was 1.017×. Large improvements in a smaller group of kernels drive the geometric mean. Processes were pinned to CPU 4. Other cores ran builds and correctness tests during some pairs, and the archive includes host snapshots for SQGI comparisons.

Selected median times are in microseconds per iteration at 24,000 base iterations. The speedup column divides previous time by current time. The final two columns use the separate pooled reference runs at 8,000. Ratios below one in those columns favor x86-64.

| Kernel | Previous | Current | Speedup | Time / LLVM | Time / V8 |
|---|---:|---:|---:|---:|---:|
| `array_higher_order` | 1.6407 | 0.0307 | 53.36× | 1.06× | 0.10× |
| `try_catch_hot_guard` | 0.1358 | 0.0068 | 19.87× | 1.93× | 0.61× |
| `oo_expr_ast_eval` | 1.2091 | 0.0168 | 71.83× | 9.53× | 1.05× |
| `vector` | 0.0619 | 0.0606 | 1.02× | 0.02× | 0.46× |
| `generator_stream` | 1.0115 | 0.0149 | 68.00× | 2.73× | 0.12× |
| `closure_stateful_prng` | 0.1479 | 0.0020 | 73.96× | 1.39× | 0.32× |
| `delegate_proxy_props` | 0.7826 | 0.0157 | 49.95× | 10.70× | 0.09× |
| `oo_ring_queue` | 2.9211 | 0.0680 | 42.93× | 0.80× | 3.13× |
| `recursive_tak` | 20.3721 | 0.8479 | 24.03× | 0.80× | 0.85× |
| `sieve_primes` | 0.5321 | 0.1060 | 5.02× | 0.80× | 1.07× |
| `knapsack_01_dp` | 2.8730 | 0.9303 | 3.09× | 0.96× | 1.07× |
| `array_write` | 0.0050 | 0.0019 | 2.69× | 0.13× | 0.81× |
| `binary_search` | 0.2387 | 0.2442 | 0.98× | 1.57× | 1.91× |
| `float_call` | 0.0035 | 0.0035 | 1.00× | 1.56× | 2.22× |

**Isolated controls.** The controls below used seven pairs at 64,000 base iterations. The speedup divides the previous median by the current median. Values below one indicate regressions.

| Control | Speedup |
|---|---:|
| `bytecode_stack_vm` | 0.957× |
| `dynamic_key_get_set` | 0.981× |
| `oo_method_loop` | 0.982× |
| `oo_lru_cache` | 0.989× |
| `float_call` | 1.000× |
| `binary_search` | 1.001× |
| `closure_map_reduce` | 1.008× |
| `base64_roundtrip` | 1.019× |
| `branch_call` | 1.164× |
| `array_write` | 2.610× |
| `sieve_primes` | 4.975× |
| `try_catch_hot_guard` | 20.744× |
| `array_higher_order` | 47.335× |

An intermediate build regressed `float_call` by 10.0% when the new policy replaced a native loop with a whole-function entry. The final policy keeps that loop, which already does all the work between the literal initializers and the return. The trace shows eight successful loop executions again.

A separate seven-pair check at 32,000 measured 23.24× on `recursive_tak`. Nine pairs at 128,000 measured 1.68× on `oo_ring_queue` against an intermediate build before indexed storage. That comparison also includes later compiler changes.

### What changed

* **Hot loops.** Successful loop compilation stopped the VM counting backedges. The enclosing function could stay cold indefinitely. The first header visit precedes the first backedge, so a threshold of 1,000 can leave the counter at 999. The next frame can now try whole-function compilation with the original arguments. A transient rejection can retry immediately after the VM constructs and locks a class. This follows the broader idea of accounting for loop work in [V8 tiering](https://github.com/v8/v8/blob/12.4.254.21/src/execution/tiering-manager.cc#L472-L558). [SQGI entry policy](../../Squirrel3/squirrel/jit/sqjit.cpp)
* **Private data.** The x86-64 backend now shares scalar inlining, closure, array and object analysis with LLVM. [V8 escape analysis](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/escape-analysis.cc#L620-L675) tracks fields of objects that cannot escape. [Maglev context slots](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L2437-L2469) inspired keeping shared captures in one private slot and separate factory invocations in distinct slots. SQGI keeps class and helper identities weak, validates them at entry and compacts the reachable code before x86-64 emission. [Scalar plan](../../Squirrel3/squirrel/jit/sqjit_backend_x64_scalar.cpp) · [Closure analysis](../../Squirrel3/squirrel/jit/sqjit_local_closure.cpp)
* **Indexed storage.** A dynamic index into a fixed, private integer array used to generate one comparison per possible element. The emitter now keeps the range contiguous, checks the index with one unsigned comparison and uses scaled addressing. This follows [Maglev's element bounds checks](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L4603-L4616). A store invalidates constants across every potentially changed cell. Out-of-range indices replay the original bytecode. [Graph lowering](../../Squirrel3/squirrel/jit/sqjit_local_graph.cpp) · [Emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_emit.cpp)
* **Array callbacks.** [V8’s filter reducer](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-call-reducer.cc#L1918-L1975) records the state before and after a callback so recovery can avoid repeating effects. [SQGI’s reduction pass](../../Squirrel3/squirrel/jit/sqjit_array_reduce.inc) combines an optional filter and map with a seeded reduction only for private arrays, dead intermediate results and simple local callbacks without captures, control flow or visible effects. SQGI preserves its own argument order and checks the delegate methods at each entry. The 8,000-iteration trace including warmups fell from 770,200 direct calls per callback to 130,200. The outer function completed five native executions, up from zero. The inliner forwards argument copies inside each basic block, invalidating a copy whenever either slot changes.
* **Caught errors.** Maglev [records a merge state for each handler](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L839-L855) and [propagates the parent handler to inlined callees](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L6031-L6043). After inlining, [SQGI’s shared pass](../../Squirrel3/squirrel/jit/sqjit_scalar_inline.cpp) checks that incoming paths agree on the active handler stack. A caught scalar throw records a private value and branches to the handler. The x86-64 path supports integers. LLVM also preserves floating-point and Boolean tags. The 8,000-iteration trace of `try_catch_hot_guard` recorded six successful native executions after warmup began, up from zero. The VM handles uncaught errors, exception notifications, managed prior errors and unsupported operations. [VM behavior](../../Squirrel3/squirrel/sqvm.cpp#L1883-L1922)
* **Recursion.** Like [Maglev's CallSelf](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-graph-builder.cc#L7293-L7317), SQGI recognizes calls back to a guarded target. A private entry takes up to three unboxed integers. Tail calls reuse the frame. Other calls have a 64-frame budget with at most 512 bytes of locals per frame. Depth or arithmetic failures propagate to the outer entry before any result is published. [Private calling convention](../../Squirrel3/squirrel/jit/sqjit_backend_x64_self.inc)

The source study used V8 12.4.254.21. The timed runtime was Node v26.14.0 with V8 14.6.202.34-node.58. SQGI still uses its own object model and reference counting.

### Correctness and coverage

An integer could reach a call site alongside a closure and be mistaken for the closure's internal tag. The new dataflow analysis propagates the ordinary-value alternative through branches and array elements. Two delegated lookup regressions reproduced on LLVM. A later `setdelegate` could resolve an earlier missing key, and a table's own `setdelegate` field could be ignored. Shared lowering now requires an unshadowed initialization before lookup. The dynamic signed division path guards both zero and −1 before hardware division so the VM handles minimum-integer overflow and remainder semantics.

An LLVM function that threw `41` and returned `42` from the catch block lost the value `41` from `sq_getlasterror`. The standalone host probe reproduced that difference on the preceding LLVM build. Both backends now defer publication until successful return. A later guard failure preserves the prior error and result, and a no-throw path leaves the error alone. Tests cover nested throws, ignored catch variables, host notifications, typed errors and late division failure. [Shared tests](../../test/cpp/test_sqjit_objects.cpp) · [LLVM publication](../../Squirrel3/squirrel/jit/sqjit_backend_llvm.cpp)

The [object plan regressions](../../test/cpp/test_sqjit_object_plan.cpp) call the native artifacts directly for 21 unchanged benchmark programs at multiple lengths including zero. A test for an unrelated local closure reproduced a compiler mistake that replaced the closure with zero. The reducer now requires every closure placeholder to have a proven use in the reduction. Other tests cover replaced delegates, empty filters, unseeded reductions, callbacks with side effects, alias changes, factory independence, invalidation after rebinding and collection, bounds failures, release timing and recursive replay. The [arithmetic regressions](../../test/cpp/test_sqjit_leaf.cpp) exercise native calls and loops. Both backends at thresholds 1 and 1,000 matched the interpreter on all 76 kernel checksums at 8,000 and 24,000 and all eight application checksums at 240,000. Two additional sets of 4,096 inputs exercised two private buffers, shared captures, mixed tail and non-tail recursion, signed divisors, a three-stage array reduction and nested catches. Both backends at thresholds 1 and 1,000 matched the interpreter. The sources and output hashes are in the archive. These runs include guard fallback. The direct native tests separately require machine-code execution.

Linux passed 179/179 release tests under Xvfb, 37/37 ASan/UBSan JIT tests, 46/46 LLVM JIT tests in both release and ASan/UBSan builds and 37/37 coverage JIT tests. Eight Win64 tests ran under Wine and three AArch64 core tests under QEMU. GCC measured **1093/1104 changed executable lines** including code moved from LLVM into shared passes. The coverage build excludes LLVM-only code. Overall coverage reached **9,966/11,096 lines (89.82%)**, **667/707 functions (94.34%)** and **15,416/25,272 branch outcomes (61.00%)**. The new scalar plan reached 157/157 lines and the callback pass reached 147/147. The callback pass still has 99 untested branch outcomes. The overall denominator now includes shared passes previously linked only by LLVM. [Coverage reader](../../tools/jit_coverage.py)

### Remaining gaps

The largest time ratios against LLVM were `recursive_descent_expr` (44.4×), `oo_bst_dynamic` (41.0×), `json_mini_parse` (30.1×). Against Node/V8 they were `oo_particle_pool` (75.5×), `oo_bst_dynamic` (45.8×), `oo_dynamic_ast` (44.1×). The repeated slowdowns cluster around object graphs, parsing and dispatch. A priority for the next pass is allocating private dynamic objects in bounded storage and compiling calls between methods. The [LLVM object arena](../../Squirrel3/squirrel/jit/sqjit_llvm_arena_oo.inc) already represents local objects with an index into a field array. The guards must preserve class identities, construction order and escape behavior.

### Reproduction

Use frozen release executables named by the variables below. The baseline SHA-256 matches the preceding FFT report. Each process used CPU 4 with five warmups. Repeat the two reference commands with distinct output paths to collect the second group of three pairs.

```sh
python3 tools/run_execution_benchmarks.py --baseline "$PREVIOUS" --candidate "$X64" --runs 5 --iterations 24000 --cpu 4 --threshold 1000 --output kernels.json
python3 tools/run_execution_benchmarks.py --baseline "$PREVIOUS" --candidate "$X64" --suite applications --runs 5 --iterations 240000 --cpu 4 --threshold 1000 --output applications.json
python3 tools/run_execution_benchmarks.py --baseline "$LLVM" --candidate "$X64" --runs 3 --iterations 8000 --cpu 4 --threshold 1000 --output llvm.json
python3 tools/run_sqgi_node_benchmarks.py --sqgi "$X64" --runs 3 --iterations 8000 --cpu 4 --threshold 1000 --output v8.json
```

## Radix-2 FFT and native loop exits

The unchanged 16-point FFT ran **8.95× faster** on the handwritten x86-64 backend in nine alternating pairs at 32,000 base iterations (16.125 → 1.802 µs). Seven pairs at 64,000 measured **9.13×** (16.492 → 1.807 µs). At 8,000 iterations the final trace recorded 3,758 successful native loop entries and 10 guard failures. The previous build recorded 368,742 successes and 33,497 failures. Compiling the outer loop removed repeated trips through the interpreter to enter inner loops. Both builds returned 512000 at that length. [Paired measurements, build hashes, source differences and traces](../../demo/benchmarks/results/bytecode-jit-x64-fft-2026-12-12.json)

| Comparison | Result |
|---|---|
| Previous and final x86-64, 76 kernels | **1.050×** geometric mean speedup at 24,000 base iterations, with 40 faster, 1 tied and 35 slower. |
| Previous and final x86-64, eight applications | **0.3% less time** by geometric mean at 240,000 base iterations. |
| LLVM and final x86-64 | LLVM led by **5.37×** across the suite. FFT took 0.557 µs on LLVM and 1.791 µs on handwritten x86-64. |
| Node/V8 and final x86-64 | V8 led by **5.84×** across the suite. FFT took 0.383 µs on V8 and 1.868 µs on handwritten x86-64. |

Ray-sphere intersection also improved **5.40×**. Most kernels changed much less. The median workload speedup was **1.001×**. The suite and application runs used five alternating pairs on a 12th Gen Intel(R) Core(TM) i7-12700. The LLVM and Node comparisons used three pairs at 8,000 base iterations. All reported timing runs used CPU 4, five warmups and an SQGI JIT threshold of 1,000. Isolated seven-pair controls at 64,000 measured `binary_search` **0.857×**, `fsm_dispatch` **0.882×**, `grid_2d_life` **0.909×** against the previous x86-64 build. All three slowdowns repeated in isolation. At 8,000 iterations both builds recorded identical successful native loop counts on binary search (946), finite-state dispatch (974) and Grid Life (1,670), with zero failed guards on all three. The cost that remains on their successful paths has yet to be isolated. [Paired measurements, build hashes, source differences and traces](../../demo/benchmarks/results/bytecode-jit-x64-fft-2026-12-12.json)

Three experiments explained the FFT gain. Native numeric negation admitted the butterfly stage and improved FFT by **3.50×**. The integer instruction wraps the minimum value and the floating-point instruction flips only the sign bit, preserving signed zero and NaN payloads. Keeping independent 64-bit undo masks for two small arrays improved FFT by another **1.05×** in two nine-pair runs. Each entry still checks ownership and a resize invalidates both masks. Finally, changing the order of a multiplication in an external copy of the benchmark exposed a different bytecode shape for `cos`. Recognizing the original register-key call gave **2.44×** over the two-array build before exit hardening. The native call checks the actual math closure and journals the VM temporary before evaluating arguments. [Native call lowering](../../Squirrel3/squirrel/jit/sqjit_backend_x64_calls.cpp) · [Array write log](../../Squirrel3/squirrel/jit/sqjit_write_log.cpp)

Sparkplug’s direct bytecode emission and its attention to interpreter-visible frames informed these changes. Gemini 4 Neon identified a zero-trip exit that could read a never-initialized native scratch slot. A direct entry test reproduced it. The first fix guarded every owning scratch at exit, causing completed array loops to replay. The final x86-64 emitter records which scratch slots were assigned on the path taken and which values it can copy back. A skipped assignment preserves the original VM slot. The emitter also materializes a folded integer before marking its VM slot as publishable. This removed all guard failures from the 8,000-iteration Grid Life, knapsack and binary-search diagnostics. For a loop that acquires or drops a reference, an exit must also preserve the object a weak reference will see. Direct regressions verify that an array or string assignment retains the exact object, a later failed guard restores both the old reference and the prior heap write, and successful exit releases the displaced owner. The floating-point register cache now spills on fallthrough before the shared exit label. A zero-trip branch reaches the value saved by its own predecessor. Parameters, live outputs and captured locals retain their values, including when the interpreter resumes at a throw. [V8 Sparkplug design](https://v8.dev/blog/sparkplug) · [Native loop compiler](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp)

The interpreter, JIT threshold 1 and JIT threshold 1,000 agreed on every kernel at two lengths and all eight applications. Linux passed **179/179** release tests, **37/37** ASan/UBSan JIT tests and **46/46** LLVM JIT tests. Seven Win64 tests passed under Wine and four AArch64 tests passed under QEMU. Coverage reached **196/198 changed executable lines**. Across the measured Linux x86-64 JIT, **7433/8414 lines (88.34%)** and **10886/18174 branch outcomes (59.90%)** were covered. The two uncovered lines are defensive compiler checks for a published slot that reaches the exit without an entry load or with an unsupported type. [Native scalar and replay tests](../../test/cpp/test_sqjit_float_cache.cpp) · [Undo-log regressions](../../test/cpp/test_sqjit_write_log.cpp)

Build both x86-64 revisions in Release mode with `SQ_ENABLE_JIT=ON` and `SQGI_BYTECODE_JIT_BACKEND=AUTO`. Set `BEFORE` and `AFTER` to their executable paths and run the following from the repository root.

```sh
python3 tools/run_execution_benchmarks.py --baseline "$BEFORE" --candidate "$AFTER" \
    --case fft_radix2 --iterations 32000 --runs 9 --cpu 4 --threshold 1000 --output fft.json
```

## Borrowing dynamic string keys

The final x86-64 build ran **dynamic key get/set 1.32× faster** and **closure map/reduce 1.24× faster** than the x86-64 build at the start of this investigation. Eleven alternating pairs measured 0.022104 → 0.016795 µs at one million iterations and 0.086109 → 0.069305 µs at 128,000, respectively. Nine further pairs measured **1.313×** and **1.232×**. Closure map/reduce also beat the build preceding the floating-point regression by **1.037×**. [Paired timings, interpreter checksums, source differences and native traces](../../demo/benchmarks/results/bytecode-jit-x64-counted-closures-2026-12-12.json)

The closure-only build had made dynamic key get/set 6.0% slower, despite emitting the same loop instructions apart from absolute addresses. Each dynamic integer read wrapped its string key in a temporary owning `SQObjectPtr`. The array, table or native write log already held the key alive, and raw member lookup can neither invoke user code nor drop that owner. A borrowed `SQObject` now carries the key through the existing hash and equality lookup. Dynamic writes still retain the key in the undo log. This read change alone improved the million-iteration workload by **1.404×** against the closure-only executable. [Integer member helper](../../Squirrel3/squirrel/jit/sqjit_backend_x64_helpers.cpp) · [Raw member lookup](../../Squirrel3/squirrel/sqmemberslot.h)

| Comparison | Final build result |
|---|---|
| Previous and final x86-64, 76 kernels | **1.0013×** pooled geometric mean across two five-pair runs at 24,000 base iterations. The individual runs measured 0.9996× and 1.0086×. The final build won 31, tied 0 and lost 45. |
| Previous and final x86-64, eight applications | **1.009×** geometric mean speedup in five pairs at 240,000 base iterations. |
| LLVM and final x86-64 | LLVM led by **5.75×** across 76 kernels, winning 67. |
| Node/V8 and final x86-64 | V8 led by **5.95×** across 76 kernels, winning 69. |

The two largest slowdowns in the first suite run were `string_hash_parse` and `closure_event_bus`. An isolated nine-pair run of `closure_event_bus` measured **1.006×**. An isolated nine-pair run of `string_hash_parse` measured **0.990×**. All measurements used CPU 4 and threshold 1,000. The LLVM and Node comparisons used three pairs at 8,000 base iterations. The previous x86-64 executable is identified by its SHA-256 in the archive. To reproduce the targeted result with frozen release binaries, run the following from the repository root.

```sh
python3 tools/run_execution_benchmarks.py --baseline "$BEFORE" --candidate "$AFTER" \
    --case dynamic_key_get_set --iterations 1000000 --runs 11 --cpu 4 --threshold 1000 --output keys.json
```

Direct helper regressions use equal strings with distinct storage, embedded NULs, table and instance fields, a weak reference, a delegated member and a type guard that must preserve its output. Interpreter checksums matched across all 76 kernels at two lengths and eight applications with both JIT thresholds. Linux passed **179/179** release tests, **37/37** ASan/UBSan JIT tests and **46/46** LLVM JIT tests. Six Win64 tests passed under Wine and three AArch64 core tests passed under QEMU. Together the closure and key changes covered **64/64 changed executable lines**. The measured Linux x86-64 JIT covered **7,274/8,260 lines (88.06%)** and **10,563/17,710 branch outcomes (59.64%)**. [Member lookup regressions](../../test/cpp/test_sqjit_member_plan.cpp) · [Coverage reader](../../tools/jit_coverage.py)

## Counted loops and integer closures

Closure map/reduce recovered the slowdown introduced by floating-point predicates. Eleven paired processes at 128,000 iterations measured **0.085445 → 0.068859 µs per outer iteration**, a **1.241×** speedup. Against the executable from before the regression, the same experiment measured **1.048×**. Each build returned 107519136. [Timings, checksums, build hashes and source differences](../../demo/benchmarks/results/bytecode-jit-x64-counted-closures-2026-12-12.json)

The backedge in `apply_sum16` targets the instruction that reloads the bound 16. The old generated code checked ownership of the VM temporary on each of the 16 trips. The compiler now compares against the immediate and lets proven scalar backedges skip the ownership check. The first visit still handles an owning temporary even when the body never runs. The bound is written on the common path so either successor and an interpreter resuming at loop exit can read it. This change alone measured **1.116×** in seven paired runs.

An inlined integer leaf can now reuse its preceding arithmetic result in RAX. A captured integer with a single arithmetic consumer can be read from its guarded snapshot. Both optimizations respect control-flow joins and later uses of the captured value. This reduced closure time by a further **1.057×** against the loop change alone. SQGI emits both changes directly from its existing bytecode. V8’s Ignition describes keeping successive expression results in an accumulator, and Sparkplug provides the precedent for local optimization during baseline emission. [Ignition accumulator](https://v8.dev/blog/ignition-interpreter) · [Sparkplug bytecode compilation](https://v8.dev/blog/sparkplug)

| Comparison | Result |
|---|---|
| Previous and updated x86-64, 76 kernels | At the standard threshold of 1,000, two five-pair runs measured **1.0% more time** and **0.0% more time** across kernels. Pooling the ten samples per build gave **0.997×**, with 23 faster and 0 tied. At threshold 1 a separate five-pair run measured **0.999×**. |
| Eight applications | Five pairs at 240,000 base iterations gave **0.2% more time** at threshold 1,000. |
| LLVM and updated x86-64 | LLVM won **66/76**, with a **5.80×** geometric mean lead. Closure map/reduce took 0.037625 µs on LLVM and 0.062750 µs on x86-64. |
| Node/V8 and updated x86-64 | V8 won **72/76**, with a **6.10×** geometric mean lead. Closure map/reduce took 0.014494 µs on V8 and 0.069500 µs on x86-64. |

Both backend comparisons used three alternating pairs at 8,000 iterations and threshold 1,000. For the three slowest kernels in the first standard-threshold suite, seven isolated pairs at 64,000 measured `dynamic_key_get_set` 0.959×, `table_nested_index` 1.016×, `foreach_array_table` 1.013×. Nine longer pairs measured **0.943×** for dynamic key get/set at one million iterations and **1.002×** for closure event bus at 256,000 and threshold 1. Dynamic key get/set installed one 1,623-byte native region in each diagnostic run. Its disassembly matched after masking absolute addresses. The isolated closure map/reduce repeat at 256,000 measured **1.227×**. [Timings, checksums, build hashes and source differences](../../demo/benchmarks/results/bytecode-jit-x64-counted-closures-2026-12-12.json)

The interpreter and both JIT thresholds agreed on every checksum and iteration count for 76 kernels at two lengths and eight applications. A new regression reproduces a stale value on the preceding executable when a native region ends at a literal load and the next interpreter instruction consumes it. Immediate lookahead now stops at the last compiled instruction. Direct native tests cover signed bounds, both live successors, first-entry ownership, a separate predecessor of the comparison, and inlined arithmetic with reused captures and branch joins. Linux passed **179/179** release tests, **37/37** ASan/UBSan JIT tests and **46/46** LLVM JIT tests. Six MinGW test executables passed under Wine. Linux x86-64 coverage reached **50/50 changed executable lines**, **7,272/8,259 JIT lines (88.05%)** and **10,561/17,712 branch outcomes (59.63%)**. [Comparison and region-exit regressions](../../test/cpp/test_sqjit_float_cache.cpp) · [Inlined closure regressions](../../test/cpp/test_sqjit_leaf.cpp)

Gemini 4 Neon reviewed the backedge and capture conditions in the persistent `agy` session and suggested varying the inner trip count to locate the remaining cost. With a parameterized bound and one compiled inner function, nine fresh processes measured **54.81, 66.07 and 112.05 ns** per outer iteration at 0, 16 and 64 trips. The zero-trip measurement includes the outer loop, argument setup, call, entry checks and return. It accounts for **83%** of the sixteen-trip time. A second probe kept the returned value identical across four zero-trip variants. It measured **29.69 ns** without the call, **48.81 ns** with an arithmetic callee, **51.55 ns** with a loop header and **55.37 ns** with the capturing callback. These are whole-iteration measurements across different generated functions. The archive includes the fixtures, samples and native traces. [Timings, checksums, build hashes and source differences](../../demo/benchmarks/results/bytecode-jit-x64-counted-closures-2026-12-12.json)

## Native floating-point predicates

Mandelbrot took **0.078516 µs per iteration**, down from **0.687484 µs** in nine alternating pairs at 64,000 iterations, a **8.76×** speedup. The handwritten backend previously declined the outer loop when it reached the floating-point comparison in `k < 32 && zx*zx + zy*zy <= 4.0`. Compiling the comparison as a Boolean lets the whole outer loop run natively. With tracing enabled, five warmups and one measured call all entered the compiled loop, with zero guard failures. Both builds returned **702202**. [Samples, checksums, binary hashes and native counters](../../demo/benchmarks/results/bytecode-jit-x64-float-comparisons-2026-12-12.json)

| Compared builds and workloads | Measured result |
|---|---|
| Previous and updated x86-64, 76 kernels | **1.019×** geometric mean speedup in five pairs at 24,000 base iterations. The updated build won 32, tied 3 and lost 41. Excluding Mandelbrot, the other 75 took **1.0% longer** by geometric mean. |
| Previous and updated x86-64, eight applications | **1.3% longer** by geometric mean in five pairs at 240,000 base iterations. The updated build won 2/8. |
| Closure map/reduce | Seven isolated pairs at 64,000 confirmed a regression from **0.071438 to 0.086844 µs**, or **21.6% longer**. |
| LLVM and updated x86-64, 76 kernels | LLVM won **66/76** and led by **5.83×** by geometric mean. On Mandelbrot it took **0.036125 µs** against x86-64’s **0.075250 µs**. |
| Node/V8 and updated x86-64, 76 kernels | V8 won **73/76** and led by **6.15×** by geometric mean. On Mandelbrot it took **0.025351 µs** against x86-64’s **0.073625 µs**. |

The backend comparisons used three pairs at 8,000 base iterations. All table rows used CPU 4, five warmups and an SQGI JIT threshold of 1,000. Each workload has equal weight in the geometric means. Checksums for all 76 kernels at both 8,000 and 24,000 base iterations and all eight applications at 240,000 also matched the interpreter at JIT thresholds 1 and 1,000. To repeat the isolated measurement, run `python3 tools/run_execution_benchmarks.py --baseline /path/to/previous/sqgi --candidate /path/to/updated/sqgi --case mandelbrot --cpu 4 --iterations 64000 --runs 9 --threshold 1000 --output mandelbrot.json`. [Kernel comparison runner](../../tools/run_execution_benchmarks.py) · [Node comparison runner](../../tools/run_sqgi_node_benchmarks.py)

The relevant Sparkplug technique is to emit the operation directly from bytecode and preserve the state the interpreter expects at a tier transition. SQGI now shares comparison lowering between native functions and loops. SQGI’s own ordering matters here. For two floats, the interpreter tests identical bits first. For unequal bits, it returns −1 when the left operand is numerically less and +1 otherwise. Consequently, opposite signs of zero compare as greater in either order, and identically encoded NaNs compare as equal. For mixed integer and float operands it converts the integer numerically. The emitter keeps that conversion in a scratch slot so a later bytecode still sees the original integer. [V8’s Sparkplug design](https://v8.dev/blog/sparkplug) · [SQGI comparison implementation](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp)

In original function and loop bytecode, a floating-point conditional jump also writes its result to the VM temporary. An integer conditional jump writes only when the temporary owns a reference. The code records that write in the same undo log as heap updates, checks whether dropping the previous reference would run observable destruction, and restores the original owner on a later guard failure. A scalar-only region creates the log on its first actual write. At an integer loop header, backedges proven to carry a non-owning temporary can skip publication. A reference-owning first iteration still performs it, including on a zero-trip loop. Gemini 4 Neon identified the VM temporary as a review point and suggested separating the first visit from these backedges. [Interpreter](../../Squirrel3/squirrel/sqvm.cpp) · [Undo log](../../Squirrel3/squirrel/jit/sqjit_write_log.cpp)

Regressions execute compiled functions and loop regions directly and compare all four relational operators with the VM. Inputs include both signs of zero, equal and distinct NaN payloads, infinities, subnormals, integers above 2⁵³ and integer extrema. A separate test resumes the interpreter after a refused native release and checks the release hook’s bytecode position. Other cases check an enclosing transaction, an aliased destination and rollback after a heap store. A regression also exercises a conditional jump inside an inlined leaf. If the caller cannot prove the temporary is scalar, a runtime guard checks it before the leaf executes. Both the original comparison tests and the inlined-owner test failed before their corresponding fixes. Linux passed **179/179** release tests, **37/37** ASan/UBSan JIT tests and **46/46** LLVM JIT tests. Six MinGW x86-64 test programs passed under Wine. Coverage reached **213/213 changed executable implementation lines in the Linux build**, **7,242/8,229 JIT lines (88.01%)** and **10,467/17,590 branch outcomes (59.51%)**. [Native regression tests](../../test/cpp/test_sqjit_float_cache.cpp) · [Coverage reader](../../tools/jit_coverage.py)

The Win64 emitter touches the final stack address after reserving a native frame. This keeps the helper’s outgoing argument space adjacent to a probed page even when the frame size falls just below a page boundary. Encoding tests cover allocations on either side of 4 KiB and 8 KiB in both ABI configurations. [Emitter regression](../../test/cpp/test_sqjit_x64_emit.cpp) · [Microsoft x64 stack allocation conventions](https://learn.microsoft.com/en-us/cpp/build/prolog-and-epilog?view=msvc-170)

At this stage, closure map/reduce was the largest isolated regression. Diagnostics recorded 383,258 successful direct calls to `apply_sum16`. A separate instrumented run counted 384,142 comparison-frame setups, zero temporary publications and zero lazy journal constructions across warmups and measurement. Inlining the temporary lookup changed its median by only 0.3% in seven pairs. Extra float-register caching also failed to improve Mandelbrot. The reported build excludes both experiments. [Probe counts and experiment samples](../../demo/benchmarks/results/bytecode-jit-x64-float-comparisons-2026-12-12.json)

## Profiling overhead and class lifetime in float methods

The updated handwritten x86-64 build improved the geometric mean across the 76 kernels by **1.034×** at 8,000 base iterations and **1.034×** at 24,000. The eight application workloads improved by **1.033×** at 240,000. Runs alternated the preceding call-window build and this build on CPU 4, with five warmups and a JIT threshold of 1,000. Every workload has equal weight. [Per-process samples, binary hashes, checksums and probe](../../demo/benchmarks/results/bytecode-jit-x64-feedback-2026-12-12.json)

| Workload or comparison | Measurement |
|---|---|
| Six-entity simulation, 64,000 iterations | 2.487 → **2.389 µs** per iteration in nine pairs. An earlier nine-pair run measured 2.575 → 2.455 µs. |
| 76 kernels, 8,000 / 24,000 iterations | Seven pairs at the shorter length and five at the longer length. The updated build had strictly lower medians on 60 / 70 kernels respectively. |
| GCD/Collatz and Dijkstra | GCD/Collatz was 2.8% slower in the shorter suite and 1.0% slower in nine isolated pairs at 64,000. Dijkstra changed from 1.7% slower to 1.8% faster in the longer isolated run. |
| Direct calls and bytecode stack VM | At 24,000 iterations the suite measured 3.2% and 1.8% regressions respectively. Seven isolated pairs at 64,000 measured 1.013× and 0.993×. |
| Default Node/V8 and LLVM, 76 kernels | V8 led x86-64 by **5.69×**, winning 70/76. LLVM led by **5.89×**, winning 66/76. Each comparison used three alternating pairs at 8,000 base iterations. |
| Peak resident memory | 59,000 → **55,128 KiB** median across nine processes per build with 800 arithmetic functions warmed for 80 calls each. The fixture and process readings are in the archive. |

### Changes in the measured build

SQGI’s handwritten compiler determines operand types and member layouts from the live frame at compilation. The interpreter had also been allocating per-bytecode profiles and checking whether to sample arithmetic, calls, returns and member accesses. The x86-64 build now skips those profiles. Its JIT statistics and hotness counters still operate. LLVM’s general tier consumes the profiles and its regression test verifies the arithmetic type samples. V8’s Maglev similarly has an explicit consumer for the feedback it collects. [SQGI entry policy](../../Squirrel3/squirrel/jit/sqjit.cpp) · [LLVM regression](../../test/cpp/test_sqjit_llvm_regressions.cpp) · [Maglev’s use of feedback](https://v8.dev/blog/maglev#known-node-information)

An instance-field getter with a literal key can replace the class retained by the interpreter’s member cache. Dropping the final reference can invoke a host release hook between two bytecode operations. Gemini 4 Neon flagged this when reviewing the native float-method path. The regression failed against the preceding build. It gives two getter sites the last two references to a different class and installs a hook that observes and changes the receiver’s field. The native guard exits before the first store. The interpreter then runs the hook at the final getter, after reading its return value. The next call succeeds through the same native entry. [Native guard](../../Squirrel3/squirrel/jit/sqjit_backend_x64_float_method.inc) · [Cache and native-path regressions](../../test/cpp/test_sqjit_member_plan.cpp)

The straight-line float emitter now reuses a saved field value while both its local slot and its field still hold that value. A store invalidates earlier copies for subsequent loads. Previously loaded locals retain their own numeric snapshots. On the entity benchmark forwarding recovered about 0.4% against the cache-corrected build alone. A separate class hash-slot hint experiment regressed the 76-kernel mean by 1.8% and the application mean by 4.7%. The measured production build uses the existing member-cache layout.

### Whole-function entity experiment

The shared object inliner expanded the actual 74-instruction kernel to 779 instructions, including both derived methods and the base method. Scalar replacement produced 3,213 instructions using 106 slots. A standalone SysV x86-64 translation of that private arithmetic took **0.348 µs** per iteration at 64,000 iterations. It matched the interpreter at lengths 0, 1, 2, 31, 8,000 and 64,000. The measurement excludes compilation, VM frame reconstruction, class and delegate checks, and publication of cache owners. The production kernel still calls the methods through the VM. In the suite comparison Node/V8 took **0.0889 µs** per entity iteration. [Entity benchmark](../../benchmarks/cases/oo_entity_simulation/oo_entity_simulation.nut)

The remaining integration work is to prove which references survive in the caller’s overlapping slots and VM temporary, and when each member cache acquires or releases a class. The isolated translation and its inputs are archived under `private_graph.replay`. To replay on Linux x86-64, write the two text entries to their named files, base64-decode and zlib-decompress the third entry to `ir.txt`, then run `taskset -c 4 python3 private.py` in that directory. Reproducing the public executable measurements uses `tools/run_execution_benchmarks.py` with the two archived builds, `--threshold 1000 --cpu 4 --iterations 8000 --runs 7`. [Executable benchmark runner](../../tools/run_execution_benchmarks.py)

### Verification

All 179 Release tests passed. All 37 x86-64 JIT-labelled tests passed under ASan, LSan and UBSan, all 46 LLVM JIT-labelled tests passed, and five Windows x64 tests passed under Wine. Every kernel checksum matched the interpreter at both suite sizes and all eight application checksums matched at 240,000 iterations, with JIT thresholds of 1 and 1,000. The native regression also checks an empty cache followed by a stale cache, post-replay native reentry, and reuse of an old field snapshot after a store.

GCC recorded **62/63 changed executable lines** and **244/245 executable lines** in the float-method emitter. The remaining line propagates a failure from the arithmetic instruction encoder. Across the x86-64 JIT, the instrumented run covered **7,131/8,129 lines (87.72%)** and **10,152/17,110 branches (59.33%)**. That denominator includes 155 compiled lines in the shared feedback recorder whose x86-64 calls were removed. [Audit and coverage method](jit-audit-2026-12-11.md)

## Calling native methods from the interpreter

The six-entity simulation went from **2.517 → 2.379 µs per iteration (1.058×)** in eleven alternating pairs at 64,000 iterations. An earlier eleven-pair run measured **2.702 → 2.570 µs (1.051×)**. Across 76 kernels the geometric-mean speedup was **1.013×** at 8,000 base iterations and **1.014×** at 24,000. [Timings, checksums, profiles and source changes](../../demo/benchmarks/results/bytecode-jit-x64-call-windows-2026-12-12.json)

| Workload | Result |
|---|---|
| Eight application components | **1.006×** across seven pairs and **1.018×** across nine pairs at 240,000 base iterations. |
| Previously slower kernels, nine isolated pairs each | Prime sieve **1.037×**, bytecode stack VM **1.004×**, Levenshtein **1.022×**, each relative to the preceding x86-64 build. |
| 76 kernels against default Node/V8 and LLVM | V8 led x86-64 by **6.83×**, winning 71/76. LLVM led by **6.10×**, winning 67/76. Three pairs at 8,000 base iterations. SQGI’s five wins against V8 were CRC32, branch calls, direct calls and the two math kernels. |
| LLVM before and after the shared VM changes | **1.007×** across five pairs at 8,000 iterations on CPU 6. The reconstructed predecessor matches the archived LLVM executable byte for byte. |

The three slowest ratios in the 8,000-iteration suite were `oo_lru_cache`, `closure_stateful_prng`, `oo_state_machine`. Their seven-pair isolated results at 64,000 iterations were `oo_lru_cache` (1.3% longer), `closure_stateful_prng` (1.052× faster), `oo_state_machine` (1.2% longer). The archive includes the longer full-suite medians for all 76 kernels. First-call entity measurements, including compilation, gave **213 → 210 µs** at 32 iterations and **62.05 → 58.59 ms** at 24,000. [Timings, checksums, profiles and source changes](../../demo/benchmarks/results/bytecode-jit-x64-call-windows-2026-12-12.json)

### What ran on the native path

The interpreter already knows the absolute stack index of the receiver at a `CALL`. It now passes that index into a shared dispatcher. The dispatcher tracks both the allocated capacity of the argument window and the number of live values. A compiled float method can use scratch above the caller’s top after checking that those slots own no references. The generated method publishes the live slots and clears the borrowed slots at return. External arrays use the extent declared by their caller. This follows Sparkplug’s practice of sharing a stack convention with the interpreter. SQGI’s reference-counted slots also require checking which owners a native call can displace. [Stack-window checks](../../Squirrel3/squirrel/jit/sqjit_call_window.h) · [Sparkplug’s interpreter-compatible frames](https://v8.dev/blog/sparkplug#interpreter-compatible-frames)

Gemini 4 Neon reviewed the entry conditions and output lifetime. Assigning the result can release the former destination and invoke user code. The dispatcher now finishes its accounting and tracing before that assignment. A regression uses a sole-owner release hook to observe that native success has already cleared the guard count. Further tests check stack boundaries, an output aliased to the receiver, guard backoff and recovery, open outers, an enclosing write log and a closure from a different shared state. Both normal and observed calls exercise the same dispatch policy. [Dispatcher](../../Squirrel3/squirrel/jit/sqjit.cpp) · [Native regressions](../../test/cpp/test_sqjit_member_plan.cpp)

Three native versions of the base `step` caller were evaluated first. A helper per bytecode took **0.895×** baseline speed, combining lookup and method preparation took **0.974×**, and a direct native-to-native child call reached **1.045×**. The retained version keeps the base caller interpreted. With the dispatch change alone, the prime sieve, bytecode stack VM and Levenshtein took **7.2%**, **6.2%** and **8.1%** longer in isolated runs. All three recorded zero direct native calls in the diagnostic runs. For installed loops the VM now reuses the existing prototype and first loop state, checks the backoff deadline locally and skips resetting already-clear policy fields. Regression tests verify independent loop mappings and recovery with diagnostics disabled. [Timings, checksums, profiles and source changes](../../demo/benchmarks/results/bytecode-jit-x64-call-windows-2026-12-12.json) · [Loop regressions](../../test/cpp/test_sqjit_contracts.cpp)

### How much of V8’s lead comes from higher tiers?

Eight fresh-process runs per runtime rotated the order on CPU 6. Each timed the same six-entity workload at 64,000 iterations after five warmups and matched the interpreter checksum. These figures compare the repository’s JavaScript and Squirrel implementations. [Timings, checksums, profiles and source changes](../../demo/benchmarks/results/bytecode-jit-x64-call-windows-2026-12-12.json)

| Runtime | Median µs per entity-simulation iteration |
|---|---:|
| SQGI handwritten x86-64 | 2.569 |
| V8 Ignition (`--max-opt=0`) | 2.110 |
| V8 through Sparkplug (`--max-opt=1`) | 1.933 |
| Default V8 | 0.0347 |

V8 through Sparkplug was **1.33× faster** than SQGI on this workload. Default V8 was **74.1× faster**. Its TurboFan trace shows `step`, `apply_impulse`, `integrate` and `energy` inlined into `oo_entity_simulation_kernel`. SQGI's trace shows the three float methods running natively. Its loop compiler first rejects bytecode 61, the indexed `GET` in `entities[k].step(...)`. The base and both derived `step` wrappers also remain interpreted. Two diagnostic profiles of the final SQGI build attributed **677/2902** and **610/3053** samples to the three calls in the base wrapper, including time inside their callees. Inlining across the outer loop is the next experiment suggested by these traces. [Timings, checksums, profiles and source changes](../../demo/benchmarks/results/bytecode-jit-x64-call-windows-2026-12-12.json)

All **179 Release tests**, **37 x86-64 sanitizer JIT tests** and **46 LLVM JIT tests** passed. All 76 kernels and eight application components matched independent interpreter runs at a forced JIT threshold of one. The x86-64 coverage build exercised **101/102 changed executable lines**, **185/185 lines in the float-method compiler**, **89.38%** of JIT implementation lines and **60.23%** of branch outcomes. The uncovered changed line propagates an emitter failure. Win64 member, cache, contract, leaf and emitter tests passed under Wine. AArch64 cache, contract and leaf tests passed under QEMU. [Timings, checksums, profiles and source changes](../../demo/benchmarks/results/bytecode-jit-x64-call-windows-2026-12-12.json)

## Keeping float intermediates in native registers

The six-entity simulation improved from **3.060 to 2.520 µs** per iteration in eleven paired runs at 64,000 iterations (**1.214×**). An independent nine-pair series gave **3.152 → 2.577 µs (1.223×)**. First-call measurements include JIT compilation and exclude loading source. At 32 iterations the first call took **210 µs** in both builds. At 512 it took **2.047 → 1.850 ms**, and at 24,000 it took **74.26 → 61.08 ms**. [Alternating samples, cold runs and interpreter checksums](../../demo/benchmarks/results/bytecode-jit-x64-float-publication-2026-12-12.json)

| Workload | Final x86-64 result |
|---|---|
| 76 kernels against the preceding x86-64 build | **1.006×** geometric-mean speedup in seven pairs at 8,000 base iterations. Five pairs at 24,000 gave **0.999×**. |
| Eight application components | **1.000×** in seven isolated pairs at 240,000 base iterations. The independent nine-pair comparison gave **0.998×**. |
| 76 kernels against V8 and LLVM | V8 led by **5.76×**, winning 68/76. LLVM led by **6.16×**, winning 67/76. Three pairs per comparison at 8,000 base iterations. |
| Entity simulation against V8 and LLVM | Seven pairs at 64,000 iterations gave **2.518 µs** for x86-64 against **0.0325 µs** for V8, and **2.534 µs** for x86-64 against **0.149 µs** for LLVM. |

The isolated suite ran on CPU 4 of a Core i7-12700 with 0.0% activity on its SMT sibling. Among the single-kernel controls, the three lowest ratios were `dynamic_key_get_set` (5.3% longer), `levenshtein_dp` (3.3% longer), `array_write` (2.4% longer). The archive includes every per-kernel median and both sets of peer comparisons. [Measurements and host samples](../../demo/benchmarks/results/bytecode-jit-x64-float-publication-2026-12-12.json)

The x86-64 compiler now keeps intermediate numbers in XMM registers and native frame slots across short, straight-line instance methods. Each field store still reaches the instance immediately, so a later getter sees the new value. At return, a compact table in the code artifact describes where to recover the caller’s live slots and the VM temporary. The old implementation assigned tagged VM objects after individual bytecodes. V8's Maglev also uses unboxed numbers and records how to reconstruct interpreter state. SQGI can use a single return table here because its guards run before any observable write and the accepted method body cannot call user code. [Float method compiler](../../Squirrel3/squirrel/jit/sqjit_backend_x64_float_method.inc) · [Maglev on representations and frame state](https://v8.dev/blog/maglev#representation-selection)

A getter leaves its previous destination in the VM temporary. That value can be an object from the caller, a string literal loaded earlier in the method, or an intermediate number. The new regressions check that a sole string owner survives the transfer, that the correct displaced number survives an ensuing field read, and that a write-only method preserves the incoming temporary. They also return a value computed above the caller’s stack top, then verify that the backing slot was cleared. [Native publication regressions](../../test/cpp/test_sqjit_member_plan.cpp)

A separate experiment let each class lookup reuse a checked position in the next class’s member table. Adding this to the native change earned another **1.014×** on entities in nine pairs, but the eight application components took **2.0% longer** on geometric mean in a separate nine-pair comparison. The retained build uses the existing member cache. [Paired runs and experimental patch](../../demo/benchmarks/results/bytecode-jit-x64-float-publication-2026-12-12.json)

Two CPU profiles attributed **1,593/3,105** and **1,582/3,133** samples to the base entity’s 19-instruction `step` wrapper. Its calls to `apply_impulse`, `integrate` and `energy` accounted for **763** and **761** of those samples. These counts include native work inside the calls. Gemini 4 Neon suggested splitting samples by bytecode. A diagnostic build records the last fetched bytecode address and samples it alongside the machine program counter. The timed binaries omit the probe. The native trace still shows the base wrapper stopping at its first method lookup, bytecode 4. [Entity source](../../benchmarks/cases/oo_entity_simulation/oo_entity_simulation.nut) · [Profiles, probe and native trace](../../demo/benchmarks/results/bytecode-jit-x64-float-publication-2026-12-12.json)

All **179 Release tests**, **46 LLVM JIT tests** and **37 x86-64 JIT tests under ASan, LSan and UBSan** passed. Each instrumented build also passed the standalone member-cache test. The final 76 kernels and eight application components matched independent interpreter runs at forced JIT threshold one. The tests exercised **74/74 changed executable lines**, **181/181 lines** in the float-method compiler and **89.22%** of all measured x86-64 JIT implementation lines. The compiler had **354/570 branch outcomes** covered. Win64 member, cache, emitter, contract and leaf regressions passed under Wine. AArch64 cache, contract and leaf checks passed under QEMU. [Coverage, trace and test results](../../demo/benchmarks/results/bytecode-jit-x64-float-publication-2026-12-12.json)

## Floating-point methods on instances

On the six-entity simulation the handwritten x86-64 JIT went from **11.649 to 3.332 µs** per iteration across eleven alternating pairs at 24,000 iterations. Seven pairs at 64,000 iterations gave **11.717 → 3.326 µs**. The interpreter took **3.770 µs** against **3.346 µs** for the updated JIT in a separate seven-pair comparison. Both JIT builds and the interpreter returned the same checksum. These measurements used CPU 4 on one Core i7-12700 with five warmups, threshold 1,000 and seed 17. Its SMT sibling was busy for less than 1% of both before-and-after comparisons. A second series on CPU 6 saw up to 66% sibling activity during the entity before-and-after runs. [Entity kernel](../../benchmarks/cases/oo_entity_simulation/oo_entity_simulation.nut) · [Sample distributions, checksums and CPU activity](../../demo/benchmarks/results/bytecode-jit-x64-float-methods-2026-12-11.json)

| Comparison | Result |
|---|---|
| 76 kernels, five pairs at 24,000 base iterations | **1.029×** geometric-mean speedup on CPU 4 and **1.024×** on CPU 6 |
| 76 kernels, five pairs at 8,000 base iterations | **1.020×** geometric-mean speedup on CPU 4 |
| Eight application components, seven pairs at 240,000 base iterations | **1.009×** geometric-mean speedup |
| x86-64 against LLVM and Node/V8 on 76 kernels at 8,000 base iterations | LLVM led by **6.17×** and V8 by **6.34×** on geometric mean. SQGI won 6 of 76 comparisons with V8 in this run. |
| Entity simulation against LLVM and V8 | LLVM took **0.151 µs** against **3.335 µs** for x86-64 at 24,000 iterations. V8 took **0.0348 µs** against **3.308 µs** at 64,000. |

In separate seven-pair controls at 64,000 iterations, the scene graph improved **1.136×**, polymorphic shapes **1.101×**, and Dijkstra **1.046×**. Grid Life took **0.814 → 0.854 µs (5.0% longer)**. Higher-order arrays took **3.2% longer**. First-call measurements include compilation and exclude source loading. At 32 entity iterations the first call took **240 → 243 µs**. At 512 it took **5.48 → 2.32 ms** and at 24,000 it took **290 → 84 ms**. [Isolated controls and first-call samples](../../demo/benchmarks/results/bytecode-jit-x64-float-methods-2026-12-11.json)

### How the method executes

The compiler accepts a straight-line method on a locked class with floating-point fields and arguments. It validates every operand, the receiver class and all accessed field tags before the first write. A retained weak class reference identifies the layout across object lifetimes. The generated code uses the VM’s real slots. This follows Sparkplug’s approach of keeping a baseline frame compatible with the interpreter. SQGI additionally checks the owners it can displace through a register assignment. A user release hook on a different owner, an overlapping open outer or an enclosing undo log takes a guard exit with the original state intact. [x86-64 method compiler](../../Squirrel3/squirrel/jit/sqjit_backend_x64_float_method.inc) · [V8 on Sparkplug’s frame layout](https://v8.dev/blog/sparkplug)

The compiler preserves the bytecode getter swap. In `apply_impulse`, the dynamic getter writes its result into the same register that held the field name. The displaced string becomes the VM temporary. The compiled method performs that swap and clears its scratch beyond the caller’s top on return. Arithmetic on known float slots uses scalar SSE. Stores to prechecked float fields replace the payload directly. In separate seven-pair measurements the checked helper implementation gained **3.105×**, direct arithmetic and stores gained a further **1.070×**, and entering the method before the general temporary guard gained **1.051×**. Fusing a key load and a getter yielded **0.997×** on CPU 4 and **0.957×** on CPU 2. The production build keeps the separate operations. [Stage timings](../../demo/benchmarks/results/bytecode-jit-x64-float-methods-2026-12-11.json)

### Remaining dispatch cost

Two profiles put **2,815/6,647** and **2,809/6,757** samples in write-log methods in the previous Release build. The final build had **0/1,917** and **0/1,970** samples there, with about **41%** in the interpreter’s `SQVM::Execute`. Traces show native execution of `apply_impulse`, `integrate` and `energy`. The base `step` wrapper still stops at bytecode 4 on its method call, and the two derived wrappers stop at bytecode 0. [Native trace and before-and-after CPU profiles](../../demo/benchmarks/results/bytecode-jit-x64-float-methods-2026-12-11.json)

Gemini 4 Neon suggested measuring the single-entry member cache at sites alternating between drone and turret instances. A diagnostic build counted **49,200 misses in 49,200 visits** at each of five bytecodes, comprising the outer `step` lookup, three `body` lookups and one `mass` lookup. Each site saw exactly two receiver classes and a class change on every consecutive visit. The `apply_impulse` and `integrate` lookups on the inner transform each hit **49,199/49,200** times. An experimental second class slot in the interpreter measured **3.328 → 3.134 µs (1.062×)** on the entity kernel in nine pairs at 64,000 iterations. An eleven-pair repeat at 24,000 iterations measured **3.209 → 2.954 µs (1.086×)**. Across 76 kernels the same trial measured **0.994×**. Proxy-property access took **0.866 → 1.182 µs (36.5% longer)** in a separate seven-pair control. The trial allocates a bank of 32 secondary locations on each interpreter activation. These tradeoffs favor testing a second shape only at sites that have repeatedly observed two classes. V8’s Maglev similarly uses receiver feedback to specialize property access. [V8 on property feedback](https://v8.dev/blog/maglev) · [Cache probe, experimental code and timings](../../demo/benchmarks/results/bytecode-jit-x64-float-methods-2026-12-11.json)

### Coverage and regression checks

All **179 Release tests**, **46 LLVM JIT tests** and **39 x86-64 sanitizer JIT tests** passed. All 76 kernels and eight application components matched the interpreter at forced native entry. The tests verify the exact displaced string, negative zero, NaN, assignment-expression results, rejection before field or stack mutation, weak and last-owner behavior, bound receivers, proxy callbacks in order, and cleanup across the caller’s stack boundary. Native return status and the executable mapping distinguish the new path from the journaled fallback. Win64 contract, leaf, emitter and member tests passed under Wine. [Method regressions](../../test/cpp/test_sqjit_member_plan.cpp) · [Verification data](../../demo/benchmarks/results/bytecode-jit-x64-float-methods-2026-12-11.json)

The coverage run recorded **156/156 executable lines** in the method compiler and **157/158 changed executable implementation lines** overall. The unexercised caller line propagates an emitter failure. Total x86-64 JIT line coverage was **89.28%**. The AArch64 contract and leaf tests passed under QEMU. A broader run of its member tests found three existing release-order failures in `stack_release_loop`. The pre-change test executable reports the same three failures against the same AArch64 runtime. In each case the loop read the root value before the release hook’s update became visible. [Coverage counts and AArch64 control output](../../demo/benchmarks/results/bytecode-jit-x64-float-methods-2026-12-11.json)

```sh
python3 tools/run_execution_benchmarks.py --baseline PREVIOUS_X64 --candidate UPDATED_X64 \
  --case oo_entity_simulation --iterations 24000 --runs 11 --threshold 1000 --cpu 4 --output /tmp/entity.json
```

## Array reads in loops that write other arrays

The handwritten x86-64 backend cut the stack-VM kernel from **1.672 to 1.496 µs per iteration (1.118×)** across eleven alternating pairs at 64,000 iterations. Every process returned the interpreter checksum of 79,744,000. At 24,000 iterations a separate nine-pair comparison measured **1.681 → 1.516 µs (1.109×)**. The previous change had brought this kernel down from 20.55 µs. [Kernel](../../benchmarks/cases/bytecode_stack_vm/bytecode_stack_vm.nut) · [Samples and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-array-reads-2026-12-11.json)

| Comparison | Measurement |
|---|---|
| All 76 kernels, five pairs at 8,000 base iterations | **1.004×** geometric-mean speedup, 36 faster, 38 slower, two tied |
| All 76 kernels, five pairs at 24,000 base iterations | **1.014×** geometric-mean speedup, 50 faster, 24 slower, two tied |
| Eight application components | **1.028×** at 240,000 iterations across eleven pairs, **1.147×** in the shorter 80,000-iteration run |
| Stack VM on x86-64, LLVM and Node/V8 | **1.49, 0.66 and 0.43 µs** per iteration in separate seven-pair comparisons |
| Full 76-kernel comparison with other runtimes | V8 led x86-64 by **7.22×** and LLVM led x86-64 by **6.60×** on geometric mean |

SQGI won three of the 76 comparisons with V8 on this host. Its median time was **0.341×** V8’s time on math intrinsics, **0.869×** on GCD/Collatz and **0.933×** on CRC32. V8 won the other 73 comparisons. [Per-runtime medians and checksums](../../demo/benchmarks/results/bytecode-jit-x64-array-reads-2026-12-11.json)

Dijkstra recovered the preceding regression. At 24,000 iterations it took **1.006 → 0.904 µs**. At 64,000 it took **1.017 → 0.924 µs**. Array writes improved from **5.33 to 5.21 ns** at 24,000 iterations. In the longer application run, graph walk improved **1.25×** and all seven other components stayed within 1% of their baselines. The prime sieve remained a regression at **0.480 → 0.505 µs** across seven isolated pairs. Two other apparent regressions were smaller in isolation. LZ77 took **0.784 → 0.790 µs**, and the closure event bus measured **0.162 µs** on both builds. All timings use fresh processes on CPU 4 of one Core i7-12700, with five warmups, threshold 1,000 and seed 17. [Per-kernel comparisons, application timings and sibling CPU activity](../../demo/benchmarks/results/bytecode-jit-x64-array-reads-2026-12-11.json)

### What changed at the opcode fetch

The stack VM fetches `code[ip++]` while updating its operand stack and local-variable arrays. The compiler now checks whether every store receiver stays in its original local throughout the loop. On native entry it checks that the read array is distinct from every writer and that its length and element tags match the specialization. Calls, resizing operations and reassigned writers exclude this optimization. The generated fetch still checks the live index with an unsigned comparison. A type change, an alias or a short input array can return execution to the VM with earlier writes restored. [Array guards and lowering](../../Squirrel3/squirrel/jit/sqjit_backend_x64_memory.cpp)

V8’s x64 Liftoff baseline assembler uses scaled memory operands for indexed loads. SQGI’s x86-64 array elements occupy 16 bytes. For a dynamic index the new code doubles it and uses x86’s scale of eight directly in the tag or payload load. A constant index uses a fixed displacement when both fields fit. The fetch at bytecode offset 71 shrank from **91 to 46 machine-code bytes**. Across two before-and-after CPU profiles, its share of all samples fell from **25.4–26.5% to 15.1–18.0%**. [V8 indexed memory operands](https://chromium.googlesource.com/v8/v8/%2B/9347b5edc647962eb6d125d0781f3d62f0d7b206/src/wasm/baseline/x64/liftoff-assembler-x64-inl.h) · [Disassembly and bytecode-level profiles](../../demo/benchmarks/results/bytecode-jit-x64-array-reads-2026-12-11.json)

Compact addressing alone measured **1.038×** against the previous build. Moving the type and identity checks to entry measured another **1.055×** against compact addressing alone. Three other experiments took longer on this kernel. Reusing integer equality flags for the next branch took **4.4% longer** than compact addressing alone. Caching the checked array’s backing pointer took **1.4% longer**, and copying integer payloads into the native frame took **4.8% longer**, each against the entry-guard build. [Paired experiments](../../demo/benchmarks/results/bytecode-jit-x64-array-reads-2026-12-11.json)

Separate seven-pair sieve runs localized the slowdown to the compact-addressing change (**0.478 → 0.517 µs**). The entry guards recovered part of that cost (**0.524 → 0.503 µs**). Replacing the doubled index and scale of eight with a four-bit shift and an unscaled load changed the sieve median by only **0.1%**. All six controls stayed within **0.5%** with this alternative. Computing a shared address for the tag and payload with a separate LEA instruction made the sieve **4.0%** slower and Dijkstra **5.7%** slower than the selected encoding. [Address-encoding experiments](../../demo/benchmarks/results/bytecode-jit-x64-array-reads-2026-12-11.json)

### Entity simulation and the receiver lifetime check

On the six-entity simulation, enabling x86-64 JIT raised the median from **3.67 to 11.44 µs** at 24,000 iterations. LLVM and V8 took **0.156 and 0.093 µs** in separate paired runs. Native traces showed three transform methods compiling successfully, while both entity loops and the `step` wrappers remained interpreted. A diagnostic build counted **144,603** temporary-owner guard misses during the manifest check and an 8,000-iteration run. In every case `temp_reg` held the exact method receiver and its physical reference count was three. The checked native path then records stack mutations for rollback. Two CPU profiles of the Release binary placed **42.2% and 42.7%** of process CPU samples in write-log methods. These measurements identify the receiver lifetime check and its fallback as a separate optimization target. [Entity kernel](../../benchmarks/cases/oo_entity_simulation/oo_entity_simulation.nut) · [Runtime comparisons, receiver counters and profiles](../../demo/benchmarks/results/bytecode-jit-x64-array-reads-2026-12-11.json)

Gemini 4 Neon suggested specializing scalar methods whose receiver stays in its original VM slot. A prototype would have to check the receiver class, every parameter it uses and every field it reads or overwrites before the first write. It would also need to preserve what each getter leaves in the VM temporary, including the lifetime of the displaced owner. The discriminating cases are a late field-type mismatch after an earlier write, a temporary holding a last owner with a release hook, and an enclosing native call that later rolls back. The profile motivates testing that design. It provides no timing estimate for it. [VM getter and return semantics](../../Squirrel3/squirrel/sqvm.cpp) · [x86-64 temporary guard](../../Squirrel3/squirrel/jit/sqjit_backend_x64_helpers.cpp)

### Verification

The new tests exercise both displacement widths, floating-point payloads, signed and oversized indices, changed array lengths, and writes through either alias. A proxy setter changes the element type and shrinks the source on the third write. Native and interpreter runs both observe exactly three setter calls and the same bounds exception. The native success and guard-failure counters confirm that the warmed gather loop entered compiled code and that an aliased call took a guard exit. All 76 kernels and eight application components matched the interpreter with native entry forced. [Regression tests](../../test/cpp/test_sqjit_contracts.cpp) · [Checksums](../../demo/benchmarks/results/bytecode-jit-x64-array-reads-2026-12-11.json)

All 179 x86-64 Release tests, 46 LLVM JIT tests, and 39 x86-64 sanitizer JIT tests passed. The contract and leaf tests also passed on Win64 under Wine and AArch64 under QEMU, along with the Win64 emitter tests. The x86-64 JIT suite exercised **49/49 changed executable implementation lines**. Overall coverage was **7,047/7,919 lines (88.99%)**, **548/573 functions (95.64%)** and **9,881/16,462 branch outcomes (60.02%)**. The results file includes the production patch, source hashes, per-process timings, and the emitted fetch instructions. [Results and reproduction data](../../demo/benchmarks/results/bytecode-jit-x64-array-reads-2026-12-11.json)

```sh
python3 tools/run_execution_benchmarks.py --baseline PREVIOUS_X64 --candidate UPDATED_X64 \
  --case bytecode_stack_vm --iterations 64000 --runs 11 --threshold 1000 --cpu 4 --output /tmp/stack-reads.json
python3 tools/run_execution_benchmarks.py --baseline PREVIOUS_X64 --candidate UPDATED_X64 \
  --iterations 24000 --runs 5 --threshold 1000 --cpu 4 --output /tmp/kernel-reads.json
```

## Native local increments and compound array updates

The stack-VM benchmark fell from **20.554 to 1.658 µs per iteration (12.40×)** across nine alternating pairs at 24,000 iterations. All 18 processes returned the interpreter checksum of 29,904,000. A trace showed the previous backend stopping at `stk[sp - 1] += b`. Compiling numeric local increments alone left this kernel at 20.745 µs. Adding the integer array operation let the outer loop run natively from bytecode offsets 54 through 165. [Kernel source](../../benchmarks/cases/bytecode_stack_vm/bytecode_stack_vm.nut) · [Per-stage samples, checksums and native traces](../../demo/benchmarks/results/bytecode-jit-x64-increments-2026-12-11.json)

| Comparison | Result |
|---|---|
| Updated vs preceding x86-64, 76 kernels | **1.032×** geometric-mean speedup, 37 faster, 38 slower, one tied |
| Updated vs preceding x86-64, eight application components | **1.002×** geometric-mean speedup |
| Updated x86-64 vs Node 26.14.0 / V8 14.6, 76 kernels | V8 **6.29×** faster on geometric mean |
| Updated x86-64 vs LLVM 18, 76 kernels | LLVM **6.37×** faster on geometric mean |
| Stack VM vs V8 in isolation | **1.653 vs 0.418 µs** per iteration |
| Stack VM vs LLVM in isolation | **1.651 vs 0.614 µs** per iteration |

The suite used five alternating pairs for SQGI before and after, three for the cross-runtime comparisons, five warmups, and the default threshold of 1,000 on logical CPU 4 of a Core i7-12700. Its SMT sibling was busy 0.25% of the time during the before-and-after kernel run. An earlier run overlapped validation, saw 18.7% sibling activity and measured a larger 1.134× gain. The table uses the quieter run. Seven-pair isolated controls at 24,000 iterations measured **1.16×** on closure map/reduce and **1.04×** on FSM dispatch. Dijkstra took **0.912 → 1.005 µs**, array writes **5.00 → 5.46 ns**, and the hot exception guard **0.151 → 0.155 µs**. [Samples, host activity and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-increments-2026-12-11.json)

SQGI timed faster than V8 on seven kernels in the short suite. Retesting all seven with longer runs and seven alternating pairs confirmed two wins. Direct calls took **3.759 ns on SQGI vs 4.059 ns on V8**, and GCD/Collatz took **118.25 vs 162.27 ns**. V8 led the longer branch-call, CRC32, math intrinsic, variable math and ASCII case-conversion runs. [Longer V8 comparisons and sample counts](../../demo/benchmarks/results/bytecode-jit-x64-increments-2026-12-11.json)

### What changed in generated code

Prefix and postfix local updates now compile for integers and floats in whole functions, hot loops and inlined leaf calls. Prefix updates change the counter. Postfix updates also preserve its old value when another local needs it. Integer updates use x86's sign-extended byte immediate for the bytecode delta, the same encoding choice as V8's x64 assembler. Across eleven alternating pairs the 100,000-iteration prefix array sweep fell from **4.947 to 1.008 ms**. An independent repeat measured **4.953 → 0.988 ms**, with postfix **0.986 → 0.988 ms** on the same repeat. [V8 x64 assembler](https://chromium.googlesource.com/v8/v8/%2B/15848468d4166caaa699715a571b68c6e83c99cd/src/codegen/x64/assembler-x64.cc) · [SQGI local-update emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_emit.cpp) · [Fixture, bytecode and process samples](../../demo/benchmarks/results/bytecode-jit-x64-increments-2026-12-11.json)

An encoding-only experiment rebuilt the final compiler with the previous 32-bit immediate and frame displacement. Across nine pairs at 64,000 iterations the short form improved stack VM by 3.4%, closure map/reduce by 13.3%, FSM dispatch by 4.4% and array writes by 4.7% against the wide form. Dijkstra ran **8.2% longer** with the short form, while the wide form measured 0.911 µs, close to the original baseline. This isolates sensitivity to instruction encoding and layout. The array-write regression relative to the original baseline persists with either encoding. [Controlled encoding comparisons](../../demo/benchmarks/results/bytecode-jit-x64-increments-2026-12-11.json)

Integer array `+=`, `-=` and `*=` check the array, key, operand and live destination element, then record the original element before updating it. The result can reuse any input register. A failed guard restores prior writes before interpreter replay. Numeric overflow follows the VM's wrapping integer arithmetic. [x86-64 compound array implementation](../../Squirrel3/squirrel/jit/sqjit_backend_x64_memory.cpp) · [Interpreter implementation](../../Squirrel3/squirrel/sqvm.cpp)

### Where the stack VM still spends time

Gemini 4 Neon suggested measuring array-write helpers against the cost of fetching and dispatching each emulated instruction. In two Release profiles the write helpers and journal together accounted for **23.6% and 24.9%** of process CPU samples. A separate diagnostic build mapped sampled native addresses back to bytecodes. The single `GET` at offset 71, which fetches `code[ip++]`, accounted for **26.5% and 26.6%** of all samples. The equality test at offset 73 accounted for another **12.7% and 12.3%**. Those ranges include the native instructions implementing each bytecode. Each profile included a warmup and a measured call of 1.2 million iterations. [Symbol samples, mapping probe and bytecode-level counts](../../demo/benchmarks/results/bytecode-jit-x64-increments-2026-12-11.json)

### Correctness and coverage

All 76 kernel and eight application checksums matched an independent interpreter run with native entry forced. Regression tests exercise live postfix values, floating-point updates, signed endpoints, boolean and metamethod fallback, aliased array operands and bounds errors after previous writes. One test exhausts the 65,536-entry undo log and checks every one of 65,540 array elements after replay. Native success and guard-failure counters verify that the tests reach the intended execution paths. [Execution tests](../../test/cpp/test_sqjit_contracts.cpp) · [Encoding tests](../../test/cpp/test_sqjit_x64_emit.cpp)

All 179 x86-64 Release tests, 46 LLVM JIT tests and 39 x86-64 ASan/LSan/UBSan JIT tests passed. Win64 contracts, leaf and emitter tests passed under Wine. AArch64 contracts and leaf tests passed under QEMU. The x86-64 JIT tests exercised **104/104 changed executable implementation lines** across five source files. Overall coverage reached **7,016/7,889 lines (88.93%)**, **546/572 functions (95.45%)** and **9,815/16,394 branch outcomes (59.87%)**. [Per-file coverage and validation results](../../demo/benchmarks/results/bytecode-jit-x64-increments-2026-12-11.json)

The results file includes a forward patch for all seven changed production files. To rebuild the previous binary, reverse-apply its `production_patch.unified_diff` in a separate copy of the updated tree and build the `sqgi` target there. The saved SHA-256 values identify the exact source versions. Both x86-64 binaries used `-DSQGI_BYTECODE_JIT_BACKEND=AUTO` in Release with LTO and threaded dispatch disabled. [Patch and hashes](../../demo/benchmarks/results/bytecode-jit-x64-increments-2026-12-11.json)

```sh
python3 tools/run_execution_benchmarks.py --baseline PREVIOUS_X64 --candidate UPDATED_X64 \
  --case bytecode_stack_vm --iterations 24000 --runs 9 --threshold 1000 --cpu 4 --output /tmp/stack-vm.json
python3 tools/run_sqgi_node_benchmarks.py --sqgi UPDATED_X64 --node NODE \
  --iterations 8000 --runs 3 --threshold 1000 --cpu 4 --output /tmp/x64-v8.json
```

## Faster repeated writes to arrays

The handwritten x86-64 backend gained **1.052× on geometric mean across 76 kernels** against the preceding Grid Life build. Thirty-eight kernels improved and 38 slowed. The eight application components gained **1.005×**. Grid Life took **1.117 → 0.759 µs per iteration (1.47×)** across nine alternating process pairs at 64,000 iterations, with the same interpreter checksum of 800,948 in every process. Seven-pair comparisons measured **0.743 µs on SQGI and 0.427 µs on V8**, and **0.775 µs on SQGI and 0.327 µs on LLVM**. Across all 76 kernels V8 led SQGI by **7.24×** and LLVM by **6.55×**. [Per-kernel medians, samples and hashes](../../demo/benchmarks/results/bytecode-jit-x64-array-write-log-2026-12-11.json)

Longer isolated controls reproduced the gains on several other write-heavy kernels. Each row below uses seven alternating process pairs and 24,000 base iterations. [Isolated comparison samples](../../demo/benchmarks/results/bytecode-jit-x64-array-write-log-2026-12-11.json)

| Kernel | Previous x86-64, µs/iter | Updated x86-64, µs/iter | Speedup |
|---|---:|---:|---:|
| Base64 round trip | 0.656 | 0.419 | 1.56× |
| Prime sieve | 0.761 | 0.489 | 1.56× |
| Array writes | 0.00767 | 0.00500 | 1.53× |
| Edit distance | 3.300 | 2.258 | 1.46× |
| Merge sort | 8.983 | 6.474 | 1.39× |
| 0/1 knapsack | 3.801 | 2.726 | 1.39× |

The three largest short-suite regressions were GCD/Collatz, string concatenation and the object-oriented LRU cache. Across seven longer pairs GCD/Collatz improved 1.9%, concatenation improved 0.8% and the cache moved from 0.60696 to 0.60700 µs. The read-only integer and float array controls were within 0.2% of their baselines. Two application components took slightly longer across five pairs, with time up 0.54% on balanced routing and 0.26% on skewed routing. [Before-and-after controls](../../demo/benchmarks/results/bytecode-jit-x64-array-write-log-2026-12-11.json)

Two SQGI wins against V8 held in longer five-pair runs. Direct calls took **3.75 vs 3.98 ns** and GCD/Collatz took **119.7 vs 162.4 ns**. V8 won the longer branch-call, CRC32, math intrinsic and matrix comparisons. In particular, its CRC32 median fell from 0.423 µs in the short suite to 0.194 µs in isolation. [Per-runtime samples and iteration counts](../../demo/benchmarks/results/bytecode-jit-x64-array-write-log-2026-12-11.json)

At this stage two otherwise identical array sweeps differed at bytecode offset 21. The x86-64 loop compiler declined `_OP_INCL` for `++i` and compiled `_OP_PINCL` for `i++`. Seven alternating pairs measured **4.989 ms vs 1.053 ms per 100,000-iteration call**, with identical interpreter results. The subsequent local-update change closed this gap. [Original fixture, bytecode, traces and samples](../../demo/benchmarks/results/bytecode-jit-x64-array-write-log-2026-12-11.json) · [Local increment results](#native-local-increments-and-compound-array-updates)

### What made the stores faster

Repeated sweeps often visit array elements in the same order they first wrote them. The undo log now predicts the next saved entry and compares its kind, array identity and index. A match lets a scalar overwrite reuse its original undo record. A miss uses the existing lookup, which also updates the prediction. Resize starts a new interval. An owning value in the destination still goes through the release check and can require another record. The predicted entry is a 32-bit index into a log capped at 65,536 entries. It fits in existing padding, keeping the x86-64 log at **1,000 bytes** per activation. [Write-log implementation](../../Squirrel3/squirrel/jit/sqjit_write_log.cpp) · [Journal layout](../../Squirrel3/squirrel/jit/sqjit_write_log.h)

V8’s Sparkplug write barrier handles small integers with a cheap check before entering its general GC path. SQGI has to prove a different property for a scalar overwrite. The old value must be safe to drop and the original destination must already be saved for rollback. SQGI’s numeric store helpers now obtain the exact checked slot from the journal and write through it. Both VM-stack receivers and raw array receivers use this path. [V8 write-barrier implementation notes](https://chromium.googlesource.com/v8/v8/%2Bshow/691bb50b68ceb8c7669e27de029814eb879c9d75/src/heap/WRITE_BARRIER.md) · [x86-64 array helpers](../../Squirrel3/squirrel/jit/sqjit_backend_x64_helpers.cpp)

On Grid Life’s manifest check plus one 8,000-iteration call, both builds recorded or checked **526,615** array writes. Searches for an existing undo record fell from **484,156 to 54,968 (88.6%)**. Only **68,288** writes reached the updated slower path. The log grew 2,665 times in both builds. This follows the previous CPU profile and Gemini 4 Neon’s suggestion to isolate array-write journaling. Three successive experiments measured **1.226×** for the prediction and scalar release check, **1.028×** for raw array receivers, then **1.166×** for returning the checked destination, moving misses out of the fast path and inlining the existing-log lookup. Each compares adjacent builds. [Instrumented counts and controlled experiments](../../demo/benchmarks/results/bytecode-jit-x64-array-write-log-2026-12-11.json)

Process CPU sampling on the Release binaries put **42.9%** of the previous build’s samples in logged integer array stores and the journal. Two runs of the updated build placed **19.7% and 20.3%** there. Each included a 2.4-million-iteration warmup and a timed call of the same length. Nine fresh-process pairs measured the 24,000-iteration first call, including compilation, at **28.32 ms before and 20.20 ms after**. At 32 iterations the first call moved from 278 to 280 µs. [Per-symbol profiles and cold-call samples](../../demo/benchmarks/results/bytecode-jit-x64-array-write-log-2026-12-11.json)

### Correctness, coverage and reproduction

A native-path test warms a function on two distinct arrays, then passes the same array twice. A bounds check fails on the 65th iteration after repeated writes to eight elements. The test checks the guard counter, the interpreter’s exception and the exact contents of every touched element. Journal tests also exercise resize boundaries, two arrays with the same index, a weakly observed sole owner, mixed floating-point and integer stores, allocation failure and a full journal. All 76 kernels and eight application components matched the interpreter with native entry forced. [Native regression](../../test/cpp/test_sqjit_contracts.cpp) · [Write-log regressions](../../test/cpp/test_sqjit_write_log.cpp)

Linux passed **179 Release tests**, **39 x86-64 JIT tests under ASan, LSan and UBSan** and **46 LLVM JIT tests**. The write-log and native contract tests also passed on Win64 under Wine and on Linux AArch64 under QEMU. The x86-64 JIT-labelled suite covered **454/454 executable lines and 50/50 functions in the shared write log**, including **540/618 branch outcomes**. The run covered all **53 changed executable lines** across the two implementation files and the header. Across the JIT it covered **6,952/7,836 lines (88.72%)**, **539/565 functions (95.40%)** and **9,705/16,261 branch outcomes (59.68%)**. [Coverage counts and test results](../../demo/benchmarks/results/bytecode-jit-x64-array-write-log-2026-12-11.json)

The timings use fresh Release processes, five warmups and the default threshold of 1,000 on logical CPU 4 of a Core i7-12700. The cross-runtime suite used three alternating pairs. To reproduce the x86-64 comparisons on an available core, run

```sh
python3 tools/run_execution_benchmarks.py --baseline PREVIOUS_X64 --candidate UPDATED_X64 \
  --case grid_2d_life --iterations 64000 --runs 9 --threshold 1000 --cpu 4 --output /tmp/grid-write-log.json
python3 tools/run_execution_benchmarks.py --baseline PREVIOUS_X64 --candidate UPDATED_X64 \
  --iterations 8000 --runs 5 --threshold 1000 --cpu 4 --output /tmp/kernels-write-log.json
```

## Keeping both Grid Life buffers in native code

Grid Life fell from **2.494 to 1.119 µs per iteration (2.23×)** against the preceding x86-64 build. That recovers the 8% regression found in the multiple-loop study below. Nine alternating process pairs ran 24,000 iterations after five warmups on CPU 4 of the same Core i7-12700, with the default JIT threshold of 1,000. Every process returned the interpreter checksum of 300,948. The sibling hardware thread was busy for 0.2% of the measurement interval. [Kernel source](../../benchmarks/cases/grid_2d_life/grid_2d_life.nut) · [Raw samples, checksums and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-grid-buffers-2026-12-11.json)

| Grid Life comparison | First runtime, µs/iter | Second runtime, µs/iter | Faster runtime |
|---|---:|---:|---|
| Previous and updated x86-64, nine pairs | 2.494 | 1.119 | Updated x86-64, 2.23× |
| Updated x86-64 and Node 26.14.0 / V8, seven pairs | 1.125 | 0.431 | V8, 2.61× |
| Updated x86-64 and LLVM, seven pairs | 1.100 | 0.356 | LLVM, 3.09× |

Across **76 kernels**, the updated x86-64 backend improved **1.013×** on geometric mean in five pairs. Thirty-eight kernels ran faster, 30 ran slower and eight tied. The eight application components improved **1.011×**. In separate three-pair comparisons, V8 led x86-64 by **7.41×** on geometric mean and LLVM led by **6.94×**. Two x86-64 wins over V8 held across five longer pairs. GCD/Collatz took **119.9 vs 162.7 ns** per iteration and direct calls took **3.825 vs 3.986 ns**. Seven-pair controls also found regressions against the preceding x86-64 build of **3.7%** on the closure event bus, **1.4%** on sieve and **0.7%** on the bank ledger. The stateful PRNG’s short-suite slowdown disappeared on the longer run. [Full comparisons and isolated controls](../../demo/benchmarks/results/bytecode-jit-x64-grid-buffers-2026-12-11.json)

### How the swap works

Grid Life exchanges its input and output arrays after each generation. Previously the x86-64 compiler tried to preload one array as a number and declined the outer loop. V8’s Ignition register-transfer optimizer tracks which registers hold equivalent values and materializes them when control flow requires it. SQGI applies a narrower version of that idea. It recognizes three assignments implementing a swap inside one basic block and keeps both arrays in their owning VM slots. This also handles either pair of assignments packed into a double move. The compiler checks how the loop uses each slot, and each indexed access still checks the array it actually receives. [V8 register-transfer optimizer](https://chromium.googlesource.com/v8/v8/+/c3f8b503eff9d0e1c1542271dfc9d55d644fda7d/src/interpreter/bytecode-register-optimizer.h) · [SQGI x86-64 compiler](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp)

Native entry saves both owning slots and the temporary in the undo log once. It checks that replacing the temporary can safely release its old value. If a later access fails, the log restores the original identities and heap contents before the interpreter retries. On the 8,000-iteration profiling run, the outer loop at bytecode offset 47 entered after the two inner loops. One snapshot covered **7,202 native swaps**. Undo-log growth fell from **24,267 to 2,665 calls**, and hash-index construction fell from **8,089 to 888 calls**. The reused integer temporary still required 64,818 helper calls. These counts include the manifest correctness check and exclude warmups. [Execution trace and counters](../../demo/benchmarks/results/bytecode-jit-x64-grid-buffers-2026-12-11.json)

Gemini 4 Neon suggested measuring the cost of journaling each array write. Two independent 2.4-million-iteration CPU profiles put **42.6% and 44.1%** of samples in the write-log methods, their entry points and the logged integer array-store helper. The repeated lookup that checks whether an array element already has an undo record accounted for **13.3% and 14.4%** by itself. The helper that publishes the integer temporary accounted for **0.85% and 0.89%**. These are exclusive instruction-pointer samples, so instructions at the native call sites count separately. [Sampling probe and per-symbol results](../../demo/benchmarks/results/bytecode-jit-x64-grid-buffers-2026-12-11.json)

Nine fresh-process pairs also measured the first and second calls separately. At 24,000 iterations the first call, including compilation, fell from **60.26 to 28.73 ms**. At 512 iterations the first call fell from **1.611 to 1.585 ms**, while the second rose from **1.417 to 1.464 ms**. [Cold-call probe and samples](../../demo/benchmarks/results/bytecode-jit-x64-grid-buffers-2026-12-11.json)

### Verification and reproduction

The native regression forces a type guard immediately after the swap in all three bytecode encodings and inspects both array identities, the temporary and the loop counter before interpreter replay. Separate script cases cover aliased arrays, escaping references, a jump into the middle of the moves, an out-of-bounds exception and a proxy setter that must run exactly once. A userdata release hook checks the lifetime of an unrelated value occupying the temporary on entry. All 76 kernel and eight application checksums matched the interpreter with native entry forced. [Native-path and interpreter tests](../../test/cpp/test_sqjit_contracts.cpp) · [Checksums](../../demo/benchmarks/results/bytecode-jit-x64-grid-buffers-2026-12-11.json)

All **179 Linux Release tests**, **39 x86-64 JIT tests under ASan, LSan and UBSan**, and **46 LLVM JIT tests** passed. The expanded contract also passed on Win64 under Wine. The x86-64 JIT-labelled suite exercised **90/92 changed executable lines** in the compiler and **6,941/7,837 implementation lines (88.57%)**, **536/562 functions (95.37%)** and **9,686/16,253 branch outcomes (59.60%)** across the JIT. The 100% line target has 896 lines left. [Test output and coverage counts](../../demo/benchmarks/results/bytecode-jit-x64-grid-buffers-2026-12-11.json)

Use both Release executables on the same available CPU. For the full kernel comparison, omit `--case` and use `--iterations 8000 --runs 5`.

```sh
python3 tools/run_execution_benchmarks.py --baseline PREVIOUS_X64 --candidate UPDATED_X64 \
  --case grid_2d_life --iterations 24000 --runs 9 --threshold 1000 --cpu 4 --output /tmp/grid-x64.json
python3 tools/run_sqgi_node_benchmarks.py --sqgi UPDATED_X64 --node NODE \
  --case grid_2d_life --iterations 24000 --runs 7 --threshold 1000 --cpu 4 --output /tmp/grid-v8.json
```

## Multiple native loops per function

The handwritten x86-64 backend improved **1.213×** on geometric mean across 76 kernels. Forty-three kernels ran faster, 32 ran slower and one tied. The eight application components improved **1.016×** on geometric mean. These are five alternating process pairs on logical CPU 6 of an i7-12700. Each process used five warmups, the default JIT threshold of 1,000 and 8,000 base iterations for kernels or 80,000 for applications. [Samples, checksums and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-multiple-loops-2026-12-11.json)

| Kernel | Previous x86-64, µs/iter | Updated x86-64, µs/iter | Speedup |
|---|---:|---:|---:|
| Edit distance | 16.136 | 3.278 | **4.92×** |
| 0/1 knapsack | 16.418 | 3.711 | **4.42×** |
| Dijkstra | 4.363 | 1.020 | **4.28×** |
| 4×4 LU solve | 2.438 | 0.571 | **4.27×** |
| Prime sieve | 2.962 | 0.709 | **4.18×** |
| Grid Life | 2.268 | 2.471 | **0.92×** |

**V8 still leads by 7.09× and LLVM by 6.94×** on the 76-kernel geometric mean. Each comparison used three alternating pairs. SQGI won six short-suite rows against Node 26.14.0 / V8 14.6.202.34. Two wins held across five longer isolated pairs. GCD/Collatz took 118.9 ns on SQGI and 165.7 ns on V8 (**1.39×**). Direct calls took 3.80 ns and 4.05 ns (**1.07×**). V8 won the longer branch-call, CRC32 and two math controls. SQGI won nine suite rows against LLVM. The benchmarks use the repository’s corresponding Squirrel and JavaScript implementations. [All cross-runtime comparisons and longer controls](../../demo/benchmarks/results/bytecode-jit-x64-multiple-loops-2026-12-11.json)

### Why the sieve got faster

Previously the first compiled loop occupied the function’s only native loop entry. In the sieve, the VM could enter the inner marking loop and still had to interpret the surrounding work. The updated dispatcher counts visits independently for each eligible bytecode header. On the same workload it compiled and entered four inner regions before the enclosing loop became hot. The outer entry then ran repeated sieve iterations in native code. Seven longer paired runs measured **2.963 → 0.718 µs/iteration**, a **4.13×** improvement at the same interpreter checksum of 9,369,501. V8 still ran the longer sieve 11.78× faster. [Sieve source](../../benchmarks/cases/sieve_primes/sieve_primes.nut) · [Mapping traces and isolated samples](../../demo/benchmarks/results/bytecode-jit-x64-multiple-loops-2026-12-11.json)

V8 caches optimized on-stack replacement code in feedback slots associated with individual `JumpLoop` instructions. SQGI uses bytecode headers as its keys. Each x86-64 entry owns its executable code, retry counters and exit offset. Secondary entries have stable addresses because a compiled retry path retains its code owner’s address. A guard miss can back off that header while siblings keep executing. Known short counted loops each have a bit the VM can check before calling the dispatcher. [V8 feedback vector, pinned source](https://chromium.googlesource.com/v8/v8.git/+/6da197431106a2e060aa4ee0e46b0c04b57a7d0c/src/objects/feedback-vector.h) · [SQGI dispatch](../../Squirrel3/squirrel/jit/sqjit.cpp) · [Artifact lifetime](../../Squirrel3/squirrel/jit/sqjit_artifact.cpp)

### Costs and remaining regressions

- **Startup and executable memory.** The sieve installed five 4 KiB primary mappings, including the outer loop. All five live until the function prototype dies. Nine fresh-process pairs measured a 64-iteration first call at 252 µs before and 301 µs after. At 24,000 iterations the first call fell from 71.97 ms to 19.53 ms. These are whole-call times including compilation and excluding imports and source loading. [Cold samples, probe source and mappings](../../demo/benchmarks/results/bytecode-jit-x64-multiple-loops-2026-12-11.json)
- **Grid Life.** Seven 24,000-iteration pairs confirmed an **8.0% increase in time**, from 2.306 to 2.491 µs. Instrumentation found that the outer loop at offset 47 declined when its scalar preload encountered a live array in slot 2. The row loop at offset 51 compiled. One separate 8,000-iteration run plus the manifest check counted 24,267 undo-log growth calls and 8,089 hash-index builds. Transferring ownership during log growth gave only 1.01× in an isolated experiment. The subsequent buffer-swap change above recovered this regression. [Grid workload](../../benchmarks/cases/grid_2d_life/grid_2d_life.nut) · [Log counts and trial](../../demo/benchmarks/results/bytecode-jit-x64-multiple-loops-2026-12-11.json)
- **Other controls.** Longer paired measurements confirmed 3.8% higher time for the bank ledger and 3.9% for array/table iteration. N-body ran 1.02× faster. In a synthetic function alternating three short loops, the per-header bits reduced elapsed time from 39.4 to 36.8 ms against a single cached hint in the multiple-entry prototype. The preceding single-entry build took 34.2 ms. [Isolated controls and short-loop fixture](../../demo/benchmarks/results/bytecode-jit-x64-multiple-loops-2026-12-11.json)

### Regression tests and reproduction

The new contracts run the same Squirrel functions in separate interpreter and JIT VMs. They verify three independent native entries, all short headers bypassing the dispatcher after warmup, exactly 64 getter calls after a late type change, and successful native execution in both sibling loops. Another case compiles an inner loop first, then installs its enclosing loop and two previously unseen siblings while retaining the inner mapping. All 76 kernel checksums and all eight application checksums matched the interpreter with forced JIT entry. [Native-path contracts](../../test/cpp/test_sqjit_contracts.cpp) · [Verified results](../../demo/benchmarks/results/bytecode-jit-x64-multiple-loops-2026-12-11.json)

Linux Release passed 179 tests. All 39 x86-64 JIT tests passed under ASan, LSan and UBSan, and all 46 LLVM JIT tests passed. The contracts also passed on Win64 under Wine and Linux AArch64 under QEMU. The x86-64 JIT-labelled suite covered **6,853/7,749 implementation lines (88.44%)**, **532/558 functions (95.34%)** and **9,492/15,969 branch outcomes (59.44%)**. The 100% line target still has 896 uncovered lines on this configuration. [Coverage methodology](../../tools/jit_coverage.py) · [Test and coverage results](../../demo/benchmarks/results/bytecode-jit-x64-multiple-loops-2026-12-11.json)

For the isolated sieve comparisons, use the two release executables and the Node version above on the same available CPU. Omitting `--case` and changing `--iterations` to 8000 reruns the full suite.

```sh
python3 tools/run_execution_benchmarks.py --baseline PREVIOUS_X64 --candidate UPDATED_X64 \
  --case sieve_primes --iterations 24000 --runs 7 --threshold 1000 --cpu 6 --output /tmp/sieve-x64.json
python3 tools/run_sqgi_node_benchmarks.py --sqgi UPDATED_X64 --node NODE \
  --case sieve_primes --iterations 24000 --runs 7 --threshold 1000 --cpu 6 --output /tmp/sieve-v8.json
```

## Sort callbacks and the V8 comparison

Object sorting on the handwritten backend fell from **3.926 to 3.173 µs/iteration**. It improved **1.24×** across five full-suite pairs and **1.25×** across seven longer sort-only pairs. Across all 76 kernels, x86-64 improved **1.011×** on geometric mean. LLVM led the updated handwritten backend by **8.54×** on the suite. Node 26.14.0 with V8 14.6.202.34 led by **9.10×**. [Samples, checksums and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-sort-calls-2026-12-11.json)

| Comparison | Updated x86-64 | Other build | Result |
|---|---:|---:|---:|
| Sort vs preceding x86-64, isolated | 3.113 µs | 3.890 µs | Updated x86-64 1.25× faster |
| Sort vs LLVM, suite | 3.142 µs | 0.272 µs | LLVM 11.56× faster |
| Sort vs V8, isolated | 3.148 µs | 0.323 µs | V8 9.76× faster |
| Direct calls vs V8, isolated | 3.782 ns | 3.973 ns | x86-64 1.05× faster |
| GCD/Collatz vs V8, isolated | 0.123 µs | 0.166 µs | x86-64 1.35× faster |

SQGI won four kernels across three full-suite V8 pairs. In longer isolated runs, V8 led by 1.02× on branch calls, 2.74× on math intrinsics and 1.72× on CRC32. The ring queue had a 156.1× V8 lead in the suite. The full comparisons used 8,000 base iterations and the manifest scale for each workload. The isolated tests used larger inputs, five warmups per kernel and alternating fresh processes on logical CPU 6 of the same i7-12700. All timed processes matched an independent interpreter run at the measured input size. [Samples, checksums and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-sort-calls-2026-12-11.json)

SQGI’s heapsort now puts the comparator, current root table and both operands directly in their usual owning VM stack slots. It calls the existing public call API and reads an integer result directly from its stack slot. Other result types go through the existing conversion. A separate trace with 40,000 iterations plus the harness correctness check counted 3,024,175 successful direct calls to `oo_score_cmp` and zero side exits on each handwritten build. With the JIT disabled, the shared sort implementation measured 1.129× in five isolated pairs. [Sort implementation](../../Squirrel3/squirrel/sqbaselib.cpp) · [Public call API](../../Squirrel3/squirrel/sqapi.cpp)

Neon flagged collection and argument-release order when reviewing a proposed C++ scratch buffer. SQGI normally releases an object when its last strong reference goes away. Its cycle collector also traces the VM stack, and a comparator can invoke collection or start another sort. The regression exercises both during a callback, checks the receiver after replacing the root table, and compares the sequence of callback arguments against a separate interpreter VM. It also covers bound closures, floating-point and Boolean results, callback exceptions, resizing the array and a successful native comparator entry. [Callback regressions](../../test/cpp/test_sqjit_contracts.cpp) · [Reference counts](../../Squirrel3/squirrel/sqobject.h) · [VM stack marking](../../Squirrel3/squirrel/sqobject.cpp)

V8’s sort optimizations bring the comparator into compiled code. Separate counters measured 3,010,120 Squirrel comparisons and 1,101,113 JavaScript comparisons for the same 40,000 iterations and checksum 30,221,396. In a second Node-only experiment, both variants used the Squirrel comparator’s explicit sign and tie logic. V8’s built-in sort took **0.328 µs/iteration**. A JavaScript port of Squirrel’s heapsort made the same 3,010,120 comparisons as SQGI and took **0.232 µs/iteration**. That result makes per-comparison cost a stronger target than changing the sorting algorithm alone. The archive includes both diagnostic sources and all seven paired samples on CPU 4. [V8 sort implementation](https://chromium.googlesource.com/v8/v8.git/%2B/6da197431106a2e060aa4ee0e46b0c04b57a7d0c/src/compiler/js-call-reducer.cc) · [Diagnostic sources and measurements](../../demo/benchmarks/results/bytecode-jit-x64-sort-calls-2026-12-11.json)

An earlier prototype also changed the public call path. It sped up sorting 1.31× but made recursive Takeuchi take 4.6% longer in isolation. The sort-only version measured **1.012×** on Takeuchi relative to the original binary. Both traces showed 4,206,128 VM entries for the recursive function with zero direct native successes. `oo_entity_simulation` measured 0.949× in the suite and 0.992× in isolation. `closure_event_bus` measured 0.955× in the suite and 1.014× in isolation. Across eight application components the updated build measured 1.041× on geometric mean, and LLVM led it by 1.069×. The 179 Linux Release tests, 39 x86-64 sanitizer JIT tests, 46 LLVM Release JIT tests and Win64 callback contracts under Wine passed. [Samples, checksums and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-sort-calls-2026-12-11.json)

A separate experiment adapted V8’s use of scaled addressing for integer multiplication. Multiplication by 3, 5 or 9 can use a single `lea` instruction. Nine paired runs of the direct-call kernel measured 3.788 ns with the previous encoding and 3.837 ns with the trial. The measured backend retains its existing multiply instruction. [V8’s 64-bit instruction selection](https://chromium.googlesource.com/v8/v8.git/%2B/2c4fc1dfbd618f734906473e674326f21ee8ecd5/src/compiler/backend/x64/instruction-selector-x64.cc) · [Direct-call workload](../../benchmarks/cases/direct_call/direct_call.nut)

### Choosing a loop for native execution

The prime sieve took **29.04×** as long as V8 in the full suite. SQGI compiled its inner marking loop at bytecode offset 29. At the time of this experiment, the dispatcher returned to the VM when it encountered a different header after installing a loop. Neon proposed measuring the cost of that choice. A diagnostic x86-64 build accepted one selected header at a time. In nine rotating rounds on CPU 4, its ordinary selection took **3.072 µs** per iteration. Selecting the outer loop at offset 6 took **0.715 µs**, a **4.30× experimental speedup**. Selecting offset 37 took 1.837 µs. Each measured the same 24,000 iterations, five warmups and interpreter checksum. Tracing confirmed native entry at the selected offsets. The multiple-loop implementation above applies this finding to ordinary dispatch. [Sieve workload](../../benchmarks/cases/sieve_primes/sieve_primes.nut) · [Loop dispatcher](../../Squirrel3/squirrel/jit/sqjit.cpp) · [Per-header samples and traces](../../demo/benchmarks/results/bytecode-jit-x64-sort-calls-2026-12-11.json)

To compare one kernel against a specific Node build, use the paired runner with both executable paths. It records both the Node and V8 versions. [Runner](../../tools/run_sqgi_node_benchmarks.py)

```sh
python3 tools/run_sqgi_node_benchmarks.py --sqgi X64_SQGI --node NODE \
  --case array_sort_objects --iterations 40000 --runs 7 --threshold 1000 \
  --cpu 6 --output /tmp/sqgi-v8-sort.json
```

## Integer field reads in the object-sort comparator

Object sorting ran **1.31× faster** in the full suite and **1.33× faster** in seven longer isolated pairs. Across all 76 kernels, the updated x86-64 build was effectively tied with the preceding one (0.999× geometric mean). LLVM won 67 kernels and led by **8.63×** on geometric mean. It still sorted objects 13.90× faster than the updated handwritten backend. [Samples, interpreter checksums and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-integer-fields-2026-12-11.json)

| Kernel | Previous x86-64, µs/iteration | Updated x86-64, µs/iteration | Suite speedup | Isolated speedup |
|---|---:|---:|---:|---:|
| Sort array of objects | 5.092 | 3.895 | 1.307× | 1.335× |
| Ring queue | 3.275 | 3.192 | 1.026× | 1.018× |
| Dynamic member lookup | 0.292 | 0.298 | 0.982× | 0.981× |
| LRU cache | 0.648 | 0.722 | 0.898× | 0.999× |

The ring queue gained 1.8% in isolation, and dynamic member lookup took 2.0% longer. The LRU cache had the largest slowdown in the suite, but its medians differed by only 0.1% over seven isolated pairs. The full comparisons alternated seven pairs against the previous x86-64 build and five against LLVM, pinned to CPU 6 with five warmups, 8,000 base iterations and a JIT threshold of 1,000. [Per-kernel measurements](../../demo/benchmarks/results/bytecode-jit-x64-integer-fields-2026-12-11.json)

The object-oriented expression evaluator took 2.2% longer in isolation, and Game of Life took 1.5% longer. Across eight separate application components, x86-64 improved by **1.016×** on geometric mean and LLVM led the updated x86-64 by **1.094×**. The handwritten backend won the graph walk by 2.94×. The application runs used 80,000 base iterations and seed 17. All 24 timed kernel processes and all 24 timed application processes matched the exact counts and checksum text from separate interpreter runs. Forced compilation at threshold 1 also matched for all 84 workloads. [Application workloads](../../test/bench_application_workloads.nut) · [Measurements and interpreter results](../../demo/benchmarks/results/bytecode-jit-x64-integer-fields-2026-12-11.json)

The seven-pair x86-64 comparison took 188 seconds on this host. For a tuning iteration, the paired runner can select a single kernel by its manifest name. The command below completed in 1.42 seconds using the same two frozen binaries, and all six processes matched the interpreter checksum. Replace `OLD` and `NEW` with paths to the builds being compared. [Paired runner](../../tools/run_execution_benchmarks.py) · [Kernel names](../../benchmarks/manifest.json)

```sh
python3 tools/run_execution_benchmarks.py --baseline OLD --candidate NEW \
  --case array_sort_objects --runs 3 --iterations 8000 --threshold 1000 \
  --cpu 4 --output /tmp/sqgi-sort.json
```

The object-sort comparator reads the current scores of two instances and breaks ties with their IDs. Both builds in the previous experiment ran the comparator natively, yet sorting took 5.4% longer on the newer build in isolation. Sampling that build located 26.7% of process CPU samples in the integer field helper and the raw member lookup it calls. The x86-64 compiler was still hashing field names at each read. [Object-sort workload](../../benchmarks/cases/array_sort_objects/array_sort_objects.nut) · [Earlier regression and comparison counts](../../demo/benchmarks/results/bytecode-jit-x64-closures-2026-12-11.json)

A repeat of the object-sort profile on CPU 4 placed 3,887 of 14,836 samples (26.2%) in those two field helpers before the change and zero of 6,465 after it. VM stack pops, native-call dispatch and stack pushes now account for much of the remaining comparator cost. The profiler sampled the whole process, including setup and one warmup. The benchmark timings came from separate processes with sampling off.

Neon proposed testing direct calls to an already compiled sort comparator. Stack pops and pushes alone accounted for 2,055 of 6,465 samples (31.8%) across the updated process. A targeted experiment could compare the existing sort path with one that passes a bounded argument buffer directly, counting comparator calls and checking the sorted output in both builds. The existing path supplies the current root table on every call. On an ordinary return it pops the arguments, converts the result, checks for array resizing and then restores the previous stack top. A prototype must preserve that order, including when a comparator changes the root table. [Sort implementation](../../Squirrel3/squirrel/sqbaselib.cpp) · [Root table and result conversion](../../Squirrel3/squirrel/sqapi.cpp)

V8’s Maglev checks an observed object shape and then loads its field at a known offset. SQGI now uses the field offset from a locked Squirrel class. The generated instructions check the receiver’s class and the field’s live integer tag before reading it. An alternate class or table can still use the ordinary keyed lookup. A changed value type or a missing field can return to the VM. The existing ownership checks precede these loads. [Maglev property loads](https://v8.dev/blog/maglev#known-node-information) · [SQGI field lowering](../../Squirrel3/squirrel/jit/sqjit_backend_x64_memory.cpp)

Gemini Neon suggested a weak class reference so a compiled reader can outlive the observed class without delaying its release hook. The artifact pins the weak reference and compares it with the reference belonging to the live receiver class. This check also works if an allocator reuses the original class’s address. The compiler uses the same dependency list for inlined closures. The installer validates that list and reserves storage before replacing an existing mapping. [Class lifetime](../../Squirrel3/squirrel/sqclass.cpp) · [Code installation](../../Squirrel3/squirrel/jit/sqjit_code.cpp)

The raw native-entry regression compiles a cold reader and runs it on fresh instances, changes a field to a float, destroys the observed class, then passes a class with reversed field order and a table. It verifies the returned value or guard exit on each call. A failed attempt to replace the mapping preserves its result and dependencies. Interpreter and JIT script cases also check that adding a getter to a locked class leaves actual fields accessible, and that a delegated getter runs once per missing key in source order. [Field-read regressions](../../test/cpp/test_sqjit_member_plan.cpp)

### Native getter and setter argument storage

The VM’s fast getter and setter calls pass C++ arrays containing two and three arguments respectively. The previous dispatcher treated any address outside the VM’s own stack as having enough slots for the native artifact. A compiled method can also require scratch space beyond its arguments. The direct dispatcher now treats the argument count as the available extent of a caller-owned buffer, unless the caller explicitly supplies its full capacity. When that buffer is too short, the method can execute on the usual VM stack. VM-backed calls retain their physical and live-slot checks. [Metamethod calls](../../Squirrel3/squirrel/sqvm.cpp) · [Direct-entry guard](../../Squirrel3/squirrel/jit/sqjit.cpp)

The regression invokes the same native reader twice with a fully allocated backing frame. Declaring only the two arguments makes the dispatcher return before changing the result. Declaring the actual capacity then produces the native result. Separate script tests exercise both metamethods with JIT enabled and disabled. The ownership-guard fixture supplies a full frame so it still reaches the release check. The combined build passed all 179 Linux Release tests, all 39 x86-64 JIT tests under ASan, LSan and UBSan, and all 46 LLVM JIT tests in Release. Six MinGW-w64 native-code test executables passed under Wine. [Frame-capacity and ownership tests](../../test/cpp/test_sqjit_member_plan.cpp)

## Closure calls and ring-queue retries

Closure map/reduce ran **8.38× faster** than the previous x86-64 build, reversing its earlier 4.9% isolated slowdown. Across the 76 repository workloads the geometric mean improved **1.029×**. LLVM remained **8.61× faster** by geometric mean and won 67 workloads. On closure map/reduce itself LLVM’s remaining advantage was **2.08×**. [Paired timings, binary hashes and interpreter checksums](../../demo/benchmarks/results/bytecode-jit-x64-closures-2026-12-11.json)

| Workload | Previous x86-64, µs/iteration | Updated x86-64, µs/iteration | Suite speedup | Isolated speedup |
|---|---:|---:|---:|---:|
| Closure map/reduce | 0.790 | 0.094 | 8.38× | 8.52× |
| Ring queue | 3.606 | 3.478 | 1.037× | 1.045× |
| Direct call | 0.00403 | 0.00403 | 1.000× | 1.003× |
| Sort array of objects | 5.119 | 5.466 | 0.937× | 0.949× |

The main comparison used seven alternating pairs of fresh Release processes on CPU 6. The LLVM comparison used five pairs. Each used five warmups, 8,000 base iterations and a JIT threshold of 1,000. All 24 timed processes and a separate forced x86-64 run at threshold 1 matched the interpreter’s exact checksum text and iteration counts. In seven longer isolated pairs, sorting objects took **5.4% longer** and the closure event bus took **1.7% longer**. Both object-sort builds recorded 10,849,467 successful direct calls to the comparator, zero direct guard failures and zero native caller-loop entries. The cause of the timing difference is still open. The suite slowdowns for FFT and `foreach` were below 0.3% in isolation. The direct-call and float-call controls stayed within 0.4%. [Runner](../../tools/run_execution_benchmarks.py) · [Samples, input sizes and host conditions](../../demo/benchmarks/results/bytecode-jit-x64-closures-2026-12-11.json)

The x86-64 compiler can inline a read-only scalar callback passed into a function or hot loop. In `closure_map_reduce`, the two callbacks share bytecode and capture different values for scale and bias. The compiler checks the bytecode prototype once per native entry and takes the scalar values from the actual closure. A closed capture can change between invocations. An open capture can point at a variable the running loop is changing, so it takes the interpreter path. The generated code holds a weak reference to the prototype. V8's call reducer similarly specializes calls after checking a closure's feedback cell. [V8 call reducer, pinned source](https://github.com/v8/v8/blob/12.4.254.21/src/compiler/js-call-reducer.cc#L4722-L4738) · [SQGI call guards](../../Squirrel3/squirrel/jit/sqjit_backend_x64_calls.cpp) · [Closure benchmark](../../benchmarks/cases/closure_map_reduce/closure_map_reduce.nut)

On this workload the previous compiler rejected `apply_sum16` at the call through `fn`. The updated trace shows successful native loop entry at bytecode 3 and successful native whole-function calls. Gemini 4 Neon flagged the open-capture alias during review. The regression warms the code with a closed capture, then passes a closure reading the running loop's own counter. It asserts a native guard exit and checks every iteration's contribution. Further cases exercise alternate closure instances, changed capture types, mixed Boolean and float captures, closure replacement and a callback with observable side effects. [Callback regressions](../../test/cpp/test_sqjit_leaf.cpp)

A three-argument callback exposed a wrong-result bug in native loop entry. Two conditional arms used the same arguments. When execution skipped the first arm, the second could read uninitialized native locals. The compiler now preloads the inputs to paired moves and scalar call arguments when they can be live at entry. A raw native-entry test also enters a zero-trip loop with a marker in an unused argument slot. A scalar marker survives the successful exit. An owning marker forces a retry and leaves the owner and the caller’s active write log intact. A separate test returns a closure over a caller local and checks the value after both zero and twenty native loop iterations. [Callback and native-entry tests](../../test/cpp/test_sqjit_leaf.cpp) · [Loop lowering](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp)

On the ring queue, 7,334 process CPU samples placed 33.6% in VM dispatch, 5.8% in member-cache lookup, 4.4% in native field initialization, 3.4% in write-log destruction and 3.3% in the native retry helper. These are exclusive samples from the closure prototype. A separate trace recorded 767,960 rejected shadow writes, all on the VM getter temporary holding an instance. The optimized prologue now checks ownership before constructing the write log. An entry rejection can retry immediately. A rejection after a speculative write still rolls back before retrying. Compared with the closure-only build, this change alone sped up the ring queue by 1.050× in two independent seven-pair runs on CPUs 4 and 6. The ledger improved 2.3–2.6%, while array writes took 1.1–3.7% longer. LLVM still executed the queue 39.09× faster. [VM getter and call dispatch](../../Squirrel3/squirrel/sqvm.cpp) · [Scalar prologue](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp) · [Native retry](../../Squirrel3/squirrel/jit/sqjit_backend_x64_baseline.inc)

At Neon's suggestion, a diagnostic build counted each reason the retry helper returned. All 287,945 retries in `push` and 288,214 in `pop` found no compiled fallback entry. Both methods use bitwise AND at bytecode 14. Adding bitwise operations to the journaled fallback eliminated the direct-call guard failures on this workload, but took **50.2% longer** in seven isolated pairs. That experiment was discarded. The remaining opportunity is the caller or the fast scalar getter path. A change to the getter must preserve the previous temporary on rollback and the observable order of releases. [Queue workload](../../benchmarks/cases/oo_ring_queue/oo_ring_queue.nut) · [Profile, retry counts and experimental samples](../../demo/benchmarks/results/bytecode-jit-x64-closures-2026-12-11.json)

The updated build passed all 179 Linux Release tests. The 39 x86-64 JIT tests passed under ASan, LSan and UBSan, and all 46 LLVM JIT tests passed in Release. The leaf, contracts and member-plan executables also passed on the Win64 ABI under Wine. [Test registrations](../../CMakeLists.txt) · [Source coverage](#correctness-and-test-coverage)

## Integer predicates and indexed string reads

The predicate and string-indexing build was **1.142× faster** than the previous handwritten build across 76 repository workloads. At the default threshold LLVM led on **67 of 76**, with an **8.94×** geometric mean speedup over the updated x86-64 build. The nine x86-64 wins included matrix arithmetic, array reads and direct calls. [Paired samples and interpreter checksums](../../demo/benchmarks/results/bytecode-jit-x64-predicates-2026-12-11.json) · [Backend selection](../kernels/README.md)

The handwritten backend now emits signed integer comparisons that produce a Squirrel Boolean. An aliased `&&` or `||` keeps its left operand on the taken branch, including its integer value and type. The right operand runs only on the other branch. A join with incompatible live representations returns to the VM. These changes let the finite-state machine and several graph kernels run their inner loops natively. [x86-64 emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp) · [Finite-state-machine benchmark](../../benchmarks/cases/fsm_dispatch/fsm_dispatch.nut)

String hashing initially got slower when those predicates made its inner loop eligible. Tracing showed that the compiler had seen a string receiver and still emitted an array type guard at every native entry. SQGI now guards the observed receiver type, checks the integer index against the live string length and loads an unsigned byte. A negative index counts back from the end. A borrowed string from an already guarded field can use the same load. The shared accessor selector also lets the backend see string fields that its array-only stub would otherwise claim. [Memory lowering](../../Squirrel3/squirrel/jit/sqjit_backend_x64_memory.cpp) · [Accessor selection](../../Squirrel3/squirrel/jit/sqjit_specialize.cpp) · [VM indexing semantics](../../Squirrel3/squirrel/sqvm.cpp)

| Workload | Previous x86-64, µs/iteration | Updated x86-64, µs/iteration | Speedup |
|---|---:|---:|---:|
| Finite-state machine | 3.146 | 0.179 | 17.54× |
| LZ77 compression | 12.975 | 2.476 | 5.24× |
| String hashing and parsing | 0.431 | 0.105 | 4.10× |
| Game of Life | 8.391 | 2.376 | 3.53× |
| Dijkstra | 11.521 | 4.473 | 2.58× |
| Grid breadth-first search | 10.253 | 4.805 | 2.13× |
| Heapsort | 12.978 | 7.505 | 1.73× |

Each full-suite comparison alternated five fresh Release processes per binary on logical CPU 6 of the same i7-12700. The runner used five warmups, 8,000 base iterations and a hotness threshold of 1,000. The timed iteration counts and checksum text for every workload matched a separate interpreter process. All 76 also matched with forced x86-64 compilation at threshold 1. Eight workloads improved by a factor greater than 1.10. [Paired benchmark runner](../../tools/run_execution_benchmarks.py) · [Run settings, samples and binary hashes](../../demo/benchmarks/results/bytecode-jit-x64-predicates-2026-12-11.json)

Closure map/reduce took **4.4% longer** in the suite and **4.9% longer** in seven isolated pairs. Both builds traced the same compiler decisions for the closure workload. The hot helper `apply_sum16` returned to the VM at its call through the function argument, so the cause of the timing difference remains open. The dynamic-key table workload took **5.2% longer** in the suite and **2.3% longer** in isolation. Nested table indexing took **4.5% longer** in the suite and **0.4% longer** in isolation. The ring queue was within 0.2% of its previous time in isolation, and LLVM ran it **39.46×** faster in the backend comparison. [Isolated samples and input sizes](../../demo/benchmarks/results/bytecode-jit-x64-predicates-2026-12-11.json)

Gemini 4 Neon reviewed the V8-style experiment that checked a locked receiver class and resolved several field offsets in one call. Seven alternating runs measured **1.010×** on the ring queue and **1.003×** on the LRU cache relative to the predicate-only build. The prototype was dropped. A separate attempt to inline ownership checks measured **0.991×** and **0.996×** on the same workloads. Neon's proposed next experiment starts with the scalar writes in queue `pop`. Omitting the write journal would require proving that every path after the first store can return without a guard failure or an observable release. Queue `push` also reads the type of `mask` after writing the array. [V8 Maglev on shape checks and field loads](https://v8.dev/blog/maglev#known-node-information) · [SQGI ring queue](../../benchmarks/cases/oo_ring_queue/oo_ring_queue.nut) · [Experimental samples](../../demo/benchmarks/results/bytecode-jit-x64-predicates-2026-12-11.json)

Regression tests check actual native function and loop entries against a separate interpreter VM. They cover signed integer limits, operand-valued short circuits, a skipped or taken modulo-by-zero expression, high-bit bytes, embedded NUL, negative indices, empty strings, wrong receiver types, and numeric index conversion. The 39 x86-64 JIT-labelled tests passed in Release and with ASan/UBSan. The 46 LLVM JIT-labelled tests passed, and the Win64 contracts passed under Wine. [Native regression tests](../../test/cpp/test_sqjit_contracts.cpp)

## Integer bitwise operations and loop entry

In the preceding experiment, the integer bitwise changes sped up the handwritten backend by **1.097×** across the 76 repository workloads, using the geometric mean of the before/after speedups. Binary search improved **15.69×** and CRC32 **9.51×**. In a separate paired comparison at the default threshold, LLVM led on **67 of 76** workloads with a **10.25×** geometric mean speedup. LLVM remains the default bytecode backend. [Benchmark samples](../../demo/benchmarks/results/bytecode-jit-x64-bitwise-2026-12-11.json) · [Backend selection](../kernels/README.md)

The x86-64 compiler previously declined the CRC32 function and its hot loops when they reached a bitwise instruction. The updated trace shows both a successful native loop entry at bytecode 34 and successful whole-function execution. The same instructions occur in binary search to compute the midpoint and in the object-method workload to wrap an array index. [CRC32](../../benchmarks/cases/bitwise_crc32/bitwise_crc32.nut) · [Binary search](../../benchmarks/cases/binary_search/binary_search.nut) · [Object method](../../benchmarks/cases/oo_method_loop/oo_method_loop.nut)

The backend now emits integer AND, OR, XOR, complement and all three shifts for whole functions and loop entries. It materializes full-width literals and folds a right-hand literal into the instruction when its load dominates the use. The existing type guards let integer inputs stay unboxed and return other types to the VM. The pinned V8 source demonstrates separate immediate and variable-count shift encodings. SQGI uses the low **six** bits of the count for its 64-bit integers. [V8 Maglev x64 source](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/x64/maglev-ir-x64.cc#L439-L485) · [SQGI lowering](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp)

Compiling the newly eligible two- and four-iteration varargs loops initially increased their execution time. The backend can now recognize a hot, straight-line `i < bound` loop with an unchanged bound and a unit increment. When it first sees fewer than eight iterations left, it remembers that header. Short calls can finish in the VM and a subsequent long call can enter native code immediately. Setting the threshold to 1 bypasses the short-loop rule for testing. [Loop policy](../../Squirrel3/squirrel/jit/sqjit.cpp) · [Loop entry and interpreter differential tests](../../test/cpp/test_sqjit_contracts.cpp)

| Workload | Previous x86-64, µs/iteration | Updated x86-64, µs/iteration | Speedup |
|---|---:|---:|---:|
| Binary search | 4.577 | 0.292 | 15.69× |
| Bitwise CRC32 | 3.440 | 0.362 | 9.51× |
| Object method loop | 1.757 | 0.509 | 3.45× |
| Higher-order array operations | 2.657 | 1.818 | 1.46× |
| Default parameters and varargs | 0.571 | 0.592 | 0.96× |
| Ring queue | 3.246 | 3.492 | 0.93× |
| Nested table indexing | 0.147 | 0.180 | 0.82× |

Both comparisons used the repository runner on logical CPU 6 of the same i7-12700, alternating five fresh Release processes per binary, with five warmups, 8,000 base iterations and a hotness threshold of 1,000. Six workloads favored the updated x86-64 backend by a factor greater than 1.10, three favored the previous build by that margin, and 67 fell within it. All timed checksums matched the interpreter. A separate pass checked all 76 workloads with the x86-64 threshold set to 1. [Paired runner](../../tools/run_execution_benchmarks.py) · [Samples, binary hashes and checksums](../../demo/benchmarks/results/bytecode-jit-x64-bitwise-2026-12-11.json)

Longer, isolated runs alternated seven processes per build. Binary search improved 15.07× and CRC32 improved 9.66×. The ring queue took 9.6% longer, the LRU cache took 8.3% longer, recursive descent took 7.5% longer and varargs took 4.3% longer. The nested-table slowdown narrowed from 22.5% in the full-suite sample to 2.6% in isolation. The ring-queue trace showed the newly eligible `push` and `pop` methods executing native code. Each measurement used the same input and interpreter checksum for both builds. [Isolated samples and inputs](../../demo/benchmarks/results/bytecode-jit-x64-bitwise-2026-12-11.json)

The regression tests compare 576 integer results against a separate interpreter VM and assert actual native execution. They cover signed and unsigned shifts, counts across the word boundary, live wide literals, branch joins, wrong-type errors, and transfers between short interpreted and longer native loops. All 39 x86-64 JIT-labelled tests passed in Release and with ASan/UBSan, all 46 LLVM JIT-labelled tests passed, and the x64 contract test passed on the Win64 build under Wine. [Runtime contracts](../../test/cpp/test_sqjit_contracts.cpp) · [Encoder tests](../../test/cpp/test_sqjit_x64_emit.cpp)

## Earlier full repository JIT benchmark

Before these changes, LLVM led on 70 of the 76 repository benchmarks at the default hotness threshold. The geometric mean of the LLVM speedups was 12.59×. The handwritten backend won six workloads, including the integer loop and both array-read fixtures. Its compilation latency was substantially lower in the dedicated native probe.

The two Release builds ran all 76 ordinary-Squirrel workloads through the public executable on logical CPU 8. Each timing is the median of five fresh processes per backend, alternating the order within pairs. Each process ran the manifest correctness checks, five warmups per workload, then timed 8,000 base iterations times the manifest scale. All timed checksums matched the interpreter at the timed input size for both thresholds. These measurements include the VM and interpreter fallback. Startup is outside the timed region. [Manifest](../../benchmarks/manifest.json) · [Paired runner](../../tools/run_execution_benchmarks.py) · [Raw samples, checksums and build settings](../../demo/benchmarks/results/bytecode-jit-x64-vs-llvm-2026-12-11.json)

| Hotness threshold | LLVM faster | x86-64 faster | Equal | Geometric mean speedup for LLVM |
|---|---:|---:|---:|---:|
| 1 (benchmark setting) | 74 | 2 | 0 | **12.50×** |
| 1,000 (runtime default) | 70 | 6 | 0 | **12.59×** |

The geometric mean gives each workload equal weight. At the default threshold, LLVM led by more than 10% on 69 workloads and x86-64 led by more than 10% on five. Two were within a factor of 1.10. The earlier nine-workload panel used fewer iterations, isolated each workload in its own process, and used three warmups. Its win count applies only to that panel.

| Workload at threshold 1,000 | x86-64 ns/iteration | LLVM ns/iteration |
|---|---:|---:|
| `numeric_loop` | 6.00 | 9.69 |
| `direct_call` | 7.04 | 6.56 |
| `branch_call` | 7.35 | 4.47 |
| `array_read` | 2.89 | 9.43 |
| `oo_method_loop` | 1,690.38 | 248.25 |
| `string_hash_parse` | 427.12 | 28.75 |

The dedicated whole-function probe also ran five times per backend. On the integer recurrence, x86-64 compiled in 11.76 µs and ran at 5.95 ns per iteration. LLVM compiled in 2.38 ms and ran at 9.72 ns. LLVM accepted all seven probes. x86-64 accepted six and reported an unsupported instruction or operand combination for the floating-point array fixture. The write-log benchmark shows another workload distinction. At 16,000 distinct array indices, LLVM took 114.6 µs per invocation and x86-64 took 677.8 µs. Repeated writes to the same eight indices took 110.1 µs and 96.8 µs, respectively. [Native compilation probe](../../test/cpp/bench_sqjit_compile.cpp) · [Write-log benchmark](../../test/bench_jit_write_log.nut)

The compatibility script now forwards benchmark options to the underlying runner. A regression checks that selecting one case produces its timing row with the requested iteration count and checksum. The JIT-labelled Release suites passed all 39 x86-64 and 46 LLVM entries with this regression. The paired tool validates kernel names against the manifest. Run the comparison from the repository root with each hotness setting.

```sh
for threshold in 1 1000; do
    python3 tools/run_execution_benchmarks.py \
        --baseline build-study-AUTO/sqgi --candidate build-study-LLVM/sqgi \
        --suite kernels --runs 5 --iterations 8000 --cpu 8 --threshold "$threshold" \
        --output "/tmp/sqgi-bytecode-$threshold.json"
done
```

## Correctness and test coverage

The Sparkplug-inspired loop entry fixed a semantic error during on-stack replacement, when the interpreter transfers an already-running loop to native code. In the existing `bytecode_stack_vm` case the VM had evaluated `code[ip++]` before it reached the conditional branch at bytecode 74. The handwritten loop entered at bytecode 69, the target of the native backedge. It executed the increment at 70 a second time, decoded a different instruction and eventually raised an array-index error. The interpreter and LLVM produced the expected checksum. [Workload](../../benchmarks/cases/bytecode_stack_vm/bytecode_stack_vm.nut) · [VM branch dispatch](../../Squirrel3/squirrel/sqvm.cpp) · [x86-64 loop selection and emission](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp)

The first repair kept loops with side-effecting prefixes in the interpreter. The new emitter compiles supported bytecodes in order and keeps values in the VM's slots. Its initial native jump targets the VM's current branch. Each native backedge targets the first bytecode of the predicate. A guard records the exact bytecode to resume. On the stack-VM workload, the trace now shows native execution at bytecode 74 and the checksum agrees with the interpreter. Unconditional scalar literal prefixes can still use the existing scalar emitter. [Baseline emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_baseline.inc) · [Sparkplug design](https://v8.dev/blog/sparkplug)

Five suites exposed a second problem. The scalar emitter could compile the function and then reject its entry whenever a VM temporary still owned a table, closure or instance. Some assignment expressions also returned a reference that the compiled scalar representation could not hold. The backend now retries supported operations using actual VM slots and the existing write journal. If an operation needs the interpreter, it restores speculative heap and stack writes, including the getter temporary. A direct call checks the physical stack bounds before using callee scratch space. The existing guards still protect final releases that can run user code. [Scalar entry and retry](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp) · [Write journal](../../Squirrel3/squirrel/jit/sqjit_write_log.cpp) · [Reference-result regressions](../../test/cpp/test_sqjit_member_plan.cpp)

For a previously successful scalar loop, one interpreter iteration can clear a temporary reference. The backend waits for a repeated guard failure before compiling a second mapping. A checked loop can finish one iteration and return at the backedge. The VM gets a turn to warm its callees before retrying the scalar loop. Without this handoff the direct-call benchmark entered helper-based code once per iteration. With it, the same harness run recorded **six successful native loop entries**, covering the correctness check, three warmups and a timed call of 40,000 iterations. The regression checks the result and an upper bound on native entries over 4,096 iterations, so machine speed does not affect the assertion. [VM handoff](../../Squirrel3/squirrel/jit/sqjit.cpp) · [Native contracts](../../test/cpp/test_sqjit_contracts.cpp)

The Win64 helper-call sequence also exhausted the original 8 KiB emission buffer on the 24-field record test. The encoder now keeps the first 8 KiB inline and grows up to 64 KiB per compilation. Relocations keep their offsets through growth. The encoder checks available space before adding an instruction width or offset, including at the signed integer limit. Tests cover immediates that straddle a growth boundary, relocation after growth, and execution of a loop with long forward and backward branches. [Encoder](../../Squirrel3/squirrel/jit/sqjit_backend_x64_emit.cpp) · [Encoder regressions](../../test/cpp/test_sqjit_x64_emit.cpp) · [Wide-record test](../../test/cpp/test_sqjit_member_plan.cpp)

| Check | Handwritten x86-64 | LLVM |
|---|---:|---:|
| All Release CTest entries, Linux | 178/178 | 185/185 |
| JIT-labelled Release CTest entries, Linux | 38/38 | 45/45 |
| JIT-labelled Debug entries with ASan, LSan and UBSan, Linux | 38/38 | See [LLVM audit](jit-audit-2026-12-11.md) |
| Isolated manifest checksums at JIT thresholds 1 and 1,000 | 76/76 at each | 76/76 at each |
| Win64 C++ test executables, MinGW-w64 under Wine | 6/6 | — |

The interpreter passed all 76 reference cases at both settings. The x86-64 suites that previously failed were `leaf`, `memory`, `objects`, `member_plan` and `float_cache`. All five also ran as Win64 executables under Wine, alongside `contracts`. The Win64 run exercises the generated Windows ABI on a Linux host. Native Windows remains unverified in this study. [CTest registrations](../../CMakeLists.txt)

The new tests distinguish correct output from the native path that produced it. They cover zero trips, a predicate increment, an incoming jump that skips a literal, a counting getter, a type guard after a committed increment, a late guard after a reference assignment, integer and mixed floating-point arithmetic, and a guard at an invalid array index. The getter test checks the side-exit counter as well as the number of callbacks. [Script regressions](../../test/test_jit_loop_regressions.nut) · [Native contracts](../../test/cpp/test_sqjit_contracts.cpp) · [Heap-write regression](../../test/cpp/test_sqjit_member_plan.cpp)

Each row uses a fresh GCC coverage profile. The first two runs used the 38 JIT-labelled tests available at the time. The integer-bitwise, string-indexing, closure, field-read and sort-callback runs each used 39 JIT-labelled tests. The totals cover the shared and x86-64 JIT source linked into `sqgi-core`. The native execution assertions above separately check generated machine code. [Coverage reader](../../tools/jit_coverage.py)

| Linux x86-64 coverage | Lines | Functions | Raw branch outcomes |
|---|---:|---:|---:|
| Before the two-entry emitter | 6,341/7,249 (87.47%) | 461/485 (95.05%) | 8,188/13,837 (59.17%) |
| With the two-entry emitter | **6,635/7,558 (87.79%)** | **510/539 (94.62%)** | **8,938/15,177 (58.89%)** |
| Baseline emitter alone in the two-entry run | 271/281 (96.44%) | 48/53 (90.57%) | 706/1,274 (55.42%) |
| With integer bitwise lowering and short-loop selection | **6,705/7,615 (88.05%)** | **518/546 (94.87%)** | **9,109/15,454 (58.94%)** |
| With integer predicates and indexed string reads | **6,774/7,675 (88.26%)** | **524/550 (95.27%)** | **9,272/15,682 (59.13%)** |
| With guarded closure-parameter calls | **6,873/7,767 (88.49%)** | **529/555 (95.32%)** | **9,465/15,929 (59.42%)** |
| With guarded integer field reads and bounded raw frames | **6,840/7,733 (88.45%)** | **529/555 (95.32%)** | **9,473/15,939 (59.43%)** |
| With comparator callback regressions | **6,840/7,733 (88.45%)** | **529/555 (95.32%)** | **9,474/15,939 (59.44%)** |

The closure run reached 99 more source lines, five more functions and 193 more branch outcomes than the string-indexing run. The field-read build removed duplicate whole-function member lowering and exercised 6,840 lines. The sort-callback run reached one additional raw branch outcome. It leaves 893 uncovered lines across the linked JIT sources. Among the ten uncovered baseline-emitter lines are malformed paired literals, an invalid loop continuation and rollback when retiring a scratch slot would cause an observable final release. The inline float-immediate encoding applies to single-precision configurations. [Main lowering](../../Squirrel3/squirrel/jit/sqjit_backend_x64.cpp) · [Baseline emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_baseline.inc)

## Whole-function timings from the earlier audit

The first experiment forced each backend to compile the same whole functions and checked the returned values against the interpreter. Compilation includes producing and installing the entry point. Warm execution calls that entry directly, bypassing VM dispatch, hotness thresholds and shared C++ specializers. Each cell is the median of five process medians. Each process compiled nine fresh artifacts per accepted case and measured 25 invocations of 40,000 iterations per warm sample. A separate compile-only run measured installation without executing the artifact. [Compile and execution probe](../../test/cpp/bench_sqjit_compile.cpp)

| Whole-function fixture | x86-64 compile, µs | LLVM compile, µs | x86-64 warm, ns/iter | LLVM warm, ns/iter |
|---|---:|---:|---:|---:|
| Integer recurrence | 14.3 | 5,996 | **5.92** | 9.68 |
| Calls | 15.7 | 5,004 | **4.18** | 5.07 |
| Branches | 16.9 | 5,010 | 4.38 | **2.19** |
| Floating-point calls | 13.5 | 3,442 | 2.62 | **2.19** |
| Array read | 11.4 | 3,568 | 2.62 | **0.217** |
| Floating-point array read | Declined | 3,449 | — | 0.630 |
| Array write | 19.2 | 7,965 | 12.95 | **4.57** |

For the branch fixture, LLVM saves about 2.2 ns per iteration after spending roughly 5 ms more on compilation. That pays back at about 2.3 million iterations on this machine, assuming each backend compiles once. The integer recurrence has no such crossover in the measured range because x86-64 won both measurements. This gives a future tiering experiment a workload-specific break-even point to test.

## Public executable after the baseline change

Each cell is the median of nine fresh processes, pinned to logical CPU 8 at the default JIT threshold of 1,000. Each process ran the manifest check, three warmups and one timed call. Order rotated across workloads and backends. All 243 timed checksums matched the interpreter. Units are nanoseconds per benchmark iteration. Each row performs a different amount of work. [Benchmark harness](../../benchmarks/harnesses/sqgi_runner.nut) · [Workload sizes](../../benchmarks/manifest.json)

| Squirrel workload | Interpreter | x86-64 | LLVM |
|---|---:|---:|---:|
| `numeric_loop` | 103.47 | **7.28** | 9.62 |
| `direct_call` | 210.45 | 8.40 | **8.22** |
| `branch_call` | 195.55 | 8.00 | **5.42** |
| `array_read` | 48.18 | **3.47** | 30.75 |
| `array_write` | 98.50 | **25.00** | 58.50 |
| `math_intrinsic` | **788.50** | 860.50 | 845.50 |
| `dynamic_member` | **762.00** | 901.50 | 3,621.00 |
| `oo_method_loop` | 4,551.00 | 5,081.00 | **1,284.50** |
| `string_hash_parse` | 981.00 | 1,177.50 | **66.50** |

The array-read workload makes compilation scope visible. Through the public executable, x86-64 took 3.47 ns per iteration and LLVM took 30.75 ns. In the earlier whole-function probe LLVM could see the four array literals and the enclosing loop together and took 0.217 ns. For the direct-call workload, the middle half of process medians spanned 8.25–8.55 ns on x86-64 and 8.22–8.33 ns on LLVM. That overlap limits the performance conclusion for this case. [Array-read workload](../../benchmarks/cases/array_read/array_read.nut) · [Direct-call workload](../../benchmarks/cases/direct_call/direct_call.nut)

A separate paired run alternated the pre-audit x86-64 executable and the final build on the same CPU. For 2,000 array writes both medians were 25.0 ns per iteration. At 20,000 writes the medians were 22.90 and 22.65 ns respectively. Removing the transient-guard fix made its regression test fail. Direct calls measured 8.48 and 8.40 ns at 40,000 iterations, and 7.98 and 8.66 ns at 400,000. The longer direct-call fixture was about 9% slower in this run. [Array-write workload](../../benchmarks/cases/array_write/array_write.nut) · [Regression](../../test/cpp/test_sqjit_contracts.cpp)

## What to take from V8

1. **Interpreter-compatible loop entry is implemented.** Sparkplug uses interpreter-compatible frames and tracks native code offsets by bytecode position. SQGI applies both ideas to the supported x86-64 loops described above. The compiler records a label per bytecode and uses the actual VM slots for entry and precise side exits. [Sparkplug design](https://v8.dev/blog/sparkplug) · [V8 baseline compiler, pinned source](https://github.com/v8/v8/blob/12.4.254.21/src/baseline/baseline-compiler.cc#L306) · [SQGI baseline emitter](../../Squirrel3/squirrel/jit/sqjit_backend_x64_baseline.inc)
2. **Use the representation established by the integer guards.** Maglev's x64 shift lowering takes a constant count as an immediate and puts a variable count in CL. SQGI now does the same with 64-bit operands. A shift by 64 is an identity, and masking with `0xffffffff` zero-extends the low word. Whole functions and native loop entries use the same encoder. [V8 Maglev representation selection](https://v8.dev/blog/maglev#representation-selection) · [V8 x64 bitwise and shift lowering, pinned source](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/x64/maglev-ir-x64.cc#L439-L485) · [SQGI x64 encoder](../../Squirrel3/squirrel/jit/sqjit_backend_x64_emit.cpp)
3. **Reconcile registers at control-flow joins.** Maglev tracks the incoming register state by predecessor and reconciles values at merge points. SQGI already computes liveness, weights loop references and pins three integer slots. Its four-register floating-point cache keeps values across selected loop edges and flushes at other joins. Prototype predecessor-aware placement for a single floating-point loop with a diamond. Count emitted loads and spills, then measure the executed native loop against both current backends. Include integer/float changes and NaNs in the semantic tests. [Maglev design](https://v8.dev/blog/maglev) · [V8 register merge, pinned source](https://github.com/v8/v8/blob/12.4.254.21/src/maglev/maglev-regalloc.cc#L2225) · [SQGI floating-point loop cache](../../Squirrel3/squirrel/jit/sqjit_backend_x64_float_loops.cpp)
4. **Whole-function side exits remain an extension.** The new loop path can publish a completed prefix and resume the VM at the guarded bytecode. Whole-function retries, including frameless direct calls, still use rollback. A future whole-function extension needs a materialized VM frame and tests for a resumed function that has already stored a reference or invoked a callback. [Native status contract](../../Squirrel3/squirrel/jit/sqjit_backend.h) · [Squirrel write-log ownership rules](../../Squirrel3/squirrel/jit/sqjit_write_log.cpp)

A production decision still needs first-call and steady-state measurements on representative SQGI applications and execution on native Windows.

## Repeating the measurements

The host was an Intel Core i7-12700 running Linux, GCC 13.3.0 and LLVM 18.1.3. Both Release builds used `-O3 -DNDEBUG`, disabled LTO and threaded VM dispatch, and used LLVM for typed kernels. The only backend selection changed was the bytecode JIT. Timing processes were pinned to logical CPU 8 with tracing off and the default hotness threshold of 1,000. The whole-function table was recorded after the first conservative loop-entry repair. The public-executable table was rerun after the two-entry emitter and Win64 buffer fixes. These measurements cover one machine and the stated inputs.

```sh
for backend in LLVM AUTO; do
    build="build-study-$backend"
    cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DSQGI_BYTECODE_JIT_BACKEND="$backend" -DSQGI_KERNEL_BACKEND=LLVM \
        -DSQGI_ENABLE_LTO=OFF -DSQGI_THREADED_DISPATCH=OFF -DSQGI_BUILD_PACKAGER_GUI=OFF
    cmake --build "$build"
    ctest --test-dir "$build" -L '^jit$' --output-on-failure
    taskset -c 8 "$build/sqgi_bench_bytecode_jit" --compile-only
    taskset -c 8 "$build/sqgi_bench_bytecode_jit"
done

SQGI_JIT=1 taskset -c 8 build-study-AUTO/sqgi benchmarks/harnesses/sqgi_runner.nut \
    --case=array_read --bench --iterations=2000 --warmups=3
```

Run the last command with the LLVM build for the second native configuration and with `SQGI_JIT=0` for the interpreter. Pick a CPU available on the target host. The manifest scales the 2,000 base iterations per workload. The direct probe prints all accepted execution measurements and exits nonzero if any requested execution fixture was declined. Its compile-only mode lists each accepted and declined fixture explicitly.

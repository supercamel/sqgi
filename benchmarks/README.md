# SQGI Cross-Runtime Benchmarks

The suite compares SQGI with Node.js, GJS, Python, and an optimized C++ baseline. The default run includes **148 kernels**. The original 76 keep their source, order, scales, and correctness checks.

## Choosing a workload

| Flag | Cases | When to use it |
|---|---:|---|
| `--kernel-set all` | 148 | Default for new comparisons |
| `--kernel-set protocol` | 4 | Decode fields, validate header bytes, append pairs and copy cached metadata |
| `--kernel-set columns144` | 144 | Replay the suite before the protocol cases |
| `--kernel-set traces142` | 142 | Replay the suite through channel mix and rollup tree |
| `--kernel-set columns` | 2 | Exercise computed keys on mixed records and changing sort order |
| `--kernel-set maps140` | 140 | Repeat the suite through order amendments and station totals |
| `--kernel-set traces` | 2 | Exercise mixed numeric fields, shared receivers and recursive updates |
| `--kernel-set calls138` | 138 | Repeat the suite through recursive calls and reductions |
| `--kernel-set maps` | 2 | Exercise changing tables and arrays retained in tables |
| `--kernel-set filters136` | 136 | Repeat the suite through the time window and queue workloads |
| `--kernel-set calls` | 2 | Exercise recursive methods and seeded reductions |
| `--kernel-set thresholds134` | 134 | Replay the suite through the pricing and sensor workloads |
| `--kernel-set links132` | 132 | Replay the suite through the object link updates |
| `--kernel-set captures130` | 130 | Repeat the comparison through the mutable closures |
| `--kernel-set temporaries128` | 128 | Repeat the comparison through the numeric temporaries |
| `--kernel-set handoffs126` | 126 | Repeat the comparison through the object handoffs |
| `--kernel-set buffers124` | 124 | Repeat the comparison through the private buffer workloads |
| `--kernel-set updates122` | 122 | Repeat the comparison through the two method updates |
| `--kernel-set scalar120` | 120 | Repeat the comparison through the two scalar math workloads |
| `--kernel-set ranges118` | 118 | Repeat the comparison through the two range and distance workloads |
| `--kernel-set cycles116` | 116 | Repeat the comparison through the two periodic workloads |
| `--kernel-set keys114` | 114 | Repeat the comparison through the two string table workloads |
| `--kernel-set pools112` | 112 | Repeat the comparison through the two floating-point object workloads |
| `--kernel-set graphs110` | 110 | Repeat the comparison through the two linked object loops |
| `--kernel-set trees108` | 108 | Repeat the comparison through the two nested method loops |
| `--kernel-set indexed106` | 106 | Repeat the earlier comparison through the two indexed table loops |
| `--kernel-set records104` | 104 | Repeat the earlier comparison through the two indexed object loops |
| `--kernel-set prior` | 102 | Repeat the classic kernels and ten stateful steps in their original order |
| `--kernel-set classic` | 92 | Repeat the core and extended comparison without the stateful steps |
| `--kernel-set core` | 76 | Reproduce earlier JIT studies |
| `--kernel-set extended` | 16 | Check larger working sets and dynamic workloads in isolation |
| `--kernel-set steps` | 10 | Exercise nested calls, temporary objects and state changes between calls |
| `--kernel-set records` | 2 | Exercise ordered updates to indexed objects through methods and callbacks |
| `--kernel-set indexed` | 2 | Exercise strided access to table rows and transfers between aliased rows |
| `--kernel-set trees` | 2 | Exercise nested method calls with different receiver classes and shared state |
| `--kernel-set graphs` | 2 | Follow shared paths and relink objects while updating state |
| `--kernel-set pools` | 2 | Update arrays of objects through methods that mix integer and floating-point values |
| `--kernel-set keys` | 2 | Count and delete dynamically generated string keys |
| `--kernel-set cycles` | 2 | Exercise changing periods and conditional floating-point returns |
| `--kernel-set ranges` | 2 | Track running extrema and distances across changing object state |
| `--kernel-set scalar` | 2 | Compute interval bounds and mix two channels with a varying phase |
| `--kernel-set updates` | 2 | Update a floating-point field and transfer balances between indexed objects |
| `--kernel-set buffers` | 2 | Overwrite a ring of doubles and grow and drain an aliased stack |
| `--kernel-set handoffs` | 2 | Change the order of shared receivers and retain earlier objects across replacements |
| `--kernel-set temporaries` | 2 | Mix integer and floating-point state and combine short-lived objects |
| `--kernel-set captures` | 2 | Share state between callbacks or select between two private states |
| `--kernel-set links` | 2 | Reverse a chain and reorder a cache with shared references |
| `--kernel-set thresholds` | 2 | Change pricing rules and filter a feedback signal |
| `--kernel-set filters` | 2 | Test a time window that wraps around and a packet queue with optional fields |

All four Python comparison and warmup drivers accept this option for the kernel suite. Direct language runners use `--kernel-set=core` or `--kernel-set=extended`. Combine a set with `--case` to select one member in drivers that support single cases. An empty selection is an error.

For a warmed comparison of the stateful steps against Node, run from the repository root.

```bash
python3 tools/run_sqgi_node_benchmarks.py --sqgi build-x64/sqgi \
  --kernel-set steps --iterations 240000 --warmups 8 --threshold 1000 \
  --runs 7 --cpu 2 --output /tmp/sqgi-steps.json
```

The warmed comparison drivers report each group separately in `summary`. They divide the median SQGI time per kernel by the reference median, then take an equal-weight geometric mean. For two SQGI builds the numerator is the candidate. Lower ratios are better. Wins count ratios below 1 and exclude ties. A group measured alone can differ from the same group in a full run because process history affects compilation and allocation. Compare like settings and check individual kernels as well as the mean.

## Protocol processing

Four cases isolate work from Squeeze and sqsql. They exercise normal Squirrel
code, including the loops around the helpers. They do not open sockets, serve
requests or query a database.

| Case | Work per iteration | What the checksum tests |
|---|---|---|
| [Wire fields](cases/wire_fields/wire_fields.nut) | Read a name terminated by a zero byte and a big-endian integer | Binary string contents, field length and final cursor position |
| [Header tokens](cases/header_tokens/header_tokens.nut) | Check each byte against a range and a captured array | Early returns, embedded zeros and changes to the table |
| [Response pairs](cases/response_pairs/response_pairs.nut) | Append two pairs through chained methods, periodically clearing the list | Receiver identity, fresh arrays and writes through aliases |
| [Field copies](cases/field_copies/field_copies.nut) | Copy cached metadata or build a fallback on a miss | Independent copies, misses and replacement of a cache entry |

To run these cases alongside Node, GJS, Python and C++, start at the repository
root. Choose an available CPU on the machine doing the comparison.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DSQGI_BYTECODE_JIT_BACKEND=AUTO -DSQGI_KERNEL_BACKEND=NATIVE
cmake --build build --target sqgi-bin sqgi_bench_cpp_kernels --parallel
python3 tools/run_runtime_benchmarks.py --sqgi build/sqgi \
  --cpp build/sqgi_bench_cpp_kernels --kernel-set protocol \
  --iterations 80000 --warmups 5 --runs 5 --threshold 1 --cpu 4 \
  --output /tmp/sqgi-protocol.json
```

Use `--kernel-set columns144` to replay the preceding suite. To compare two
SQGI executables over all 148 cases, use the current harness for both.

```sh
python3 tools/run_execution_benchmarks.py --baseline build-old/sqgi \
  --candidate build/sqgi --cpu 4 --runs 5 --iterations 80000 \
  --output /tmp/sqgi-all.json
```

The low threshold measures hot code. The normal threshold also matters for
short requests. The `sqgi_test_benchmark_kernels` CTest checks the four outer
loops in JIT traces at a threshold of 1,000 on both handwritten backends.
The `sqgi_test_private_protocol_` tests cover malformed data, captured arrays,
cache misses, reference identity and recovery after a guard fails.

### Local x86-64 results

On a Core i7-12700 running Linux, the commands above gave these median
times in nanoseconds per iteration with the handwritten x86-64 backend and
Node v26.15.0. Each process ran five warmups before the timed loop.

| Case | SQGI | Node |
|---|---:|---:|
| Wire fields | 20.24 | 13.45 |
| Header tokens | 5.15 | 9.06 |
| Response pairs | 18.16 | 18.83 |
| Field copies | 9.43 | 19.20 |

The geometric mean of SQGI time divided by Node time was 0.798 across
these four cases. Node still finished the wire reader about a third sooner.
Compared with SQGI `fa2fee3` using the same harness, the elapsed time ratio
was 0.909 across all 148 cases and 0.998 across the original 144. Both
Release builds used GCC and their default interpreter dispatch settings.
Short loops can vary by several percent between runs. Repeat individual
cases with `--case NAME --iterations 6000000 --runs 25` to investigate them.

These measurements cover hot loops on one machine. ARM64 performance and
end-to-end HTTP throughput require separate measurements.

## Computed keys and changing sort order

* [Counter banks](cases/counter_banks/counter_banks.nut) switches between two records whose fields were inserted in different orders. A rolling checksum selects the next counter. Each update uses the result of a compound assignment and reads the corresponding field through a second reference.
* [Ranked feed](cases/ranked_feed/ranked_feed.nut) uses a mutable string field to choose a weight. It changes one entry, sorts six entries and reads the same entry through an alias. The serial number makes every rank unique, so tie ordering cannot affect the result.

Use `--kernel-set columns` to run these two cases independently. Use `--kernel-set traces142` for comparisons with the previous suite.

## Changing receivers and recursive updates

* [Channel mix](cases/channel_mix/channel_mix.nut) samples two of four channels in order. The first call stores an integer and the second stores a float. When both calls select the same channel, the second must see the first write.
* [Rollup tree](cases/rollup_tree/rollup_tree.nut) updates a ten-node tree. The three branches have one, two and three leaves. Each node mixes the previous input into its new subtotal before visiting the children.

Run the pair with `--kernel-set traces`. The tests compare both kernels with Python and the interpreter at 4,099 iterations and require a direct native hit on each nested method on ARM64 and x86-64. A hit establishes that the method ran natively at least once. The separate [method-tree suite](../test/cpp/test_sqjit_method_trees.cpp) checks sustained execution across changes in state.

## Changing tables and retained arrays

* [Order amendments](cases/order_amendments/order_amendments.nut) tracks quantity changes across 251 signed order IDs. Orders can settle, disappear, and reopen. The checksum combines settled units with a weighted sum of open orders.
* [Station totals](cases/station_totals/station_totals.nut) keeps an independent pair of counters for each of 113 stations. Revisiting a station updates its original pair. A final scan weights counts and signed readings by station ID.

Use `--kernel-set maps` to run these together. The checks at 4,099 iterations cover multiple passes over the keys. The ARM64 tests require native execution and compare the results with Python and the interpreter.

## Recursive calls and callbacks

* `subtree_score` walks a variable-depth binary tree. The left result determines the next right branch. A field on the shared receiver counts every visit, including early exits.
* `burst_gate` filters a ring of readings by position, then folds the selected values in order. Quiet intervals empty the filter, so the result must equal the seed. The result affects the next burst.

Run both with `--kernel-set calls`. The ARM64 tests check native execution and compare both results with the interpreter and Python.

## Time windows and packet queues

* `window_match` tests membership in a half-open time window on a wrapping clock. The result of each test changes where the next window starts.
* `packet_queue` replaces an entry in a ring buffer, then reads the previous packet through a saved reference. Some packets have an extra field, including packets whose extra field holds zero.

Use `--kernel-set filters` to run both. ARM64 tests check that the window runs as native scalar code and that the packet loop uses private records.

## Changing thresholds

* `parcel_rates` calls a tariff method through an account. The tariff changes halfway through the batch, and the account keeps its balance. Both fee thresholds are inclusive. An odd iteration count puts the extra parcel in the second batch.
* `sensor_gate` accepts a signed reading at or above a threshold and returns a reset value otherwise. Each result determines the threshold for the next reading, so a branch error can affect later iterations.

Use `--kernel-set thresholds` to run both cases. The correctness checks require the graph compiler to execute their hot loops on both handwritten backends.

## Changing object links

| Case | What the checksum tests |
|---|---|
| [`reverse_chain`](cases/reverse_chain/reverse_chain.nut) | Move one of 19 nodes from the pending list to the front of the reversed list per step. Restart at each end. Weight each visited ID by the step and check the final split and order of the two lists. |
| [`hot_pages`](cases/hot_pages/hot_pages.nut) | Promote one of three pages, update its counter in a nested method and read a bookmarked page that can alias it. Include the ordered final counters and the bookmark. |

The [kernel tests](../test/test_benchmark_kernels.py) compare both cases with Python and require native loop execution on ARM64 and x86-64. The [link regression](../test/cpp/graph_links.nut) checks the interpreter and JIT agree on link identity, completed writes and errors after a receiver becomes null.

## Mutable captures

| Case | What the checksum tests |
|---|---|
| [`rolling_tally`](cases/rolling_tally/rolling_tally.nut) | Two closures credit and charge the same balance. A conditional extra credit changes the value seen by the next charge. The checksum includes each charge result and the final balance. |
| [`dual_integrator`](cases/dual_integrator/dual_integrator.nut) | Two calls to one factory create independent accumulators with different weights. Switch the active callback every four samples. Include both final states so that aliasing changes the checksum. |

The [kernel suite](../test/test_benchmark_kernels.py) checks both closures against Python and requires native execution on x86-64 and ARM64. The [closure fixture](../test/cpp/closure_arena.nut) also exercises a replaced factory, escaping closures, variable arguments and recovery after a division error. See the [ARM64 results](../docs/internals/jit-audit-2026-12-11.md#local-closures-on-arm64).

## Numeric temporaries

| Case | What the checksum tests |
|---|---|
| [`level_gate`](cases/level_gate/level_gate.nut) | Route samples among four channels. A threshold crossing resets a gain and an integer counter. Each channel holds its gain until the counter expires, then decays. Include the filtered output and final state from two channels. |
| [`quote_spread`](cases/quote_spread/quote_spread.nut) | Merge two price quotes into a third using the maximum bid and minimum ask. Add the signed spread to the total. The loop keeps no reference to any of the three quotes. |

The [regression suite](../test/test_benchmark_kernels.py) compares both kernels with Python and requires native entry on both handwritten backends. [Direct ARM64 checks](../test/cpp/test_sqjit_object_plan.cpp) also exercise a loop that retains alternating instances and another that can reclaim temporary instances. See the [timings and coverage](../docs/internals/jit-audit-2026-12-11.md#numeric-temporaries-on-arm64).

## Object handoffs

| Case | What the checksum tests |
|---|---|
| [`relay_chain`](cases/relay_chain/relay_chain.nut) | Two stateful relays can run in either order. Both stages can also use the same receiver. Sum the returned values and include each relay’s final state with a different weight. |
| [`peak_hold`](cases/peak_hold/peak_hold.nut) | A new sample can replace the current peak after its value decays. Keep a separate reference to the peak at the start of each 64-sample window. Include its age and the current peak in the result. |

The [benchmark test](../test/test_benchmark_kernels.py) compares both workloads with Python and checks native entry on the handwritten backends. The [object fixture](../test/cpp/object_arena.nut) checks inheritance, optional fields, aliases and allocation lifetimes against the interpreter. The [ARM measurements](../docs/internals/jit-audit-2026-12-11.md#private-objects-on-arm64) cover these workloads and the original cases.

## Private buffers

| Case | What the checksum tests |
|---|---|
| [`rolling_power`](cases/rolling_power/rolling_power.nut) | Maintain the sum of squared samples over a moving window of 128 entries. Subtract the old value before overwriting it. Weight each intermediate sum and include the final sum. |
| [`stack_fold`](cases/stack_fold/stack_fold.nut) | Append integer samples to a stack and check its length through another reference. Drain variable-size batches in reverse order, including the final partial batch. Each pop contributes to an order-sensitive checksum. |

The [benchmark regression](../test/test_benchmark_kernels.py) checks the results against Python and requires native execution on both handwritten backends. The [array fixture](../test/cpp/array_arena.nut) compares aliases, changes in capacity, exceptional inputs and floating-point comparisons against the interpreter. See the [Orange Pi measurements](../docs/internals/jit-audit-2026-12-11.md#private-arrays-on-arm64) for the timed results.

## Method updates

| Case | What the checksum tests |
|---|---|
| `pressure_control` | A changing target selects one of two signed position increments. The sum of the errors after each update and the final position both contribute to the result. |
| `till_pairs` | A transfer debits one object before crediting another. Some indices refer to the same object. The checksum includes both balances after each transfer and all final balances weighted by index. |

The [benchmark regression](../test/test_benchmark_kernels.py) compares both cases against Python and checks which compiler ran each native loop on x86-64 and AArch64. A [separate fixture](../test/cpp/method_updates.nut) checks skipped writes, changing receivers, aliases and integer negation at the signed limit. See the [method update study](../docs/internals/x86-64-jit-study.md#method-updates) for timings.

## Scalar math

| Case | What the checksum tests |
|---|---|
| `interval_bins` | Compute a radius using the square root of a shifted absolute value. Count the unit bins between the rounded lower and upper endpoints. A separate weight on the lower endpoint detects shifts that preserve width. |
| `rotor_mix` | Mix two changing channels with the cosine and sine of a shared phase. Unequal weights and opposite signs distinguish the two results. |

The [regression driver](../test/test_benchmark_kernels.py) checks both cases against Python at 4,099 iterations. On x86-64 and AArch64 it also requires native loop execution without repeated guard failures. The [scalar math study](../docs/internals/x86-64-jit-study.md#scalar-math) compares the two cases and the existing math kernels.

## Ranges and distances

The [regression driver](../test/test_benchmark_kernels.py) compares both kernels against Python. On x86-64 it also checks that the JIT runs the loop and the nested method together.

| Case | What the checksum tests |
|---|---|
| `segment_bounds` | Reset the minimum and maximum every eight samples, sum the span after each update and include the final bounds. |
| `taxicab_tracks` | Interleave 16 tracks and accumulate the Manhattan distance from each track’s previous position. A weighted sum checks every final coordinate. |

## Periodic inputs and conditional returns

Both cases use the same arithmetic in Squirrel, C++, JavaScript and Python. The [regression test](../test/test_benchmark_kernels.py) checks the result against Python and requires native loop execution on x86-64.

| Case | What the checksum tests |
|---|---|
| `cycle_offsets` | Score signed offsets starting before the origin. The same function receives periods of 128 and 131. Negative remainders keep the sign of the dividend. |
| `shock_absorber` | Use three return paths to update a floating-point estimate from a sequence of readings. The sum of squares and final estimate depend on every update. |

## Computed string keys

Both kernels build tables inside each invocation. [The regression driver](../test/test_benchmark_kernels.py) compares their results with Python and requires traces showing native execution of the enclosing function on x86-64. It applies the same requirement to the existing `word_freq_index` kernel. See the [measurements](../docs/internals/x86-64-jit-study.md#computed-string-keys).

| Case | What the checksum tests |
|---|---|
| [`trigram_rank`](cases/trigram_rank/trigram_rank.nut) | Slide a three-byte window through a repeating string. Combine the frequency of each window with the running peak, position and number of distinct windows. |
| [`session_expiry`](cases/session_expiry/session_expiry.nut) | Open, increment, close and reopen sessions using generated names. Mix the counts at closure and reopening with the sizes of both tables. |

## Floating-point arrays and objects

These [two kernels](../docs/internals/x86-64-jit-study.md#floating-point-arrays-and-objects) mix integer indexing and double arithmetic. The [tests](../test/test_benchmark_kernels.py) compare their results to the Python implementations and check that the x86-64 JIT executes both loops natively.

| Case | What the checksum tests |
|---|---|
| [`envelope_bank`](cases/envelope_bank/envelope_bank.nut) | Three of 16 channels receive a sample on each frame. Each channel smooths a rising signal faster than a falling one. The result combines the frame peaks after gain adjustment with all final levels. |
| [`stock_blend`](cases/stock_blend/stock_blend.nut) | A sale may first replenish a stock line and change its average cost. Two indices refer to the same line. The result combines sale costs with the final value of each entry, weighted by position. |

## Linked object graphs

These cases run the same operations in Squirrel, JavaScript, Python and C++. The [kernel checks](../test/test_benchmark_kernels.py) compare the results with Python and require both loops to run natively on x86-64. See the [timings and reproduction steps](../docs/internals/x86-64-jit-study.md#linked-object-graphs).

| Case | What the checksum tests |
|---|---|
| [`decision_dag`](cases/decision_dag/decision_dag.nut) | Each step updates the scores along one path through a 19-node graph. Different paths can reach the same descendant. The checksum includes all final scores, weighted by position. |
| [`job_splice`](cases/job_splice/job_splice.nut) | A queue rotates the first of 13 jobs to the tail when its time slice expires. The result includes the work on each turn, final order, remaining time slices and tail identity. The walk must finish after 13 jobs. |

## Nested method calls

The two cases use the same integer operations in Squirrel, JavaScript, Python and C++. The [regression tests](../test/test_benchmark_kernels.py) compare each checksum with Python and require the x86-64 loop to execute natively.

| Case | What the checksum tests |
|---|---|
| [`signal_path`](cases/signal_path/signal_path.nut) | Two stages apply a gain and a bitwise transform in opposite orders. Both stages call the same method with different classes at each call site. |
| [`shared_meters`](cases/shared_meters/shared_meters.nut) | Two ports start with separate meters. Halfway through, the second port switches to the first meter. The loop reads both values after both writes. The checksum includes the disconnected meter’s final value. |

## Indexed tables

Both cases create their rows inside the timed function and include the final state in the checksum. The Squirrel implementations use tables. C++ uses structs and follows the same row identities. The x86-64 regression suite checks that each update loop runs natively.

| Case | What the checksum tests |
|---|---|
| [`quota_refill`](cases/quota_refill/quota_refill.nut) | Visit 29 rows with a stride of 11 and a nonzero starting offset. Vary the field insertion order. Each visit updates both credit and the visit count. |
| [`bin_transfer`](cases/bin_transfer/bin_transfer.nut) | Debit one row and credit another. Two indexes share a row, so the credit must observe the debit even when the indexes differ. |

## Indexed records

Both cases include the final state of every object in their checksum. The C++, JavaScript, Python and Squirrel implementations use the same integer operations and initial values. The x86-64 regression test also verifies that each counted loop executes natively.

| Case | What changes during the loop |
|---|---|
| `histogram_decay` | A callback feeds one bin and decays another. Their indexes sometimes coincide, so the second operation must see the first write. |
| `phase_wheel` | The loop selects one of seven voices in order. Each voice advances a wrapping phase at its own rate and shifts the result by its own precision. |

These loops create fresh state on each invocation. The separate `--suite persistent` comparison keeps objects across calls to a step function. Report those results separately when comparing runtime performance.

## Stateful steps

Each kernel constructs its own state once per invocation and advances it across the timed loop. The cases combine nested methods, temporary objects and changing state. See the [six-runtime comparison and regression coverage](../docs/internals/x86-64-jit-study.md#stateful-method-benchmarks).

| Kernel | Work per step |
|---|---|
| `stereo_dynamics` | Update a compressor envelope and mix temporary stereo pairs. |
| `brush_history` | Smooth a sample and read an older sample from a ring of retained objects. |
| `sensor_bank` | Update a bank of filters, periodically removing and reconnecting one filter. |
| `tariff_switch` | Change the pricing policy and discount while accumulating usage and cost. |
| `curve_length` | Approximate a cubic curve with 16 chords. Each distance needs both the previous and the newly allocated point. |
| `spring_ring` | Advance two coupled nodes, updating the same node twice every 32 steps. Retain a position snapshot for 16 steps. |
| `kinematic_arm` | Compose four planar joint transforms and measure tracking error. Exchange the wrist every 128 steps while preserving each joint's angle. |
| `parcel_batches` | Change wrapping policy every 64 steps. Each parcel creates a candidate batch, and only a completed batch becomes the saved record. |
| `drift_monitor` | Remove and restore a sensor calibration while tracking variation. A valid zero offset must remain distinct from a missing value. |
| `ray_reflect` | Normalize a direction and reflect it twice with overloaded vector operators. The second bounce overrides a default argument. |

The [benchmark checks](../test/test_benchmark_kernels.py) compare the interpreter and JIT with Python at 4,099 iterations. On x86-64 they require native execution of every enclosing kernel, plus a trace and a successful direct call for each named entry method. The short `observeDrift` method falls below the recorder threshold, so only the enclosing kernel has a native execution requirement there. The [arena regressions](../test/cpp/arena_lifetimes.nut) exercise native entry, long loops, aliases, nullable fields and guard recovery. The [method-tree regressions](../test/cpp/method_trees.nut) check values, identity, mutation order and recovery on each of 24 separate fixtures. Run these checks with the following command.

```sh
ctest --test-dir build -R 'benchmark_kernels|sqjit_method_trees|sqjit_object_plan' --output-on-failure
```

## Extended cases

| Kernel | Work per iteration |
|---|---|
| `pointer_chase` | Follow eight dependent loads around one shuffled 32,768-entry cycle. A scale of four amortizes initialization. |
| `sparse_matvec` | Multiply a variable-length compressed row by a rotating input vector. |
| `window_distinct` | Update distinct counts over a rolling window of 1,024 samples. |
| `heat_stencil` | Relax one checkerboard row of a 32×32 grid with fixed edges. |
| `word_freq_index` | Slice a word from a generated corpus and update its string-keyed count. |
| `csv_quoted` | Scan a row with quoted commas, doubled quotes or empty fields. |
| `varint_delta` | Decode a variable-length signed delta and update the stream position. |
| `path_normalize` | Split a path, resolve dot segments using a stack and rebuild it. |
| `record_shapes` | Read an optional field and update a common field across eight record layouts. |
| `mixed_samples` | Insert an integer, fraction or missing reading and combine it with a previous reading. |
| `closure_pipeline` | Feed four captured states in sequence and replace one stage every 32 steps. |
| `undo_history` | Push or undo a linked edit, dropping the history every 128 steps. |
| `union_find` | Merge graph components with path halving and union by size. |
| `timer_heap` | Reschedule the earliest of 128 timers, breaking ties by timer ID. |
| `spatial_grid` | Search nine neighbouring cells for nearby points, then insert a point. |
| `sheet_recalc` | Update one input and recompute affected cells through four spreadsheet layers. |

Inputs are deterministic. Each invocation builds its own state inside the timed function, including the index cycle and word corpus. These are scripted algorithms using native language representations. For example, C++ represents nullable readings with a double and a flag, JavaScript uses Number and null, and SQGI exercises integer, float and null values. A JIT-enabled run includes interpreter fallback. The [x86-64 study](../docs/internals/x86-64-jit-study.md#mixed-numeric-arrays-and-temporary-queues) records native execution, warmup and full-suite results.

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

For historical comparisons only, use `--sqgi-llvm build-llvm/sqgi` to include a deprecated LLVM build and `--sqgi-baseline build-old/sqgi` to compare an earlier build in the same rounds. Each runtime is checked against the interpreter before its sample is recorded.

Use `--case=<name>` to run a single benchmark in any runtime.

```bash
./build/sqgi benchmarks/harnesses/sqgi_runner.nut --bench --iterations=20000 --warmups=5 --case=mandelbrot
node benchmarks/harnesses/js_runner.js 20000 5 --case=mandelbrot
gjs benchmarks/harnesses/js_runner.js 20000 5 --case=mandelbrot
python3 benchmarks/harnesses/python_runner.py 20000 5 --case=mandelbrot
./build/sqgi_bench_cpp_kernels 20000 5 --case=mandelbrot
```

## Measuring SQGI warmup

Use a Release build and choose a CPU available to the process. Run from the repository root.

```bash
python3 tools/run_jit_warmup.py \
  --x64 build/sqgi \
  --iterations 24000 --threshold 1000 --runs 5 --passes 6 --cpu 2 \
  --output /tmp/sqgi-warmup.json
```

For Linux AArch64, use `--aarch64 build/sqgi` in place of `--x64 build/sqgi`. To compare the deprecated LLVM JIT, add `--llvm build-llvm/sqgi` for the same machine. The [AArch64 study](../docs/internals/jit-audit-2026-12-11.md#aarch64-loop-entry-and-performance) records the device measurements and test coverage.

The driver alternates fresh processes. Each pass calls every selected kernel once at full size. A separate interpreter process supplies the expected checksums, so the first timed invocation starts cold. Add `--case direct_call` to isolate one kernel.

The JSON separates untraced call and process times from traced compilation time. The compiler counters include rejected attempts and lazy checked code generation. The first pass can include interpreter execution before the JIT threshold is reached. Later passes can still trigger compilation. Use `tools/run_sqgi_node_benchmarks.py` for warmed comparisons against Node.

## Adding a New Benchmark Case

1. Create `benchmarks/cases/<name>/` with `<name>.nut`, `<name>.js`, `<name>.py`, and `<name>.hpp`.
2. Add a manifest entry with a group, iteration scale, known checksum, check length, tolerance, and numeric type. Use `extended` for general kernels, `steps` for stateful method trees, `records` for indexed objects, `indexed` for indexed tables, `trees` for nested calls, `graphs` for linked objects, `links` for changes in object references, `pools` for floating-point arrays of objects and `keys` for computed string keys. Give each step a unique `trace_method` or set it to `null` and document why the inner method cannot form a trace. Give each record, table, tree, graph or pool case the name of its `native_loop`. Entries without a group belong to the frozen core.
3. Rebuild `sqgi_bench_cpp_kernels`. CMake generates the C++ registry from the manifest.
4. Run `ctest --test-dir build -R 'benchmark_kernels|jit_perf_correctness'` and the five-runtime comparison above. The test checks the SQGI interpreter and JIT against Python at 4,099 base iterations. The comparison checks timed outputs against the interpreter.

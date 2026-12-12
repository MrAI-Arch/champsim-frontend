# Frontend Implementation History

This timeline explains why the repository contains both offline tools and a ChampSim timing model, and which questions each stage was intended to answer.

## 1. Freeze the trace population

The work started by fixing a reproducible SPEC CPU2026 population rather than selecting traces after seeing simulator results. The delivered dataset contains 422 runtime-matched SimPoints from cactus, omnetpp, cpython, llvm, cppcheck, gem5, flightdm, and ns3. Every point keeps its original weight, exact warmup/measurement parameters, point-specific register mapping, dynamic trace, static disassembly, and validation receipts.

Later, the independent PostgreSQL/BenchBase BTB collection was folded into the same shared data root. The current unified catalog contains 422 SPEC points plus 152 PostgreSQL points. This makes the trace source explicit while keeping the frontend simulator repository free of multi-hundred-gigabyte payloads.

## 2. Build the offline supply bound

The first implementation was a C++17 replay tool. It answered a narrow question: if branch outcomes and instruction bytes are known, how many instructions could a 16-wide frontend supply under ordinary one-block, two-block, and stable trace-cache delivery? The tool established fetch-window rules, taken-branch limits, stability training, warmup exclusion, compressed-trace validation, weighted aggregation, and capacity curves.

The first path experiments then asked a different question: how often do two complete paths occur for the same ordinary block start, and how much correct prefix does the second path add? The path profiler introduced common anchors, online and oracle ranking, minimum repeated observations, shared-prefix/equal-slot storage metrics, and explicit warnings that correct prefix length is not instructions per cycle.

This stage exposed the difference between 2-taken and 2-path. A second ordinary block per cycle increases bandwidth. A second stored path increases the number of dynamic outcomes that can be represented at a single start PC.

## 3. Separate the frontend from ChampSim fetch

The next step was a decoupled frontend model. The original ChampSim fetch path mixed branch prediction, instruction-cache requests, DIB lookup, and downstream handoff. The new model made the following queues and stages visible:

```text
BPU -> FTQ/Jcache stream -> IFU -> IFETCH_BUFFER -> DIB/decode -> dispatch -> ROB
```

The frontend received a static code map to know instruction lengths and branch classes. It added tagged BTBs, an indirect target table, a speculative RAS, checkpointed history, a configurable prediction/BTB latency, FTQ capacity, fetch block count, and per-stage counters. The model first used a normal ChampSim backend, then added a relaxed `pure_fe` profile so frontend experiments could be separated from large backend resource effects.

A key debugging step was increasing `fetch-blocks` from 2 to 16. With two blocks per cycle, cppcheck and one llvm point were dominated by an artificial block admission limit. Re-running at 16 blocks per cycle showed which remaining losses were real target recovery or I-cache/handoff effects.

## 4. Establish the direction-oracle baseline

The trace format contains only the committed instruction stream. A timing model that needs the correct path for validation must decide how to use that information. The current decoupled mode passes the input queue as a direction oracle and forces `perfect_direction=true`, so conditional direction errors do not obscure target and frontend supply experiments. The ordinary BTB, indirect predictor, and RAS remain active. This creates a controlled baseline: direction is perfect, target discovery is not.

The frontend compares every predicted descriptor with the committed stream. It records target errors, undiscovered branch errors, BTB misses, recovery latency, flushed younger predictions, queue occupancy, I-cache waits, and downstream backpressure. It does not execute arbitrary wrong-path records because those records are absent from the finite trace.

## 5. Add retirement-trained top-1 Jcache

The Jcache implementation follows the stable-path idea rather than caching every sequential fetch window. At retirement it starts candidates only at actual frontend block starts. It stores up to 16 instructions and 5 taken branches. It crosses direct control flow and conditionals that have already met the stability threshold. Indirects, returns, unstable conditionals, REP instructions, and limits terminate a candidate. A candidate must contain an internal taken edge to be useful as a trace path.

A training table requires two matching committed candidates before insertion. The finite design has 2048 entries and four ways with usefulness/LRU replacement. The upper-bound runs use `--jcache-unbounded` to remove capacity pressure while retaining the training and validation rules.

A hit enters an independent ordered Jcache stream. It does not allocate a normal FTQ entry and does not issue the ordinary I-cache request. It still uses the shared IFU width and downstream handoff. Internal path instructions are supplied from the cache; the terminal branch remains under the ordinary target machinery. Validation compares PCs, internal outcomes, targets, and the next-PC relationship so an incorrect cached path can be rejected and recovered.

## 6. Add ideal 2-path selection

The main research question then became whether a single start PC needs two stable paths. The ideal model keeps an unbounded set of observed candidates per start PC, groups candidates by internal path identity, waits for the same training threshold, ranks by frequency, and retains the top two. It validates candidates against the committed stream at lookup and records primary versus alternate hits.

This was deliberately implemented as an upper bound. It measures the benefit of a second correct path without pretending that two complete speculative backend contexts are free. The model does not yet charge a second ROB, LSQ, rename map, path selector, or selector latency. The full hardware study is a later stage.

## 7. Explain the first complete comparison

The 16-block/cycle relaxed-profile experiment was run on three representative points with baseline, top-1, and ideal 2-path policies. The results showed three different regimes:

- `llvm cmd01` is target/recovery limited. Top-1 raises IPC from 7.03 to 9.08 and ideal 2-path to 9.24, but indirect target misses and recovery remain large.
- `llvm cmd00` is close to the 16-wide ceiling. Top-1 and 2-path raise IPC from 14.33 to 15.52 and 15.57; the second path adds a small extra gain.
- `cppcheck` is already near backend/retirement capacity. Jcache raises IPC from 15.05 to 15.78, while 2-path adds essentially no extra IPC.

These results established that Jcache effectiveness is workload dependent. A path mechanism helps only when the frontend is actually waiting for path supply and when the start PC has repeated alternate paths. Removing the block-count artifact was necessary before drawing that conclusion.

## 8. Package the work for reuse

The simulator, configs, scripts, tests, model notes, scopes, reference receipts, and trace metadata were exported to `MrAI-Arch/champsim-frontend`. The shared trace payloads remain on the cluster. The current GitHub repository contains a 574-point path catalog and the migration notes for `/scratch/workloads/frontend_trace`, while preserving historical result receipts and model sources.

The repository is now ready for a new frontend study. The recommended workflow is to create a new experiment directory, preserve the frozen trace scope, choose one changed frontend resource, run synthetic and bounded real-trace validation, then expand to the 60-point or 422-point scope with one core per task on Slurm.

## 9. Planned next stage

The next work should address the assumptions that currently define the upper bound:

1. replace the direction oracle with a physical predictor and report direction MPKI separately;
2. sweep BTB and indirect target capacity while keeping the target validation path unchanged;
3. model finite Jcache training, set conflicts, selector latency, and terminal target behavior;
4. add a resource-constrained 2-path design with explicit path queues and recovery;
5. compare standard and relaxed backend profiles so frontend gains are not confused with backend headroom;
6. aggregate all points through weighted cycles, preserving omitted mass and per-point provenance.

Every extension should retain the same baseline/top-1/top-2 naming and the same JSON provenance fields. This makes each new result comparable to the reference table rather than to an undocumented local configuration.

# Frontend Research Technical Route

This document records the complete research route implemented in this repository. It separates the historical development process from the current timing model so later frontend work can reuse the trace preparation, simulator, and measurements without mixing upper bounds with hardware claims.

## Research question and controls

The target is a 16-wide processor whose backend resources can be widened enough to expose frontend supply limits. The central question is how much instruction supply is lost at the branch boundary, target discovery, instruction-cache path, fetch-target queue, and frontend-to-backend handoff. The experiments keep the trace, warmup, ROI, static code map, cache hierarchy, and branch target structures fixed while changing one frontend mechanism at a time.

There are three distinct notions that must stay separate:

- **2-taken**: issue up to two ordinary fetch blocks in one cycle.
- **Top-1 Jcache**: store one stable path for a start PC and supply its instructions as one frontend stream.
- **2-path Jcache**: store two alternative stable paths for the same start PC and select the path whose internal PCs and outcomes match the current execution.

A path-coverage number is not IPC. The offline tools measure correct instructions or prefixes per common anchor; the simulator measures stage timing, recovery, queues, and retired instructions per cycle.

## Stage 0: offline supply and path profiling

The first stage fixes the SPEC CPU2026 delivery and establishes an instruction-only upper bound before introducing backend timing. The frozen data set contains 422 runtime-matched SimPoints from 8 programs and 37 commands. Each point supplies a 64-byte ChampSim trace, disassembly with instruction bytes and sizes, a point-specific `registers.tsv`, `simulation_parameters.json`, an original SimPoint weight, and validation receipts. The current shared root is `/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422`; the unified 574-point index is `/scratch/workloads/frontend_trace/catalog/trace_paths.tsv`.

`tools/tc_offline.cpp` replays a trace with C++17. It maintains a bounded stability table for conditional branches, cuts an ordinary block at the first taken branch, a 64-byte boundary, the fetch width, or the interval end, and compares:

1. **1-taken**: one ordinary block per delivery cycle;
2. **2-taken**: two ordinary blocks per delivery cycle under the same width;
3. **ideal trace cache**: an eligible stable path is delivered in one ideal cycle, otherwise the ordinary block is used.

The default research parameters are width 16, a 64-byte window, at most 5 taken branches, 4096 stability entries, a 4-bit saturating counter, threshold 15, `P=2` matching observations, and `Delta=0` delivery gain threshold. Warmup updates stability state but does not contribute to measured supply. Program aggregation uses original instruction mass and weighted cycles; it never averages point-level ratios or silently redistributes omitted mass.

`tools/path_profile.cpp` extends this analysis to common-anchor top-1/top-2 paths. A path contains at most 16 dynamic instruction PCs and 5 taken branches. Internal taken outcomes and PCs identify a path; the outgoing edge of the final instruction is excluded from path identity. Oracle ranking uses all measured occurrences. Online ranking uses only completed past windows and requires two observations. It reports whole-path coverage, longest correct prefix, equal-16-slot storage prefix, stable opportunity length, path stop reasons, and multi-path start-PC density. These are coverage and opportunity metrics, not timing-model throughput.

The offline stage answers whether stable paths exist and whether a second path covers execution that a single path misses. It does not claim that a hardware selector knows the committed trace in advance.

## Stage 1: decoupled frontend baseline

The simulator adds an independent frontend model to ChampSim. The relevant state is in `simulator/inc/frontend.h` and `simulator/src/frontend.cc`; integration and timing are in `simulator/src/ooo_cpu.cc`.

```text
prediction_pc
     |
     +-- direction state / trace direction oracle
     +-- L0/L1 tagged BTB
     +-- indirect target table
     +-- speculative RAS
     +-- Jcache tag lookup
     |
     +-- ordinary prediction -> FTQ
     +-- Jcache hit         -> ordered Jcache stream
                                   |
                         IFU supply, shared width
                                   |
                IFETCH_BUFFER -> DIB/decode -> dispatch -> ROB
```

The simulator loads a static `pc, size, branch_type, repeat` map. Static instruction bytes provide instruction lengths and branch classes; dynamic direction and target fields are never used to construct a normal hardware prediction descriptor except through the explicitly documented oracle-validation mode.

### Prediction and block construction

At the start of frontend prediction, the model checks the current PC, BTB state, and Jcache state. A normal block is built until a predicted taken edge, a 64-byte line boundary, a REP instruction, or fetch width. A block receives a sequence number, a speculative history/RAS checkpoint, and a `ready_cycle` equal to the current cycle plus prediction latency. If the first matching BTB result is an L1 hit, the configured BTB latency is applied; an L0 hit is available sooner.

The model uses tagged set-associative L0 and L1 BTBs with LRU stamps. The default logical structures are 256 L0 entries with 4 ways and 8192 L1 entries with 8 ways; the full-run scripts use 4096 and 65536 entries with one-cycle prediction/BTB latency to isolate other limits. The indirect table matches PC plus the low 16 history bits and has a PC-only fallback. The RAS stores speculative call fallthrough PCs and is checkpointed/restored with the frontend context.

When `--decoupled` is enabled, `main.cc` currently forces `perfect_direction=true`. The model passes the trace queue as a direction oracle to preserve a legal committed stream while leaving BTB, indirect target, RAS, target-error, and branch-discovery accounting active. Thus the main experiments are **perfect conditional direction with modeled targets**, not complete perfect branch prediction.

### FTQ, IFU, and downstream handoff

Ordinary blocks enter the FTQ. The IFU consumes at most `FETCH_WIDTH` instructions and `blocks_per_cycle` entries per cycle. The Jcache stream and FTQ are merged by sequence number, so a cache hit cannot overtake an older ordinary prediction. A Jcache hit does not allocate a normal FTQ slot and does not issue an ordinary L1I fetch. It still enters `IFETCH_BUFFER` and shares the same instruction-width budget and program order.

In decoupled mode, Jcache and DIB-hit instructions are marked decoded at supply. Ordinary instructions continue through the upstream fetch/cache path. `promote_to_decode()` admits decoded and undecoded instructions into separate DIB-hit/decode buffers while enforcing fetch width and the block limit. `decode_instruction()` merges those queues in program order and sends them to dispatch. The ordinary DIB lookup is bypassed for the decoupled path; Jcache supply is treated as a decoded frontend source, not as backend injection.

The simulator operates one core cycle in the following order: retire; complete in-flight execution; execute; schedule/rename; complete ordinary memory operations or ideal-backend operations; dispatch; decode; promote; issue ordinary instruction-cache requests; check DIB; update frontend counters and overrides; supply FTQ/Jcache instructions; classify the cycle; predict new blocks. This ordering matters when interpreting queue occupancy and latency counters.

### FDIP and instruction cache

FDIP is enabled by default. For every ordinary predicted block, the frontend calls `L1I.prefetch_line(start)`. The L1I module itself is `no`, so there is no additional L1I module prefetcher. FDIP requests still enter the actual instruction-cache/TLB hierarchy and can experience queueing, bandwidth, latency, and miss effects. `--perfect-icache` marks ordinary instructions fetched, completed, and decoded immediately for validation only; it is not enabled in the primary nine-ROI reference runs.

### Error and recovery model

The IFU compares each supplied descriptor with the front instruction from the committed trace queue. A target error, an undiscovered branch, or a direction error marks the instruction as mispredicted and blocks further frontend supply. Direct jump/call errors are resolved at decode; indirect and return target errors normally resolve at execute. Recovery clears younger FTQ/Jcache entries, restores the instruction's saved speculative history and RAS, advances the context with the actual branch, and restarts from the actual target or fallthrough. No fixed extra wrong-path execution penalty is added, and the model does not inject unknown wrong-path trace records into the backend.

## Stage 2: retirement-trained top-1 Jcache

Jcache training begins only at an actual `frontend_block_start`, after the instruction has been supplied on the correct committed path. At retirement, the model appends a descriptor containing PC, branch class, taken outcome, target, and fallthrough. A candidate may cross a direct jump/call or a conditional branch whose stability table already meets the threshold. Indirect branches, returns, other control-flow classes, unstable conditionals, REP instructions, the maximum instruction limit, and the maximum taken limit terminate the candidate.

A candidate is eligible only when it contains at least two instructions and at least one internal taken edge. The final instruction is retained, but its outgoing edge is terminal and is not treated as an internal stitched edge. A training entry must match the same start and internal path twice by default. For finite Jcache, entries are indexed by start PC, stored in 2048 entries with 4-way sets by default, and replaced by low usefulness then old LRU stamp. For `--jcache-unbounded`, capacity and replacement are removed, but training and path validation remain active.

On a lookup, a stored path is accepted only if the committed lookahead has the same PCs, internal branch outcomes, internal taken targets, and terminal validation conditions. A cache hit creates an entry in the ordered Jcache stream. Internal descriptors use the stored path and update speculative history without training the normal conditional direction counter; the terminal branch is still supplied by ordinary BTB/indirect/RAS machinery. This preserves the distinction between path supply and terminal target prediction.

A Jcache internal target error invalidates the entry and resets its stability state. A terminal target error is recorded as a Jcache target miss, but the cache does not replace the terminal target predictor. `jcache_path_mismatches`, `jcache_pc_mismatches`, `jcache_direction_mismatches`, `jcache_next_mismatches`, and `jcache_terminal_validation_misses` describe candidate validation failures; they are not all ordinary branch-direction mispredictions.

## Stage 3: ideal 2-path Jcache

`--two-path` requires `--jcache-unbounded`. The retirement trainer keeps every observed candidate for a start PC in an unbounded training dictionary, merges candidates with the same internal path, requires the training threshold, ranks by occurrence count and recency, and retains the two highest-ranked paths. Terminal direction/target is excluded from path identity because the terminal edge remains under the ordinary predictor.

At lookup, candidates are checked in rank order against the committed PC stream, branch classes, internal directions, and internal taken targets. The first complete match becomes a Jcache stream entry. `two_path_primary_hits` counts rank zero; `two_path_alternate_hits` counts rank one. `two_path_instructions` counts selected descriptors at prediction time and can include lookahead that is later flushed, while `jcache_instructions` counts descriptors admitted from cached entries.

This is an ideal path-availability upper bound. It does not model two simultaneously executing speculative paths, two rename maps, two ROB/LSQ contexts, selector energy/area, selector latency, or extra shared bandwidth. It is useful for measuring how much of the top-1 loss is caused by having only one stored path.

## Stage 4: frontend diagnosis and configuration variants

The repository uses two core profiles:

| Profile | Purpose | Key values |
|---|---|---|
| `champsim_config.json` / `frontend_w16` | standard 16-wide timing model | ROB 1024, RF 616, IFETCH 128, decode/dispatch 96, L1I 32 KiB/4 cycles, execute 32, retire 24 |
| `config/frontend/w16_pure_fe.json` / `frontend_w16_pure_fe` | frontend upper-bound diagnosis | ROB 16384, RF 32760, queues 4096, execute/retire 128, zero decode/dispatch/schedule latency, L1I 1 MiB/1 cycle |

The full reference runs use the relaxed diagnostic profile, `--fetch-blocks 16`, FTQ 64, prediction and BTB latency 1, L0/L1 BTB 4096/65536, indirect table 65536 entries with 16 ways, RAS 64, 100M warmup, and 99.9M ROI. `--ideal-backend` completes ready data operations without the cache/DRAM data path while retaining register dependencies, scheduling, dispatch ordering, and retirement ordering.

The important command combinations are:

```bash
# ordinary decoupled baseline
frontend_w16_pure_fe --decoupled --code-map code.tsv --fetch-blocks 16 TRACE

# unbounded top-1 Jcache
frontend_w16_pure_fe --decoupled --code-map code.tsv --jcache-unbounded \
  --fetch-blocks 16 TRACE

# ideal two-path upper bound
frontend_w16_pure_fe --decoupled --code-map code.tsv --jcache-unbounded --two-path \
  --fetch-blocks 16 TRACE
```

The Python runners record the exact command, manifest hash, trace hash, register-map hash, code-map hash, binary hash, warmup, ROI, host, and Slurm job ID.

## Statistics and cycle classification

The emitted JSON distinguishes `fetched_instructions`, `decoded_instructions`, `dispatched_instructions`, `renamed_instructions`, and retired `instructions`. `avg_supplied_instructions_per_cycle` is `fetched_instructions / frontend cycles`, measuring admission into `IFETCH_BUFFER`; it is not retired IPC. Basic-block average length is predicted descriptor count divided by predicted entries and includes line/width splits, Jcache spans, and refetched descriptors.

The simulator gives each cycle one priority-class label:

1. `bad_speculation` when recovery is active and rename is below dispatch width;
2. `backend_bound` when downstream queues or the dispatch head apply backpressure;
3. prediction wait;
4. incomplete ordinary I-cache head;
5. FTQ full;
6. frontend handoff buffer full;
7. block-limit inference;
8. ROB/LSQ/scheduler/dispatch backend pressure;
9. retiring or idle.

These five primary classes close to total cycles for a run, but detailed queue and cause counters intentionally overlap. `frontend_icache_stall_cycles` means the IFETCH head is incomplete; it is not a pure cache-miss counter. `frontend_block_limit_stall_cycles` is an inferred queued-source condition. FTQ-full, buffer-full, queue-backpressure, recovery, and target counters must therefore be read together.

## Reference results and conclusions

The completed 16-block/cycle relaxed-profile experiment contains three points and three policies:

| Point | Baseline IPC | Top-1 Jcache | Ideal 2-path | 2-path alternate hits |
|---|---:|---:|---:|---:|
| `723.llvm_r.cmd00/cluster08.i005909` | 14.3295 | 15.5208 | **15.5656** | 385,147 |
| `723.llvm_r.cmd01/cluster03.i000263` | 7.0314 | 9.0843 | **9.2359** | 781,992 |
| `727.cppcheck_r.cmd02/cluster05.i004528` | 15.0535 | 15.7825 | 15.7824 | 15,501 |

`llvm cmd01` is the strongest frontend-bound example: baseline has about 4.81M frontend-bound cycles, 3.15M bad-speculation cycles, and 126K target misses, almost all associated with indirect/target discovery. Jcache reduces the frontend loss but does not remove target recovery. `llvm cmd00` is near the 16-wide limit and benefits mainly from lower I-cache/recovery exposure. `cppcheck` is already backend/retire limited, so top-2 has no measurable extra IPC gain.

The 2-path result is therefore evidence that a second stable path can help when the start PC has multiple repeated internal paths. It is not evidence that all programs benefit equally, and it is not a finite hardware design result until storage, selection, and dual-path resources are modeled.

## Validation and next extensions

Run the root offline tests, the simulator Python tests, the full C++ suite, synthetic frontend validation, and a bounded real trace before changing the model. The current snapshot passed 33 workspace tests, 228 ChampSim Python tests with one skip, 632 C++ cases with 11,432 assertions, 11 synthetic timing cases, and bounded baseline/top-1/top-2 real-trace checks.

The next technically meaningful extensions are a physical direction predictor instead of the trace oracle, realistic BTB/indirect/RAS capacity sweeps, finite Jcache insertion and replacement under timing, measured instruction-cache prefetch behavior, and a resource-constrained 2-path implementation. Each extension should preserve the same trace scope and report baseline, top-1, and top-2 with the changed resource explicitly named.

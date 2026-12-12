# Decoupled frontend, Jcache and ideal two-path model

This snapshot preserves the implemented model at export time. The source starts
from ChampSim `5f0be14a12f81baec35583dd4721afa654e93981`; see `UPSTREAM.json`.
Build/run examples are in the repository-root README. The complete model is in
`../docs/technical_route.md`; the chronological implementation record is in
`../docs/implementation_history.md`. No timing-model source was changed for this
export. Historical result commands are under `../experiments/reference_w16/`.

## Configuration profiles

`champsim_config.json` builds `bin/frontend_w16`: 16-wide fetch/decode/dispatch,
32 execution slots, 24 retirement slots, ROB 1024, register file 616,
L1I 64 sets × 8 ways × 64 B = 32 KiB, latency 4 cycles.

`config/frontend/w16_pure_fe.json` builds `bin/frontend_w16_pure_fe`: the same
16-wide front end, ROB 16384, register file 32760, 4096-entry handoff buffers,
128 execution/retirement slots, and zero decode/dispatch/schedule latencies.
L1I is deliberately relaxed to 1 MiB, 1 cycle, 128 tag checks per cycle.
This is an upper-bound diagnostic profile. Other JSON files preserve earlier
sensitivity configurations; file names do not replace inspecting their values.

Frontend runtime parameters are independent of these JSON profiles. Defaults
are 1 block/cycle, FTQ 24, prediction/BTB latency 3, L0 BTB 256 entries,
L1 BTB 8192, indirect table 4096 entries/4 ways, and RAS depth 32. The recent
runner passes 16 blocks/cycle, FTQ 64, prediction/BTB latency 1, L0 4096,
L1 65536, indirect 65536 entries/16 ways, and RAS 64 explicitly.

## Direction, targets and trace lookahead

Current `src/main.cc` forces `perfect_direction = true` whenever `--decoupled`
is enabled. The JSON `branch_predictor: perfect` module is a marker; its normal
module prediction returns taken and is not itself a direction oracle outside
the decoupled path. Merely selecting another JSON predictor does not disable
the decoupled oracle. A new predictor study must change this wiring explicitly.

`frontend::model::predict` receives dynamic lookahead in this mode. It follows
the committed PCs to preserve trace alignment and overrides conditional/other
branch directions. It still stores the BTB/indirect/RAS predicted target in
each descriptor. The IFU compares that prediction with the actual branch and
stalls on target or branch-discovery errors. This is a committed-path stall
model; it does not execute wrong-path instructions.

BTBs are tagged, set-associative LRU structures (L0 4 ways, L1 8 ways).
Indirect prediction matches PC and the low 16 history bits, with a PC-only
fallback. The `indirect-targets` option is preserved but does not currently
control a separate top-N candidate structure. RAS checkpoints are restored
on redirects. `ras_hits` counts stack availability, not verified return-target
accuracy; use `target_misses_by_type` for target errors.

## Supply, FDIP and recovery

Prediction probes BTB and Jcache at the current PC. Ordinary blocks end at a
taken branch, a 64-byte line boundary, REP instruction, or fetch width, and
enter FTQ. Jcache hits enter a separate ordered stream without allocating FTQ
entries or issuing I-cache requests. Both streams merge by sequence number
into `IFETCH_BUFFER` and share the instruction-width budget and downstream
program order. Cached instructions also bypass decode.

FDIP is enabled by default and sends each ordinary predicted block's start
address through `L1I.prefetch_line`. The L1I module is `no`, so it generates no
additional module-driven prefetches. FDIP requests still pay real cache/TLB
queueing, bandwidth, latency and misses; this is not perfect prefetch.
`--perfect-icache` explicitly bypasses fetch and decode for validation and was
absent from the nine reference runs. The ordinary upstream DIB lookup is
disabled in decoupled mode; Jcache uses the decoded-instruction handoff.

The IFU stops at the first mismatch. Direct jump/call target errors redirect
at decode; indirect and return errors resolve at execution. Younger queued
predictions are discarded and history/RAS restored. The model retains older
backend work and does not add an independent fixed recovery penalty.
`--ideal-backend` completes ready data loads/stores without the cache/DRAM
path; dependencies, execution scheduling and retirement order remain modeled.

## Jcache and two-path

Finite Jcache defaults to 2048 entries, 4 ways, at most 16 instructions and
5 taken branches per candidate. Retirement trains stable-path candidates from
actual frontend block starts. Bias counters and repeated matching candidates
gate insertion. REP, unstable conditions, indirects and returns terminate a
candidate; a path needs an internal taken edge. Terminal outgoing targets are
predicted by the ordinary target machinery.

`--jcache-unbounded` removes capacity/replacement pressure for the top-1 model.
`--two-path --jcache-unbounded` additionally keeps two frequently observed
complete candidates per start PC and uses committed-trace lookahead to select
an internally matching candidate. The terminal edge still uses the ordinary
predictor. This is an ideal top-2 path-availability/selection upper bound. It
does not charge simultaneous dual-path execution, a second rename map/ROB/LSQ,
selector latency, or finite storage for both paths. It can fall back to the
single-path cache when the two-candidate lookup fails.

## Statistics and interpretation

`avg_supplied_instructions_per_cycle = fetched_instructions / cycles` counts
admissions from FTQ/Jcache into `IFETCH_BUFFER`, before an ordinary I-cache
request completes. `renamed_instructions / cycles` measures downstream supply;
retired instructions divided by cycles is IPC. Report the stage explicitly.

`basic_block_avg_length` is predicted descriptor count divided by prediction
entries. It includes Jcache spans, line/width splits and refetched descriptors;
it is not a policy-independent retired basic-block length. Jcache direction
mismatches describe cached-candidate rejection, even with oracle directions;
they are not direction-predictor mispredictions.

The five cycle classes close to total cycles, but are priority-based whole-cycle
heuristics, not a Top-Down slot decomposition. In particular,
`frontend_icache_stall_cycles` detects an incomplete IFETCH head, not exclusively
a cache miss, and `frontend_block_limit_stall_cycles` infers a queued-source
condition rather than counting exhausted block-budget events directly.
FTQ-full and other detailed counters overlap; a full queue alone does not prove
a frontend bottleneck. `two_path_instructions` counts selected descriptors at
prediction and can include discarded lookahead; use `jcache_instructions` for
admitted cached instructions.

## Validation

Run root `make test` and `make smoke`, simulator `make pytest`, and the C++ suite
documented in the root README. `test/cpp/src/180-decoupled-frontend.cc` covers
prediction, target retention, cache capacity, history/RAS recovery, cached
truncation, late overrides and two retained paths. The end-to-end validator
`scripts/validate_simulator.py` exercises synthetic timing, BTB pressure, REP
and stable reversals; use the standard `frontend_w16` profile for its numerical
expectations. `experiments/validation/` records checks run for this snapshot.

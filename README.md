# datalib

Datalib provides standalone serial XML and binary I/O, the version-4
correlation graph map and its codecs, the version-0 correlator container,
and FILEDB storage adapters. The graph API is in
`<datalib/graph/corr_graph.h>`. Format 4 uses connected graphs directly
and omits the per-graph stitching records. Regenerate older graph files
with the matching Redstar graph generator.

The serial build needs libxml2, a C++20 compiler, and OpenMP. The array
headers are installed under `<datalib/model/xml_array*.h>` and retain the
existing `XMLArray` public types; no xpath_reader installation is needed.
Its XML parser and writer are compiled into datalib under a separate namespace. FILEDB is a pinned submodule in `other_libs/filedb` and is built by default.
Use `git submodule update --init --recursive` before bootstrapping.
An external FILEDB installation remains supported. The FILEDB component also provides the typed tensor storage
keys and adapters used by Redstar and Chroma. The header-only evaluator
uses the consumer's SuperbBLAS build and its MPI configuration.
The core library builds independently of ADAT, QDP and MPI.

Implementation sources live in `lib/`, public headers in `include/datalib/`,
and command-line tools in `main/`.

Run `autoreconf -fi` and configure from a separate build directory:

```sh
/path/to/datalib/configure --prefix=/path/to/install \
  --with-libxml2=/path/to/libxml2 \
  --enable-openmp
make
make check
make install
```

Set `OPENMP_CXXFLAGS` and `OPENMP_LIBS` for the selected toolchain.
Use `--with-filedb=PREFIX` for an external installation, or `--without-filedb`
for the independent core and graph tools. `datalib-config --storage-cxxflags`,
`--storage-ldflags` and `--storage-libs` export the selected provider.
`view_corr_graph` and `dump_corr_graph` are installed by datalib. FILEDB builds
also install `dbutil` and the [standalone database tools](docs/database-tools.md)
extracted from ADAT; `--with-superbblas=PREFIX` enables their serial tensor
backends. Link that tool with the selected SuperbBLAS BLAS/runtime dependencies
through `LDFLAGS` and `LIBS`, using the same compiler and OpenMP runtime.
The core library does not link a SuperbBLAS runtime or a QDP adapter.

Frozen fixtures check primitive codecs, format-4 binary and XML graph
serialization, correlator storage and FILEDB records. Format-3 fixtures
are used to test rejection. The provenance JSON files record the sources
and historical fixture generation.

## Pfaffian maps

Use `view_corr_pfaffian corr_pfaffian_map.bin` for a summary and an example
term. Supply an optional case-sensitive field word as the second argument
to inspect a particular pairing. Uppercase letters indicate barred fields.

The public API in `<datalib/graph/corr_pfaffian.h>` provides
`Hadron::CorrPfaffianMap_t`, binary `read` and `write`, and
`Hadron::readCorrPfaffianMap(path)` for a complete file. The reader checks
the header, keys, vertex bindings, weights and original-flavor masks. It
reconstructs the quark counts for temporal boundary crossings. The complete
file reader also checks for trailing bytes.

The stream starts with `redstar_corr_pfaffian`, a format version, the
correlator length, boundary sign, lattice size, decay direction, ensemble,
two u/d conversion flags and correlator count. In versions 1 and 2 each SUNClass key precedes
a count and that many ordered field words with complex weights and pairing
plans. Rows and columns index the word from zero. Each allowed column
indexes the column list from zero. Tensor slots and NPoint positions
start at one.

Version 2 adds a final table keyed by the unique vertices, with the same
single-hadron coefficients as the version-4 graph format. This allows a
consumer without Redstar's operator factory to form the elementals. The
reader accepts version 1 for compatibility, leaving that table empty.
Propagators, numerical elementals and gauge fields are supplied at evaluation
time. The FILEDB build installs `<datalib/superb/pfaffian_sum.h>` for
consumers using their own SUPERBBLAS build. Prepare one `Hadron::PfaffianSum`
per correlator for all its time slices. Pure meson sums use products of
directed traces with up to eight occurrences. Baryon pairs with at most
four mesons use `pfaffian_dense.h`. A caller-owned `PfaffianBaryonCache`
shares bare transformed sinks across sources. Its inputs must stay alive
and unchanged at stable addresses until the cache is destroyed.

### Shared baryon contractions

Include [pfaffian_baryon_batch.h](include/datalib/superb/pfaffian_baryon_batch.h)
and prepare `Hadron::PfaffianBaryonBatch batch(map.corrs, map.header)`.
Use one common time window and call `batch.evaluate(times, data)` for each
two-point sample. The result follows the input key order. The caller
applies boundary conditions. Each smeared term may contain one baryon
per endpoint and up to four mesons total, or two or three baryons per
endpoint without mesons. All three cases include quark exchange.

For the ordered one- and two-baryon cases, the optional workspace
limits dense temporary arrays. For example,

```cpp
using Batch = Hadron::PfaffianBaryonBatch;
Batch::Workspace limit{std::size_t{2048} << 20, 64};
Batch::Counts report;
auto values = batch.evaluate(times, data, &report, Batch::Complete::exact, nullptr, &limit);
```

The first two fields specify bytes and maximum contracted-mode panel width.
The evaluator bounds the path, join and exchange arrays together with
the three transform and packing panels. It rejects infeasible limits.
`report.workspaceBytes` is the planned payload bound and `report.tileWidth`
is the actual width. Input storage, scalar outputs, schedule metadata,
BLAS and allocator overhead are separate. A sparse provider can also
return `factoredBaryon(vertex,time)` with a stable row-major cube pointer
`tensor` and a map `weights` from spin triples to complex coefficients.
This shares the spatial tensor while preserving the full spin sum.
Creation conventions must already be applied by the provider.

Set `limit.streamPaths = true` to close meson loops during a depth-first
traversal of shared path suffixes. Keep a packed dense mode block for
each demanded terminal spin pair. A shared exchange closure can require
the entire spin matrix. The temporary bound takes the maximum of path
formation and the subsequent panel reductions. The counts `pathBlocks`
and `pathDepth` report the retained blocks and scratch depth.

For factored, alternating D0 cubes set `limit.shareD0 = true` together
with `streamPaths`. A common tensor pointer identifies spatial data shared
across spin and helicity components. The evaluator checks the two adjacent
mode swaps against a relative threshold of 10⁻¹² and reports the maximum
defect as `report.d0Defect`. This tolerance applies to the cube entries.
Compare the assembled results against ordered evaluation to check
cancellation effects. Use separate maps for NN exchange and direct
baryon–meson terms.

For NN, retain one dense mode block per distinct pair of signed spin
lines, reassemble the weighted open spin matrices and close exchanges
in their original order. Direct terms can choose any closure. Group by
the two cubes and cover the remaining triples greedily, preferring the
most frequently requested pair. Both approaches preserve every flavor
assignment and weight. This option is off by default.

For legacy SDBs the bundled FILEDB build provides
[RecordStream](include/datalib/storage/record_stream.h). Construct it with
a filename and serialized key, test `found()`, decode through the binary
reader and call `finish()` before using the data. This checks both the
whole FILEDB value and any DataLib checksum trailer. Each reader opens
a private read-only handle with an 8 MiB page cache. External FILEDB builds
reject this request because their public API returns the entire value.
`StorageProp4::get_streamed` decodes spin records into a single Prop4
tensor without filling the normal caches. The original acquisition path
remains the default.

For one or two baryons pass `true` as the third constructor argument
to antisymmetrize identical-flavor tensor slots. Three baryons always
use this projection. Every spin and mode index is permuted together.
For r identical parallel lines the stabilizer contributes a factor 1/r!.
A repeated identical baryon vanishes before numerical work. The
[triangle kernel](include/datalib/superb/pfaffian_baryon_triangle.h)
evaluates all nine lines of a complete three-by-three graph with bounded
panels. These steps require no symmetry of the supplied tensor entries.

For the rest D0 tritium diagonal only, passing
`Hadron::PfaffianBaryonBatch::Complete::alternatingD0` as the fourth
argument of `evaluate` enables an approximation. It projects the complete
networks onto alternating mode tensors, checks a relative residual below
10⁻¹¹ and reuses [four-line products](include/datalib/superb/pfaffian_baryon_square.h)
across spin words. The square evaluator uses 8 × 16 tiles of the free
mode indices, accumulating each tile into the closing tensor. The
threshold is a check on tensor entries. It gives
no error bound for a cancellation-dominated correlation function.
The default `Complete::exact` keeps the original entries.

The provider supplies `dimension()`, `elemental(vertex,time)` and
`propagator(flavor,tq,tbar)` as for the dense evaluator. For sparse spin
storage it may supply `baryonBlocks(vertex,time)` returning a map from
zero-based spin triples to dense row-major mode tensors, with four spins
and mode varying fastest within each combined index. Return stable
references to all tensors and maps until evaluation finishes. No tensor
addresses are retained between samples. Use `batch.statistics()` for
the compiled plan and pass a `Counts*` as the third argument to
`evaluate` to count products and live exchange matrices for one sample.

### Version 3 endpoint maps

With `CorrPfaffianEndpointVersion` (3), the header is followed by a
dictionary of endpoint records. Each stores a one-based point number,
the complete SUNClass NPoint, and a sequence of ordered local words and
complex weights. Then comes one vector of zero-based endpoint references
per requested correlator and the version 2 coefficient table. A reader
reconstructs the key and boundary counts directly from those references.
It validates field slots, charges and dictionary usage before any join.

Use `corr.termCount()` for the logical term count and
`Hadron::forEachPfaffianTerm(corr, visitor)` with every map version.
Version 3 leaves `corr.terms` empty. The visitor receives a temporary
joined term whose occurrence IDs are distinct across points. Copy it
if it must outlive the call. Original flavors determine the joint mask
and signs. `map.factorCount()` counts physically stored endpoint factors.
`view_corr_pfaffian` combines flavor multiplicities for inspection
without traversing every weighted product. Rebuild consumers against
the matching DataLib headers and library after this API change.

### Experimental shared meson schedule

For a set of pure meson keys with the **same point-to-time binding**, include
[`pfaffian_meson_batch.h`](include/datalib/superb/pfaffian_meson_batch.h) and
construct `Hadron::PfaffianMesonBatch batch(map)`. The caller checks the
time windows. The plan collects coefficients separately per key, then
shares identical directed traces, products and open matrix paths across
keys. It owns its schedule. Call `batch.evaluate(absolute_times, data)`
once per slice, with the same data interface as `PfaffianSum`. Results
follow `map.corrs` order. Apply boundary conditions per key afterwards.

For an unsmeared current J the provider supplies
`generalized(J, flavor, previousTime, insertionTime, nextTime)`. The
planner fuses the two same-flavor lines and J after collecting permutation
signs. A standalone current uses `currentLoop(J, flavor, time)` unless
explicitly zeroed. Construct `batch(map, zeroUnsmeared, averageExtent)`
with the full lattice time extent for one-point averaging, or zero to
disable it. Call `evaluateWindow(times, data)` to obtain one row of
results per sample. Fully one-point products use a common translation
and reuse a table of traces local to this window.

`pathCount()` counts distinct matrix operations in the schedule. The
one-point table and the ordinary paths each execute on their own time
range. The planner compares first-seen order with grouping by shared
length-three or length-two paths. All release slots at last use. `originalPeakMatrices()` and
`peakMatrices()` give the initial and selected slot counts. Multiply the
latter by `sizeof(std::complex<double>) * dimension²` for the required
path payload. The third argument to `evaluate` is a byte budget for these
matrices only, default 64 MiB. Exceeding it throws `std::length_error`
before tensor lookup. Inputs, metadata, scalar tables and library workspace
are additional. Use smaller batches or the per-key evaluator if needed.

### Numerical v3 endpoint factorization

For a common window of pure mesons, construct
`Hadron::PfaffianMesonBatch batch(map, zeroUnsmeared, averageExtent, true)`
and call `batch.evaluateWindow(times, data)`. The last argument enables
[endpoint contractions](include/datalib/superb/pfaffian_meson_endpoints.h).
The planner enumerates partial matches once per distinct endpoint. It
sums fully closed terms as scalars and one-open-pair terms as matrices.
Multi-pair states keep their joint weights. External flavor tests use
the original labels, with a minus sign per completed fermion loop.
Two or three points are supported with one to four mesons per point
and up to eight in total. Any unsmeared current must occupy its own point.

For a single connected insertion between fixed endpoints, the scheduler
contracts the other matrices once and takes a bilinear trace with each
generalized propagator before releasing the fixed result. Use
`endpointStats()` and `currentTraceCount()` for the planning counts.
`peakMatrices() + endpointMatrixBound()` gives a conservative bound on
the dense path and projection buffers charged to the matrix byte budget.
The endpoint mode uses separate scalar tables, as well as the caller's
input tensors and any backend workspaces.

### Cycle recurrence on exposed meson chains

For a v3 meson map, the following selects the recurrence independently
of the original shared and endpoint plans.

```cpp
using Batch = Hadron::PfaffianMesonBatch;
Batch batch(map.corrs, map.header, zeroUnsmeared, averageExtent,
            Batch::Strategy::recurrence);
auto values = batch.evaluateWindow(times, data);
```

The recurrence memoizes oriented cycle covers of the unconnected slots
by subset for each layout. It multiplies by −1 for each cycle closed.
Paths with identical physical operators share a sparse table of joint
original-flavor weights. The wiring fixes the required last signature
once the other endpoints have been labeled. For two chains with the
same spectator, a local two-step path can enter a common matrix sum
when every entry of the table agrees up to one overall sign.

`endpointStats()` reports the subset, cover, path and contribution counts.
In recurrence mode `joins` counts nonzero contributions after flavor
summation. `pairPaths` counts ordered local paths that feed `pairSums`
projected matrices. Matrix scratch includes those projections. The
planner materializes the covers, whose count can grow factorially.
For four charged pions on each side, 35 nonempty subsets produce 576
labeled covers. Two local chains of length two, and a chain of length
two with a singleton and a local loop, retain their joint weights.

Select `Batch::Strategy::antisymmetric` in the same constructor for an
alternative treatment of three or four open pairs at each end of a
two-point function. At maximum order k the source stores k matrix
identifiers, a wiring permutation and joint original-flavor weights.
The sign for bijections σ and τ is (−1)ᵏ sgn(σ) sgn(τ). Lower orders
still use the recurrence, including three open chains left after a
local contraction of a four-meson operator. The batch chooses cuts of
alternating six-cycles using the frequency of both three-step paths.
`endpointStats()` counts distinct source tensors, signed terms, retained
entries, tuple pairs and nonzero products in the five `exterior*` fields.
The third argument of `evaluateWindow` limits matrix workspace in bytes.
The bound covers path buffers and projections. Input caches, planning
storage, scalar results and library allocations also contribute to RSS.

Use `Batch::Strategy::streaming` for unaveraged, smeared v3 two-point
functions with a fixed source at point 2. Provide absolute times. A
new window starts with an empty source cache. The batch rejects a
change of source within the window before accessing any tensors.

```cpp
Batch batch(map.corrs, map.header, false, 0, Batch::Strategy::streaming);
Batch::StreamStats counts;
const auto values = batch.evaluateWindow(window, data, matrixBytes, &counts);
```

The plan shares equal-time matrix products within each endpoint. It
keeps the projected source matrices and local source scalar sums across
the window. Ordered propagators between points are bound afresh at each
sample. Sink projections occupy path slots that are free until the last
use of that projection. The planner compares two traversal orders with
these lifetimes included. Use `peakMatrices() + endpointMatrixBound()`
for the total matrix count. The optional counters give the numbers of
source projections built and reused, sink projections built and local
matrix products used to form the projections at each end.

Providers may implement `void finishMesonSample(int source)` to release
inputs after the final trace of a sample. References returned by the
provider need to remain valid through that trace. Both streaming
strategies invoke the hook. Other plans can retain tensor references
across samples and correlators.

`Batch::Strategy::crossTime` has the same interface and time convention
as `streaming`. It tries a different multiplication order for alternating
two-, four-, six- and eight-cycles. For four-cycles with two adjacent projected
operators, it reuses the ordered product of the two ordinary operators
and extends it into triples on the cheaper side. Plain four-, six-
and eight-cycles share ordered pairs. An eight-cycle closes two paths
of length four, each formed from two pairs. For bare eight-cycles the
planner also tries grouping traces by vertex frequency across lengths
and measures peak storage with the actual slot allocator.
The planner may rebuild a pair later in the same
sample to keep its lifetime short. It accepts a candidate only if it
reduces the matrix product count without increasing the streaming
slot bound. Unsupported trace layouts retain the streaming plan.

`batch.crossTimeStats()` records the original path count and peak slots
plus the count of pairs retained or rebuilt between the two groups.
Compare these with `batch.pathCount()` and `batch.peakMatrices()`.
Path counts are per sample and exclude the equal-time projections.
The optimizer changes neither the signed scalar polynomial nor the
ordering of the output rows.

`Batch::Strategy::exactFour` builds on `crossTime`. For each ordered
pair of ordinary mesons, match projected rows and columns across every
correlator and opposite endpoint. For exact proportionality with factors
±1, ±i or ±1±i, combine the projected line matrices and close only the
representative traces. The coefficient test checks binary64 addition
residuals and disables folding under fast-math. A spectator trace or an
unrecognized relation leaves that contraction available for dense
evaluation. The allocated matrix slots include all combination buffers.
`batch.fourCycleStats()` reports the baseline path count, examined and
reduced blocks, skipped trace closures and scheduled additions.

`Batch::Strategy::exactFourSpin` also handles bare matrices with exactly
one active dense block per spin row and column. It can share a dense
propagator product across a group of bare pairs with a common right
factor. It reuses the projection scratch buffer when available. Without
projections the planner charges one extra slot and checks that it
fits within the original streaming bound. Other spin patterns fall back to the full matrix multiply. Distillation indices
are dense throughout. `StreamStats::spinProducts` counts successful panel
applications across a window, including `spinPairs` for the grouped pairs.
`spinBridges` counts extra dense products to share their right factors.

`Batch::Strategy::backwardSpin` extends `exactFourSpin` to general 4 × 4
spin-block masks. It computes possible support for each matrix value,
then propagates requests backwards from traces and unions all consumer
demands. Fixed-source projections keep all possible blocks across the
window. Sink projections and outgoing lines are specialized per sample.
The [mask kernels](include/datalib/superb/pfaffian_spin_blocks.h)
multiply dense mode blocks. The [reverse pass](include/datalib/superb/pfaffian_spin_demand.h)
tracks logical values independently of temporary slot reuse.

For `StreamStats::backward`, compare `available` with `required` for
the number of output blocks and `possible` with `executed` for the
number of cubic mode-block products. These counts cover the window.
A full matrix product with four spins costs 64 such products. Trace
closures and sums are quadratic and excluded from the cubic count.
All backward counts are zero for the dense fallback when the dimension
is not divisible by four.

## Reorganization validation

[Full regression and build reports](docs/reorg/README.md) record the tested
format-4 stack, retained deferrals, numerical results and source provenance.

The [clean standalone build verification](docs/reorg/STANDALONE-CLEAN-BUILD.md)
records datalib builds with ADAT/QDP access blocked and a fresh ADAT-free
Chroma build with targeted runtime checks.

The [full clean-stack regression](docs/reorg/NATIVE-DOUBLE-CLEAN-REGRESSIONS.md)
records the complete Redstar/Chroma matrix, retained memory-limit failure,
and successful cache-capped rerun under the unchanged process-memory guard.

The [bundled-array regression report](docs/reorg/ARRAYS-OWNED-REGRESSIONS.md)
records the xpath_reader dependency removal, format fixtures, provider
coexistence checks and complete native-double numerical sweep.

Shared metadata and correlator readers are available through
`<datalib/storage/dbtype.h>` and `<datalib/storage/corr_reader.h>`.
Legacy key models/codecs live under `<datalib/legacy/>`; ENSEM adapters stay
in ADAT. Operator filename formatting is in `<datalib/graph/filenames.h>`.

## CORR_SUPERB in Chroma

Configure Chroma with `--with-datalib=PREFIX` and
`--with-superbblas=PREFIX` to enable the CORR_SUPERB measurement. The normal
FILEDB-enabled datalib installation already provides its shared graph, key,
codec, storage and evaluator headers. Chroma uses its own matching QDP/QMP and
SuperbBLAS communication configuration; ADAT is not a dependency. Datalib's
`--with-superbblas` option enables the separate standalone database-tool tensor backends.

[FILEDB ownership and full CORR_SUPERB regression](docs/reorg/FILEDB-TOOLS-REGRESSIONS.md)
records the earlier ownership checkpoint and its retained platform-test limits.

[Direct Chroma storage and full regression](docs/reorg/CHROMA-STORAGE-REGRESSIONS.md)
records the subsequent writer migration, removal of temporary wrappers and
STOCH_HADRON, consistent SuperbBLAS storage profiles, and the lib/ source layout.
Datalib has no QDP or ADAT configure dependency. Chroma retains its own QDP/MPI
coordination and matching SuperbBLAS configuration.

[Database-tool extraction and regression](docs/reorg/DBTOOLS-EXTRACTION-REGRESSIONS.md)
records the moved utilities, preserved formats and full validated stack.

[Fresh MPI parscalar validation](docs/reorg/MPI-PARSCALAR-VALIDATION.md) records
the two-rank builds, numerical checks, XML boundary and retained limitations.

### Conditional sampling of complete three-nucleon networks

The [Lang estimator](include/datalib/superb/pfaffian_baryon_lang.h)
is optional. Pass a pointer to a PfaffianBaryonBatch::Sampling request
after Complete::alternatingD0. It contains the draw count, seed, and
two row-major complex unitary matrices [old,new] for sink and source.
The other 72 networks retain the original stored tensors. The counts
report the complete contribution, exact complement, complex standard
error and selected source modes. One sample fixes a single mode in
the right square panel and the closure. Its two other source indices
and all spin labels are summed exactly. Repeated draws use the same
computed contribution with its multiplicity.

To sample without replacement, set `Sampling::strata` to the number
of rank groups and `Sampling::exactModes` to the number of leading
modes to sum exactly. With `propagated = true` the ranking uses the
transported sink. The draw count includes the exact prefix and at
least two modes per group, up to the mode dimension. For example, at
128 modes use 37 draws, 8 exact modes and 8 groups. Each remaining
group has 15 modes. The group allocation uses its proposal mass.
The estimate uses inverse inclusion weights with a finite population
correction to the variance. `Estimate::groups[0]` is the exact prefix.
Omitting both settings retains sampling with replacement.

For propagated stratification, set `Sampling::pilotModes` to a
dimension k between 3 and N − 1 to estimate the within-group variance.
For each candidate source column, the pilot evaluates the same square
plan on k selected modes at each end. Allocation blends normalized
group variance times population squared with normalized squared
proposal mass. The 128-mode tritium test uses k = 18. The pilot is
additional work and leaves the full draw count unchanged.

Set `Sampling::pilotControl` to reuse the pilot as a control variate.
This requires a nonempty exact prefix. Only exact prefix values fit
the coefficient. The tail uses the known pilot sum plus the expanded
sample of residuals. `Estimate::pilot` holds all pilot values and
`Estimate::control` is the complex coefficient. The standard error
uses the within-group residual variance. Both pilot options default
to off.

For a nested multilevel control, keep the pilot control enabled and
set `Sampling::intermediateModes` and `Sampling::intermediateDraws`.
For example, with 128 modes, 8 exact and 8 strata, use pilot dimension
18, intermediate dimension 32, 88 intermediate draws and 37 full draws.
Each budget includes the exact prefix. The intermediate budget extends
the same allocation sequence. Each full sample is a prefix of its
group's intermediate sample. The intermediate square contraction runs
only for those selected intermediate columns. The reported variance
accounts for overlap of the two samples. The fitted controls use only
the exact prefix. Both new fields default to zero, retaining the
original control.

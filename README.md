The main function might be named lexis_box_merge_compute_aggregate.

lexis.hpp builds on df.hpp (`Column`, `DataFrame`, `Subset`, the `ValueColumn`
and `IndexColumn` concepts). Like df.hpp it does not depend on R; the R
binding (lexisppr) only translates R objects into these types.

df.hpp comes from [dfpp](https://github.com/WetRobot/dfpp), included as the
git submodule `df/`. Clone with `git clone --recurse-submodules`, or run
`git submodule update --init` after a plain clone.

# Lexis

A `Lexis` class comprises
- One or more timescales which are `ValueColumn`s. We assume that these all
  have the same datatype.
- `lex.dur`, a `ValueColumn` containing data the same type as the timescales
- `lex.Cst` and `lex.Xst` are `IndexColumn`s
- `states`: the allowed states, an `IndexColumn` without duplicates. Every
  value of `lex.Cst` and `lex.Xst` must be one of them.
- `transitions`: the allowed transitions, a list of state pairs
  `(from, to)`, e.g. given as two `IndexColumn`s `from` and `to` of equal
  length, one pair per row.
  + Mandatory: at least one transition must be defined.
  + Every pair is unique, `from != to`, and both `from` and `to` are in
    `states`.
  + A record with `lex.Cst != lex.Xst` makes the transition
    `(lex.Cst, lex.Xst)`, which must be in `transitions`. A record with
    `lex.Cst == lex.Xst` makes no transition.
  + The transition id is the row index in `transitions`. Counts of a kind of
    transition (e.g. "healthy -> sick", "sick -> dead") are requested by
    output column, e.g. `n_[0,1]` (see Main function: Aggregating).
- An optional `IndexColumn` for merging with a `MergeTable` (R's
  `merge_df`). Maybe simply named `merge_index_column`. Its values are in
  `[0, n_merge_strata)`, where `n_merge_strata` is the number of strata of
  the `MergeTable`. Absent when there is no `MergeTable` or it has no
  strata.
- An optional `IndexColumn` for aggregating by strata. Maybe simply named
  `aggregation_index_column`. Its values are in `[0, n_aggregation_strata)`,
  where `n_aggregation_strata` is e.g. the number of rows of `aggre_by`.
  Absent means a single stratum (no `aggre_by`).
- `n_merge_strata` and `n_aggregation_strata` are stored with the columns, so
  that the assertion below can check the ranges on its own.

The two strata columns belong to a particular call (a particular `MergeTable`
and `aggre_by`), not to the records themselves. A `Lexis` object is therefore
built per call; the R binding does this anyway.

## Structure

`Lexis` contains a `df::DataFrame` rather than inheriting from it.
Inheriting would expose `add()` (adding columns after the checks done at
construction) and `select()` (returning a plain `DataFrame` without the column
roles), and would let any function taking a `DataFrame&` accept a `Lexis`
without knowing which column is which. Instead `Lexis` holds:

- a private `df::DataFrame` of its columns, exposed read-only via `frame()`
  (e.g. for `frame().view(subset)`);
- the roles: the time scale names, and which columns are `lex.dur`,
  `lex.Cst`, `lex.Xst`, `merge_index_column`, and
  `aggregation_index_column`;
- `states`, `transitions`, `n_merge_strata`, and `n_aggregation_strata`.

The record columns keep the writability they were given. Only `lexis_crop`
writes to the records, and it requires writable time scales, `lex.dur`, and
`lex.Xst`; everything else only reads them. `states` and `transitions` are
stored read-only. The row subset to use (R's `subset`) is passed to the
functions, not stored in `Lexis`.

The constructor does the cheap checks, as `df::DataFrame` does: at least one
time scale, at least one state, at least one transition, unique non-empty
column names, and equal column lengths. It also checks that `lex.Cst`,
`lex.Xst`, `states`, `transitions`, and the strata columns hold integers, and
that `transitions` `from` and `to` have equal length.

We do not use `lex.id` for anything right now.

## Assertion

An optional assertion function, `assert_lexis(lexis, subset)`, which can be
called to check the data passed to construct a `Lexis` object.

The checks on the records are restricted to the rows selected by `subset`
(default: all rows), i.e. the rows the main function will use. A `Lexis` may
therefore keep records which fail these checks (e.g. `lex.dur == 0`) as long
as the subset excludes them: we can both keep them and not make use of them.
Row indices in error messages refer to the whole `Lexis`.

- `subset` selects rows within `[0, n_rows)`;
- the time scales and `lex.dur` all have the same data type and no missing
  (NaN, R's `NA`) or infinite values;
- `lex.dur > 0`. Zero-length records (e.g. death on the day of diagnosis) are
  an error; exclude them via `subset`;
- `states` has no duplicates (`assert_index_column` with `unique`);
- every value of `lex.Cst` and `lex.Xst` is in `states`;
- `transitions` is proper (see above), and every observed transition is in
  `transitions`;
- `merge_index_column`, if present, is in `[0, n_merge_strata)`;
- `aggregation_index_column`, if present, is in
  `[0, n_aggregation_strata)`.

# BoxSet

A `BoxSet` is a set of n-dimensional boxes over named time scales. It is used
in two places:

- boxing: the boxes for which we compute summary statistics (built from
  `box_df` in R).
- merging: the boxes of a `MergeTable` (see below).

## Intervals

- Every interval is right-inclusive: `]lo, hi]`. A box over e.g. `ts_fut`,
  `ts_age`, and `ts_cal` includes the upper limit of each dimension, e.g.
  `ts_fut=]0,1], ts_age=]50,51], ts_cal=]2020,2021]`. There are no
  inclusivity flags.
- A box is unbounded on every time scale which is not one of its dimensions.
  This is how open-ended boxes are expressed, since bounds may not be infinite
  (see the assertion below).

## Forms

`BoxSet` is a class holding one of two forms, decided at run time, in the
same way as `df::Subset`. Hot loops use `BoxSet::visit` to dispatch once to
the concrete form.

- `ListBoxes`: one box per row. Each dimension is given as a time scale name,
  a `lo` Column, and a `hi` Column, e.g.
  `{"ts_fut", lo = 0:4, hi = 1:5}` gives the boxes ]0, 1], ]1, 2], ..., ]4, 5].
  + Boxes may overlap (e.g. ]0, 1] and ]0, 5] together) and may leave gaps.
  + The box id is the row index.
- `GridBoxes`: the product of per-dimension breaks. Each dimension is given as
  a time scale name and a `breaks` Column; `k + 1` breaks give `k` intervals
  `]b_i, b_{i+1}]`.
  + A partition: no overlaps and no gaps within the outer breaks.
  + Breaks need not be evenly spaced (an "irregular grid"). Evenly spaced
    breaks would allow O(1) lookup; this is a possible later optimisation.
  + The box id is the flattened cell index, first dimension slowest
    (row-major), e.g. `age_idx * k_cal + cal_idx`.
  + `to_list<T>()` gives the same boxes in list form, e.g. for writing the
    `*_start` / `*_stop` columns of the output. Since `Column`s do not own
    data, it returns a `ListBounds<T>` holding the bounds, whose `boxes()`
    gives a `ListBoxes` over them.
  + At most 16 dimensions (walking uses fixed-size scratch space).

Further forms (e.g. a grid plus a mapping from cells to box ids) can be added
later without breaking callers.

## Interface

- `n_dims()`, `time_scale(d)`, `n_boxes()`, `lo(box, d)`, `hi(box, d)`
  (bounds as `double`, for messages and output).
- `visit_typed<T>(f)` builds a typed view once (`ListBoxesOf<T>` or
  `GridBoxesOf<T>`, holding plain spans) and calls `f` with it. Walking and
  locating are done on these views, so the hot loop does no type dispatch.
- Walking a record: given a record's entry point (one value per BoxSet
  dimension) and `lex.dur`, enumerate the pieces `(box_id, u_lo, u_hi)` of
  the record which fall in each box, where `u` is time since the record's
  entry. A piece covers `u` in `]u_lo, u_hi]`.
  + Both forms compute `u_lo = max(0, max_d(lo_d - entry_d))` and
    `u_hi = min(lex.dur, min_d(hi_d - entry_d))` with the same expressions,
    so a `GridBoxes` and its `to_list()` give identical pieces, also in
    floating point, and the pieces of adjacent boxes meet exactly.
  + `ListBoxes`: scan all boxes and clip the record against each one,
    O(n_boxes) per record. A record may contribute to several overlapping
    boxes.
  + `GridBoxes`: find the first cell by binary search per dimension, then step
    along the record's diagonal to the nearest next break in any dimension.
    O(d log k) to start and O(d) per cell crossed.
- The record's exit (e.g. an event) is in a box iff the exit point lies in
  the box: `t_k = ts_k + lex.dur` satisfies `l_k < t_k <= u_k` for every
  dimension `k` of the box, where `l_k` and `u_k` are the box's lower and
  upper bounds on time scale `k`. The test is done on the time scales
  themselves, not in `u`. (In exact arithmetic, for a piece given by the
  walk, it reduces to `u_hi == lex.dur`, a special case; in floating point
  `hi_k - entry_k` is rounded, so that shortcut is not used.)
- Locating a point: the box(es) containing a single point. Used for
  a `MergeTable` (see below).
  + `GridBoxes`: at most one box, O(d log k).
  + `ListBoxes`: by scanning. For a `MergeTable` exactly one box
    of the record's stratum must match.

## Data types

- All bounds (`lo`, `hi`) or breaks of a BoxSet have the same data type, e.g.
  all `double` (fractional years) or all `int` (days, months).
- We assume that the BoxSet's bounds and the time scales of the records have
  the same data type. Mixing e.g. `int` breaks with `double` time scales is
  not supported.

## Assertions

Optional run-time assertions, in the style of df.hpp (nothing calls them
implicitly; they throw `std::invalid_argument` with an informative message):

The constructors of `ListBoxes` and `GridBoxes` do the cheap structural
checks: at least one dimension, non-empty and unique time scale names, `lo`
and `hi` Columns of equal length (`ListBoxes`), and at least two breaks per
dimension and at most 16 dimensions (`GridBoxes`).

- `assert_box_set(box_set)`: the BoxSet is proper.
  + All bounds or breaks of all dimensions have the same data type.
  + No missing (NaN, R's `NA`) or infinite values.
  + `ListBoxes`: `lo < hi` for every box and dimension.
  + `GridBoxes`: every `breaks` Column is strictly increasing.
- `assert_box_set_matches_lexis(box_set, lexis)`: the BoxSet matches the
  records: every time scale of the BoxSet is a time scale of the `Lexis` and
  has the same data type as the BoxSet's bounds.

# MergeTable

A `MergeTable` holds the values to merge onto the records (R's `merge_df`).
It consists of

- an optional `IndexColumn` of stratum ids (e.g. sex), with `n_strata`, the
  number of strata;
- an optional `BoxSet` over one or more time scales (e.g. `ts_age`,
  `ts_cal`);
- one or more `ValueColumn`s of values to merge (e.g. `h_exp`).

At least one of the stratum column and the BoxSet must be supplied. Absent
strata mean a single stratum; an absent BoxSet means the values do not depend
on time.

Row `r` of the value columns belongs to stratum `stratum[r]` (or the single
stratum) and to one box of the BoxSet (if any). Rows are sorted by stratum
first and box id second.

- Strata only: one row per stratum. The values are constant in time within a
  stratum.
- BoxSet only, `ListBoxes`: row `r` is box `r`.
- BoxSet only, `GridBoxes`: row `r` is cell `r`, so there is one row per cell.
- Both, `ListBoxes`: row `r` is box `r` of stratum `stratum[r]`. The BoxSet
  has one box per row, so strata may have different boxes.
- Both, `GridBoxes`: the grid is shared by all strata, and row `r` is box
  `r % n_boxes` of stratum `r / n_boxes`, i.e. `n_rows == n_strata * n_boxes`.
  This is the common case, e.g. population mortality tables with the same
  age x calendar year grid for every sex.

## Structure

As `Lexis`, `MergeTable` contains rather than inherits: a private
`df::DataFrame` of the stratum column and the value columns (read-only), an
optional `BoxSet`, and `n_strata`.

The constructor builds a table of where each stratum's rows begin
(`n_strata + 1` offsets, computed once from the sorted stratum column;
`{0, n_rows}` without strata): stratum `s` has the rows
`[offsets[s], offsets[s + 1])`, available as `rows(s)`, a `df::RangeSubset`.
This is a small amount of owned data derived from the columns, not a copy of
them.

Finding the row for a stratum `s` and a point `x` lives in the class.
`visit_typed<T>(f)` calls `f` with a typed `MergeLookup`, built once, whose
`locate(s, x)` gives the row or `std::nullopt` (`x` in the BoxSet's dimension
order):

- `GridBoxes` (with or without strata): arithmetic, `s * n_boxes` plus the
  cell located by binary search.
- `ListBoxes`: scans only the rows of stratum `s` (`ListBoxesOf` walks and
  locates within a `df::RangeSubset` of box ids).
- Strata only: row `offsets[s]` if stratum `s` has a row.

The constructor does the structural checks:

- at least one of the stratum column and the BoxSet, at least one value
  column, `n_strata >= 1` (exactly 1 without a stratum column);
- unique non-empty column names and equal column lengths;
- the stratum column holds integers, is sorted, and is in `[0, n_strata)`;
- the number of rows fits the form: one per box for `ListBoxes`, one per cell
  per stratum for `GridBoxes` (i.e. `stratum[r] == r / n_boxes`), and at most
  one per stratum without a BoxSet.

The stratum checks take one pass over the stratum column, which building the
offsets needs anyway.

## Assertions

Optional run-time assertions, in the style of df.hpp:

- `assert_merge_table(merge_table)`: the `MergeTable` is proper.
  + The BoxSet, if any, passes `assert_box_set`.
  + The value columns pass `assert_value_column` (no NaN or infinite values).
  + `ListBoxes`: boxes of the same stratum do not overlap. O(m^2) per stratum
    of m boxes.
- `assert_lexis_and_merge_df(lexis, merge_table, subset)`: the `Lexis` and
  the `MergeTable` fit together.
  + Time scales (if the `MergeTable` has a BoxSet): every time scale of the
    BoxSet is a time scale of the `Lexis` with the same data type
    (`assert_box_set_matches_lexis`).
  + Strata (if the `MergeTable` has a stratum column): the `Lexis` has a
    `merge_index_column` and `n_merge_strata == n_strata`. Conversely, a
    `MergeTable` without strata requires a `Lexis` without
    `merge_index_column`.
  + Strata: every merge stratum used by the records in `subset` has at least
    one row in the `MergeTable`. This catches a missing stratum early with a
    clear message; a missing box is still found only while merging.

# Main function

`lexis_box_merge_compute_aggregate(args)` takes an `Args` struct, as `Lexis`
and `MergeTable` do:

- the `Lexis` and a `df::Subset` of its rows (default: all rows);
- the boxing `BoxSet`;
- optionally, a `MergeTable` and `at` (`"mid"` or `"end"`, see merging);
- the requested statistics and their output storage (see aggregating).

Everything that varies between calls is resolved once, before the loop over
the records: the time type `T` (`double` or `int`), the form of the boxing
BoxSet (list or grid), the form of the `MergeTable` (list, grid, strata only,
or none), the mapping of the BoxSets' time scales to the time scales of the
`Lexis` (by name), and the statistics.

## Validation

The main function calls no assertions. It only does cheap checks: the
time scale mapping, the output storage (see aggregating), and that every
value column a statistic uses exists. It also checks what would otherwise
read or write out of bounds: the subset is within the rows, and the
aggregation and merge strata of the records it visits are in range. If it
throws, the output may already be partially updated when it ran on one
thread, and is unchanged when it ran on several (see threads). The caller is
expected to run the
assertions first, as appropriate:

- `assert_lexis(lexis, subset)`;
- `assert_box_set(boxing)` and `assert_box_set_matches_lexis(boxing, lexis)`;
- `assert_merge_table(merge_table)` and
  `assert_lexis_and_merge_df(lexis, merge_table, subset)`.

## Boxing

E.g. if we supply
`box_df = data.frame(ts_fut_start = 0:4, ts_fut_stop = 1:5)`,
the binding turns it into a BoxSet (`ListBoxes` over `ts_fut`), and we
compute summary statistics for each box of the BoxSet, here the intervals
]0, 1], ]1, 2], ..., ]4, 5].

- I used here fractional years as an example but the idea is to have a more
  general programme, so that the data may be e.g. integers of months, integers
  of days, or whatever else the user decides.
- Each record is walked through the BoxSet (see BoxSet: Interface). Each
  piece `(box_id, u_lo, u_hi)` is a record-box. Boxing a record (its
  record-boxes and the boxes containing its exit point) is a utility shared
  with `lexis_crop` (`detail::RecordBoxer`), so both box records
  identically.
- The parts of a record outside every box of the boxing BoxSet are dropped
  silently: we only summarise what falls in the boxes. (Unlike merging, where
  finding no match is an error.)

## Merging

When we have a record in a specific box of the boxing BoxSet, say the
observation
`ts_fut = 0.0, ts_age = 50.5, ts_cal = 2001.1, lex.dur = 2.5`,
in the box `ts_fut = ]2.0, 3.0]`, then the record-box is
`ts_fut = 2.0, ts_age = 52.5, ts_cal = 2003.1, lex.dur = 0.5`.
We find the corresponding row in the `MergeTable` for this record-box: we
locate a point of the record-box in the BoxSet of the `MergeTable`, within
the record's stratum (see MergeTable). E.g. one row may be
`sex = 1, ts_age = ]52, 53], ts_cal = ]2003, 2004], h_exp = 0.25`.
We add the value `h_exp` for the current record-box, which can be used in
computations.

- The point is taken at `u_at` within the record-box `]u_lo, u_hi]`, on every
  dimension `d` of the `MergeTable`'s BoxSet: `ts_d[row] + u_at`.
  + `at = "mid"` (default): `u_at = (u_lo + u_hi) / 2`. With integer time
    scales we round up: `u_at = u_lo + (u_hi - u_lo + 1) / 2`, which always
    lies in `]u_lo, u_hi]` (rounding down could give `u_lo`, which belongs to
    the previous interval). E.g. `]0, 1]` gives 1, `]0, 2]` gives 1.
  + `at = "end"`: `u_at = u_hi`.
  + There is no `at = "start"`: since intervals are `]lo, hi]`, the start
    `u_lo` belongs to the previous interval, e.g. a record-box starting at
    age 52.0 would find the box `]51, 52]`.
- E.g. record-box
  `ts_fut = 2.0, ts_age = 52.5, ts_cal = 2003.1, lex.dur = 2.0`
  would find its box in the `MergeTable` with `at = "mid"` at
  `ts_fut = 3.0, ts_age = 53.5, ts_cal = 2004.1`. The corresponding box in
  the BoxSet of the `MergeTable` might be
  `ts_age = ]53.0, 54.0], ts_cal = ]2004.0, 2005.0]`.
- One point per record-box: it is up to the user to have such a boxing
  BoxSet that a sufficient level of boxing is achieved for their purpose.
  (Later, maybe: an exact mode which splits each record-box further by the
  boxes of the `MergeTable`, using the same walk as boxing.)
- The time scales of the `MergeTable`'s BoxSet can be any time scales of the
  `Lexis`; they need not be dimensions of the boxing BoxSet. E.g. we may box
  by `ts_fut` and merge by `ts_age` x `ts_cal`. If the user also wants to box
  by the `MergeTable`'s time scales, they have to make them dimensions of the
  boxing BoxSet intentionally.
- The stratifying columns of `merge_df` and the respective ones in `lexis`
  have been turned into the stratum column of the `MergeTable` and the
  `merge_index_column` of `Lexis`. These are in general not the same as
  those we use for aggregation (`aggregation_index_column`).
- The `MergeTable` is sorted on its stratum column first and its box ids
  second (see MergeTable).
- The `lexis` records need not be sorted: processing is record-by-record.
  Sorting them by `merge_index_column` may speed up the `MergeTable` lookups
  (better memory locality), but nothing assumes or checks it.
- Finding no match for a record-box in the `MergeTable` raises an
  informative error (`std::invalid_argument`) giving the record's row
  index, its stratum, its time scale values and `lex.dur`, the record-box
  (box id, `u_lo`, `u_hi`), and the point that was looked up. There is no
  fallback (no NA, no skipping).

## Computing

The desired computations are performed on the data available to the
record-box, e.g. the number of expected events might be computed as
`n_events_exp = h_exp * lex.dur`.

- Some of these computations depend on the result from the previous
  record-box, e.g. when computing Pohar Perme weights we must compute the
  person-specific expected survival S\*(t) = exp(-H\*(t)), which depends on
  the previous value of H\*(t): H\*(t_i) = H\*(t_{i-1}) + \delta_i * h\*(t_i).
- Accumulation is over the record-boxes of one record, in the order in which
  the walk gives them, starting from H\* = 0 at the record's entry.
  + `GridBoxes`: the walk gives the record-boxes in time order.
  + `ListBoxes`: the walk gives them in box id order. Accumulation is correct
    when the boxes are in the right order: sorted by the other dimensions
    first and the time scale we accumulate over last, e.g. by `ts_age` and
    then `ts_fut`. The other dimensions are thus "stratifying", and the last
    dimension is the one we accumulate over, if any accumulating is
    performed. Overlapping boxes make the accumulation meaningless; it is up
    to the user to supply suitable boxes.
- Accumulation starts at the record's entry, not at the start of follow-up.
  E.g. a record with `ts_fut = 2.1, lex.dur = 1.3` gives
  H\*(t | t >= 2.1), i.e. a conditional quantity. This is intended: we do not
  attempt to integrate from `ts_fut = 0` to 2.1. The user has to make sure
  their dataset is as intended for their purpose (e.g. one record per person
  starting at `ts_fut = 0` for unconditional quantities).
- We do not make use of `lex.id` anywhere. We do not accumulate anything
  separately by `lex.id`, but always record-by-record.

## Aggregating

We compute summary statistics for the current stratum and box of the boxing
BoxSet. E.g. if `aggre_by = data.frame(sex = 0:1)` and
`box_df = data.frame(ts_fut_start = 0:4, ts_fut_stop = 1:5)`, we compute
summary statistics for `sex = 0, ts_fut = ]0, 1]` and so on. We assume these
are all summable, so we loop over the record-boxes and add the individual
results. In the end the R function produces a table with the columns from
`aggre_by` and the boxing BoxSet (its bounds, e.g. via `to_list()` for
`GridBoxes`) and the computed summary statistics such as `n_events_exp`.

### Output storage

- The output storage is an input argument of the main function: a
  `df::DataFrame` of writable columns, one per statistic. We only add to it.
- Output row `r = stratum * n_boxes + box` for aggregation stratum `stratum`
  and box `box` of the boxing BoxSet, i.e. `n_aggregation_strata * n_boxes`
  rows (the same layout as a `MergeTable` with `GridBoxes`).
- We add to the storage (`+=`) rather than overwrite it; the caller
  initialises it, normally to zeros. Then the records may be processed in
  chunks (e.g. subsets, or threads with separate storage) and the results
  summed.
- The main function checks that every output column is writable and has
  `n_aggregation_strata * n_boxes` rows.

### Threads

`Args::n_threads` (default 1: serial; 0: `std::thread::hardware_concurrency()`)
runs the loop over the records on several threads, using only `std::thread`,
so no compiler flags beyond `-pthread` and no runtime (OpenMP, TBB) are
needed. That keeps the header usable from both the R and a Python binding.

- The subset is split into `n_threads` contiguous chunks (never more chunks
  than records); the calling thread processes the first.
- Each chunk adds to its own zeroed buffers laid out as the output storage
  (int statistics in `long long`), so threads never write to shared memory.
  Extra memory: `n_threads * n_aggregation_strata * n_boxes * n_statistics * 8`
  bytes; choose `n_threads` with that in mind for large grids.
- When all chunks are done, the buffers are summed in chunk order and added
  to the output. The result is deterministic for a given `n_threads`, but
  double sums may differ in the last bits between different `n_threads`.
- Integer overflow is checked on the sums, before anything is written. On any
  error the output is left unchanged, and the error is the one a serial run
  would report: chunks after a failing chunk stop early, earlier chunks run
  to the end.
- Nothing calls back into the binding from a worker thread. A binding that
  holds an interpreter lock releases it around the call (e.g. Python's GIL);
  the R binding must not call the R API while the call runs, and the R
  session cannot be interrupted until the call returns.

### Statistics are requested by column name

The output storage decides what we compute: the name of each output column
is the request. E.g. the columns `t_[0]` and `n_[0,1]` request the time spent
in state 0 and the number of transitions from state 0 to state 1. The names
are parsed once, before the loop, into a vector of statistic ids with their
arguments, so the hot loop does no string handling. An unknown name, or one
whose arguments are not valid (a state not in `states`, a transition not in
`transitions`), is an error naming the column.

States are the integer codes of `states`. The R binding may let the user
write state labels and translate them into codes (e.g. `n_[healthy,dead]`
into `n_[0,1]`).

A first set of statistics (names to be finalised):

| name        | value added per record-box                                   |
|-------------|--------------------------------------------------------------|
| `t`         | `u_hi - u_lo` (time at risk)                                 |
| `t_[x]`     | `u_hi - u_lo` if `lex.Cst == x`                              |
| `n`         | 1 if the exit is in the box (`l_k < ts_k + lex.dur <= u_k` for every dimension `k`, see BoxSet: Interface), `lex.Cst != lex.Xst` |
| `n_[x,y]`   | 1 if the exit is in the box (`l_k < ts_k + lex.dur <= u_k` for every dimension `k`, see BoxSet: Interface), `lex.Cst == x`, and `lex.Xst == y` |
| `n_exp_[h]` | `h * (u_hi - u_lo)`, where `h` is the merged value column named `h`, e.g. `n_exp_[h_exp]` |

Pohar Perme–weighted versions (weights 1 / S\*, using the accumulated H\*,
see computing) follow the same pattern. Each statistic declares what it uses
(`.uses`): the value columns of the `MergeTable` (e.g. `h_exp`) and whether it
needs the accumulated H\*. H\* is only computed when some requested statistic
needs it.

- State-specific summary statistics are produced via the statistic's
  arguments (`t_[x]`, `n_[x,y]`).
- The exit of a record is counted in every box of the boxing BoxSet
  containing the exit point (`for_each_containing`), independently of the
  walk, so the rule `l_k < ts_k + lex.dur <= u_k` is applied exactly.
- The `MergeTable` is only consulted when a requested statistic needs a
  merged value (e.g. `n_exp_[h]`); otherwise it is ignored.

### Output data types

Output columns may be `double` or `int`. A column may be `int` only when the
statistic is an exact integer for the inputs:

- transition counts `n_[x,y]`: always;
- time `t`, `t_[x]`: when the time scales are `int` (e.g. days);
- anything weighted or multiplied by a merged value: never (`double` only).

Otherwise the main function throws, naming the column. This is cheap: each
output column is dispatched on its type once, before the loop (`visit` on
the Column), like everything else. With `int` output, the additions are
checked for overflow (R's integers are 32-bit; e.g. person-days over all
records may exceed 2^31 - 1), and an overflow is an error naming the column
and the output row.

# lexis_crop

`lexis_crop(lexis, box, subset)` crops records in place to a single box: each
record of the subset (default: all rows) is replaced by its record-box, the
part of its follow-up inside the box. It boxes records exactly as the main
function does (the same `RecordBoxer`).

E.g. the record `ts_fut = 0.0, lex.dur = 1.0, lex.Cst = 0, lex.Xst = 1`
cropped to the box `ts_fut = ]0.5, 0.75]` becomes
`ts_fut = 0.5, lex.dur = 0.25, lex.Cst = 0, lex.Xst = 0`: the transition no
longer happens in the box.

For a record with the record-box `]u_lo, u_hi]`:

- every time scale of the `Lexis` is moved to the start of the record-box,
  `ts += u_lo`, also those which are not dimensions of the box (e.g. age
  moves with follow-up time);
- if the exit point is in the box (the exit rule, see BoxSet: Interface), the
  record keeps its exit: `lex.dur -= u_lo`, `lex.Xst` unchanged;
- otherwise it now ends at the box's edge without a transition:
  `lex.dur = u_hi - u_lo`, `lex.Xst = lex.Cst`.

A record with no follow-up in the box is emptied: `lex.dur = 0` and
`lex.Xst = lex.Cst`, time scales unchanged. Rows cannot be removed in place,
so the caller drops them (e.g. by `lex.dur > 0`); the function returns the
number of emptied records. Rows outside the subset are not touched.

- The box is a `BoxSet` of exactly one box (e.g. a `ListBoxes` of one row, or
  a `GridBoxes` with two breaks per dimension) over time scales of the
  `Lexis`.
- The time scales, `lex.dur`, and `lex.Xst` must be writable Columns.
- Like the main function, it calls no assertions (run `assert_lexis` and
  `assert_box_set` first, as appropriate), but checks that the subset is
  within the rows. All checks are done before anything is modified.

The main function might be named lexis_box_merge_compute_aggregate.

lexis.hpp builds on df.hpp (`Column`, `DataFrame`, `Subset`, the `ValueColumn`
and `IndexColumn` concepts). Like df.hpp it does not depend on R; the R
binding (lexiscpp) only translates R objects into these types.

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
  + The transition id is the row index in `transitions`. Counting every kind
    of transition (e.g. "healthy -> sick", "sick -> dead") is then one more
    output dimension of size `n_transitions`.
- An optional `IndexColumn` for merging with `merge_df`. Maybe simply named
  `merge_index_column`. Its values are in `[0, n_merge_strata)`, where
  `n_merge_strata` is the number of strata of `merge_df`. Absent when there
  is no `merge_df`.
- An optional `IndexColumn` for aggregating by strata. Maybe simply named
  `aggregation_index_column`. Its values are in `[0, n_aggregation_strata)`,
  where `n_aggregation_strata` is e.g. the number of rows of `aggre_by`.
  Absent means a single stratum (no `aggre_by`).
- `n_merge_strata` and `n_aggregation_strata` are stored with the columns, so
  that the assertion below can check the ranges on its own.

The two strata columns belong to a particular call (a particular `merge_df`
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

Columns are stored read-only (`Column::as_const()`): nothing in lexis.hpp
writes to the records. The row subset to use (R's `subset`) is passed to the
main function, not stored in `Lexis`.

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
- merging: the boxes of `merge_df` (see below).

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
  entry. A piece covers `u` in `]u_lo, u_hi]`; the record's exit (e.g. an
  event) is in that box exactly when `u_hi == lex.dur`.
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
- Locating a point: the box(es) containing a single point. Used for
  `merge_df` (see below).
  + `GridBoxes`: at most one box, O(d log k).
  + `ListBoxes`: by scanning. For `merge_df` exactly one box must match.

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

# merge_df

A `merge_df` consists of

- an `IndexColumn` of stratum ids (e.g. sex),
- a `BoxSet` over one or more time scales (e.g. `ts_age`, `ts_cal`), and
- one or more `ValueColumn`s of values to merge (e.g. `h_exp`).

Row `r` of the value columns belongs to stratum `stratum[r]` and to one box of
the BoxSet:

- `ListBoxes`: box `r`. The BoxSet has one box per row, so strata may have
  different boxes.
- `GridBoxes`: the grid is shared by all strata. Rows are ordered by stratum
  first and box id second, i.e. row `r` is box `r % n_boxes` of stratum
  `r / n_boxes`. This is the common case, e.g. population mortality tables
  with the same age x calendar year grid for every sex.

We will later write an optional run-time assertion that a `merge_df` is
proper, e.g.

- the BoxSet passes `assert_box_set`;
- the stratum column passes `assert_index_column` (sorted);
- all columns have the length implied by the BoxSet form;
- `ListBoxes`: boxes of the same stratum do not overlap;
- `GridBoxes`: every stratum has a row for every cell.

# Main function

- boxing: E.g. if we supply
  `box_df = data.frame(ts_fut_start = 0:4, ts_fut_stop = 1:5)`,
  the binding turns it into a BoxSet (`ListBoxes` over `ts_fut`), and we
  compute summary statistics for each box of the BoxSet, here the intervals
  ]0, 1], ]1, 2], ..., ]4, 5].
  + I used here fractional years as an example but the idea is to have a more
    general programme, so that the data may be e.g. integers of months, integers
    of days, or whatever else the user decides.
  + Each record is walked through the BoxSet (see BoxSet: Interface). Each
    piece `(box_id, u_lo, u_hi)` is a record-box.

- merging: when we have a record in a specific box of the boxing BoxSet, say
  the observation
  `ts_fut = 0.0, ts_age = 50.5, ts_cal = 2001.1, lex.dur = 2.5`,
  in the box `ts_fut=]2.0,3.0]`, then
  the record-box is
  `ts_fut = 2.0, ts_age = 52.5, ts_cal = 2003.1, lex.dur = 0.5`.
  we find the corresponding row in the `merge_df` for this record-box if one
  exists: we locate a point of the record-box in the BoxSet of `merge_df`,
  within the record's stratum of `merge_df`. E.g. one row may be
  `sex = 1, ts_age = ]52, 53], ts_cal = ]2003, 2004], h_exp = 0.25`.
  we add the value `h_exp` for the current box-record which can be used in
  computations.
  + There should be a separate function which identifies connects a record-box
    to a box in the BoxSet of `merge_df` based on the start, mid (default), or
    end of the record-box. It is up to the user to have such a boxing BoxSet
    that a sufficient level of boxing is achieved for their purpose.
  + E.g. record-box
    `ts_fut = 2.0, ts_age = 52.5, ts_cal = 2003.1, lex.dur = 2.0`
    would find its box in `merge_df` with `at="mid"` at
    `ts_fut = 3.0, ts_age = 53.5, ts_cal = 2004.1`. The corresponding box in
    the BoxSet of `merge_df` might be
    `ts_age = ]53.0, 54.0], ts_cal = ]2004.0, 2005.0]`.
  + With integer time scales, the midpoint of a record-box need not be an
    integer. How `at="mid"` rounds is still to be decided.
  + The stratifying columns of `merge_df` and the respective ones in `lexis`
    have been turned into the IndexColumn of `merge_df` and the
    `merge_index_column` of `Lexis`. These are in general not the same as
    those we use for aggregation (`aggregation_index_column`).
  + We will assume that `merge_df` is sorted on its stratum IndexColumn first
    and its box ids second.
  + The `lexis` records need not be sorted: processing is record-by-record.
    Sorting them by `merge_index_column` may speed up the `merge_df` lookups
    (better memory locality), but nothing assumes or checks it.
  + Finding no match for a record in `merge_df` should raise an informative
    error. The data of the guilty record (and also record-box) should be
    printed.

- Computing: the desired computations are performed on the data available to the
  record-box. e.g. the number of expected events might be computed as
  `n_events_exp = h_exp * lex.dur`.
  + Some of these computations depend on the result from the box. e.g.
    when computing Pohar Perme weights we must compute the person-specific
    expected survival
    S*(t) = exp(-H*(t)) which depends on the previous value of H*(t):
    H*(t_i) = H*(t_{i-1}) + \delta_i * h*(t_i).
  + There are quantities which should be accumulated from the start of
    follow-up. The user must have such a `lexis` dataset and boxing BoxSet
    which makes this possible.
  + We do not make use of `lex.id` anywhere. We do not accumulate anything
    separately by `lex.id`, but always record-by-record.

- aggregating: we compute summary statistics for the current stratum and
  box of the boxing BoxSet. e.g. if `aggre_by = data.frame(sex = 0:1)` and
  `box_df = data.frame(ts_fut_start = 0:4, ts_fut_stop = 1:5)`,
  we compute summary statistics for
  `sex = 0, ts_fut = ]0, 1]` and so on.
  we assume these are all summable, so we can loop over the record-boxes
  and add the individual results from those.
  therefore in the end this function will produce a table with the columns
  from `aggre_by` and the boxing BoxSet (its bounds, e.g. via `to_list()` for
  `GridBoxes`) and the computed summary statistics such as
  `n_events_exp`. Output rows are indexed by (aggregation stratum, box id).
  + We write a small "registry" of pre-specified statistics as per the comment:

**Claude: Agreed on pre-specified statistics. A small "registry" works well: each statistic declares which inputs it needs (h_exp, H\*, …) and supplies an `accumulate(piece, out)` function. Resolve the requested names once, before the loop, into a vector of enum ids or function pointers. That way the hot loop does no string lookup, and you only compute H\* when some requested statistic needs it.**

  + The output storage is an input argument of the main function. We only fill
    it.
  + Producing state-specific summary statistics is a matter of constructing
    the `aggregation_index_column` using also `lex.Cst`. E.g. the amount of
    time spent in each state.
  + Producing the number of every kind of transition, e.g.
    "healthy -> sick", "sick -> dead", uses the transition ids of
    `transitions` (see Lexis): transition counts get one more output
    dimension of size `n_transitions`, indexed by (aggregation stratum,
    box id, transition id).

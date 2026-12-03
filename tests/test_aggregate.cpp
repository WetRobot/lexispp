// Unit tests for lexis::parse_statistic and
// lexis::lexis_box_merge_compute_aggregate.
//
// Build and run: make -C src/lexis/tests

#include "../lexis.hpp"
#include "../df/tests/harness.hpp"

#include <cmath>
#include <limits>
#include <string>
#include <vector>

static bool near(const std::vector<double>& a, const std::vector<double>& b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::fabs(a[i] - b[i]) > 1e-12) {
      std::fprintf(stderr, "  index %zu: %.17g != %.17g\n", i, a[i], b[i]);
      return false;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// parse_statistic
// ---------------------------------------------------------------------------

static void test_parse_statistic() {
  using K = lexis::StatisticKind;
  CHECK(lexis::parse_statistic("t").kind == K::time);
  const auto t0 = lexis::parse_statistic("t_[0]");
  CHECK(t0.kind == K::time_in_state && t0.x == 0);
  CHECK(lexis::parse_statistic("n").kind == K::transitions);
  const auto n01 = lexis::parse_statistic("n_[0, 12]");
  CHECK(n01.kind == K::transitions_from_to && n01.x == 0 && n01.y == 12);
  const auto e = lexis::parse_statistic("n_exp_[h_exp]");
  CHECK(e.kind == K::expected && e.value_column == "h_exp");

  CHECK(throws_invalid_argument_with(
    [] { (void)lexis::parse_statistic("pyrs"); }, {"`pyrs`", "unknown statistic"}));
  CHECK(throws_invalid_argument_with(
    [] { (void)lexis::parse_statistic("t_[0"); }, {"`t_[0`", "`]`"}));
  CHECK(throws_invalid_argument_with(
    [] { (void)lexis::parse_statistic("t_[a]"); }, {"`a` is not an integer"}));
  CHECK(throws_invalid_argument_with(
    [] { (void)lexis::parse_statistic("t_[0,1]"); }, {"`t_[x]`"}));
  CHECK(throws_invalid_argument_with(
    [] { (void)lexis::parse_statistic("n_[0]"); }, {"`n_[x,y]`"}));
  CHECK(throws_invalid_argument_with(
    [] { (void)lexis::parse_statistic("n_exp"); }, {"`n_exp_[h]`"}));
}

// ---------------------------------------------------------------------------
// Fixture: four records over ts_fut and ts_age, states {0, 1}, 0 -> 1.
//
//   row  ts_fut  ts_age  lex.dur  Cst  Xst   exit at ts_fut
//   0    0.0     50.0    2.5      0    1     2.5
//   1    0.0     60.0    1.5      0    0     (no transition)
//   2    1.0     70.0    1.0      1    1     (no transition)
//   3    0.5     40.0    1.0      0    1     1.5
//
// Boxing by ts_fut: ]0,1], ]1,2], ]2,3].
//   t      = {1 + 1 + 0.5,  1 + 0.5 + 1 + 0.5,  0.5} = {2.5, 3.0, 0.5}
//   t_[0]  = {2.5, 2.0, 0.5}
//   t_[1]  = {0.0, 1.0, 0.0}
//   n      = n_[0,1] = {0, 1, 1}
// ---------------------------------------------------------------------------

struct Records {
  std::vector<double> ts_fut{0.0, 0.0, 1.0, 0.5};
  std::vector<double> ts_age{50.0, 60.0, 70.0, 40.0};
  std::vector<double> dur{2.5, 1.5, 1.0, 1.0};
  std::vector<int> cst{0, 0, 1, 0};
  std::vector<int> xst{1, 0, 1, 1};
  std::vector<int> states{0, 1};
  std::vector<int> from{0};
  std::vector<int> to{1};
  std::vector<int> agg{0, 1, 0, 1};
  std::vector<int> merge{0, 0, 0, 0};

  lexis::Lexis lexis(bool with_agg = false, bool with_merge = false) const {
    lexis::Lexis::Args a{
      .time_scales = {df::Column("ts_fut", ts_fut), df::Column("ts_age", ts_age)},
      .lex_dur = df::Column("lex.dur", dur),
      .lex_Cst = df::Column("lex.Cst", cst),
      .lex_Xst = df::Column("lex.Xst", xst),
      .states = df::Column("states", states),
      .transitions_from = df::Column("from", from),
      .transitions_to = df::Column("to", to),
    };
    if (with_merge) {
      a.merge_index_column = df::Column("mi", merge);
      a.n_merge_strata = 1;
    }
    if (with_agg) {
      a.aggregation_index_column = df::Column("ai", agg);
      a.n_aggregation_strata = 2;
    }
    return lexis::Lexis(std::move(a));
  }
};

// The five requested statistics, n and n_[0,1] as int.
struct Output {
  std::vector<double> t, t0, t1;
  std::vector<int> n, n01;
  explicit Output(std::size_t rows)
    : t(rows), t0(rows), t1(rows), n(rows), n01(rows) {}
  df::DataFrame frame() {
    return df::DataFrame({
      df::Column("t", t), df::Column("t_[0]", t0), df::Column("t_[1]", t1),
      df::Column("n", n), df::Column("n_[0,1]", n01)});
  }
};

static void test_basic(const lexis::BoxSet& boxing, const char* label) {
  std::fprintf(stderr, "-- basic: %s\n", label);
  const Records rec;
  const auto lx = rec.lexis();
  Output out(3);
  const auto frame = out.frame();
  lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = boxing, .output = frame});
  CHECK(near(out.t, {2.5, 3.0, 0.5}));
  CHECK(near(out.t0, {2.5, 2.0, 0.5}));
  CHECK(near(out.t1, {0.0, 1.0, 0.0}));
  CHECK((out.n == std::vector<int>{0, 1, 1}));
  CHECK((out.n01 == std::vector<int>{0, 1, 1}));

  // Results are added, not overwritten.
  lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = boxing, .output = frame});
  CHECK(near(out.t, {5.0, 6.0, 1.0}));
  CHECK((out.n == std::vector<int>{0, 2, 2}));
}

static void test_boxing_forms() {
  const std::vector<double> breaks{0, 1, 2, 3};
  test_basic(lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}}), "GridBoxes");
  const std::vector<double> lo{0, 1, 2};
  const std::vector<double> hi{1, 2, 3};
  test_basic(lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}}),
             "ListBoxes");
}

static void test_subset_and_strata() {
  const Records rec;
  const std::vector<double> breaks{0, 1, 2, 3};
  const lexis::BoxSet boxing = lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}});

  // Subset: rows 0 and 3 only.
  {
    const auto lx = rec.lexis();
    Output out(3);
    const auto frame = out.frame();
    const std::vector<int> rows{3, 0};
    lexis::lexis_box_merge_compute_aggregate({
      .lexis = lx, .subset = df::Subset(std::span<const int>(rows)),
      .boxing = boxing, .output = frame});
    CHECK(near(out.t, {1.5, 1.5, 0.5}));
    CHECK(near(out.t1, {0, 0, 0}));
    CHECK((out.n01 == std::vector<int>{0, 1, 1}));
  }

  // Aggregation strata {0, 1, 0, 1}: output row = stratum * 3 + box.
  {
    const auto lx = rec.lexis(true);
    Output out(6);
    const auto frame = out.frame();
    lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = boxing, .output = frame});
    // Stratum 0: rows 0 and 2. Stratum 1: rows 1 and 3.
    CHECK(near(out.t, {1.0, 2.0, 0.5, 1.5, 1.0, 0.0}));
    CHECK(near(out.t0, {1.0, 1.0, 0.5, 1.5, 1.0, 0.0}));
    CHECK(near(out.t1, {0.0, 1.0, 0.0, 0.0, 0.0, 0.0}));
    CHECK((out.n == std::vector<int>{0, 0, 1, 0, 1, 0}));
    CHECK((out.n01 == std::vector<int>{0, 0, 1, 0, 1, 0}));
  }

  // Aggregation stratum out of range.
  {
    Records bad;
    bad.agg = {0, 2, 0, 1};
    const auto lx = bad.lexis(true);
    Output out(6);
    const auto frame = out.frame();
    CHECK(throws_invalid_argument_with(
      [&] {
        lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = boxing, .output = frame});
      },
      {"`ai`", "value 2", "row index 1", "outside [0, 2)"}));
  }
}

static void test_exit_rule() {
  // Exit exactly on a break belongs to the lower interval: ]1, 2].
  Records rec;
  rec.dur = {2.0, 1.5, 1.0, 1.0};
  const auto lx = rec.lexis();
  const std::vector<double> breaks{0, 1, 2, 3};
  const lexis::BoxSet boxing = lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}});
  Output out(3);
  const auto frame = out.frame();
  lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = boxing, .output = frame});
  CHECK((out.n01 == std::vector<int>{0, 2, 0}));

  // Two dimensions: the exit must be in the box on every dimension. Record 0
  // exits at fut 2.0, age 52.0; record 3 at fut 1.5, age 41.5.
  const std::vector<double> fut{0, 2, 3};
  const std::vector<double> age{0, 45, 100};
  const lexis::BoxSet grid2 = lexis::GridBoxes(
    {{"ts_fut", df::Column("f", fut)}, {"ts_age", df::Column("a", age)}});
  Output out2(4);
  const auto frame2 = out2.frame();
  lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = grid2, .output = frame2});
  // Cells: (fut ]0,2], age ]0,45]) = 0, (]0,2], ]45,100]) = 1, (]2,3], ...) = 2, 3.
  CHECK((out2.n01 == std::vector<int>{1, 1, 0, 0}));
  CHECK(near(out2.t, {1.0, 2.0 + 1.5 + 1.0, 0.0, 0.0}));

  // A record leaving the boxes before its exit has no exit in any box.
  const std::vector<double> short_breaks{0, 1, 2};
  const lexis::BoxSet short_grid = lexis::GridBoxes({{"ts_fut", df::Column("b", short_breaks)}});
  Records rec3;
  const auto lx3 = rec3.lexis();
  Output out3(2);
  const auto frame3 = out3.frame();
  lexis::lexis_box_merge_compute_aggregate({.lexis = lx3, .boxing = short_grid, .output = frame3});
  CHECK((out3.n == std::vector<int>{0, 1}));  // record 0 exits at 2.5, outside
  CHECK(near(out3.t, {2.5, 3.0}));            // its time in ]2, 2.5] is dropped
}

static void test_int_time() {
  // Days. Record 0: fut 0, dur 12, 0 -> 1; record 1: fut 3, dur 4, 1 -> 1.
  const std::vector<int> fut{0, 3};
  const std::vector<int> dur{12, 4};
  const std::vector<int> cst{0, 1};
  const std::vector<int> xst{1, 1};
  const std::vector<int> states{0, 1};
  const std::vector<int> from{0};
  const std::vector<int> to{1};
  const lexis::Lexis lx({
    .time_scales = {df::Column("ts_fut", fut)},
    .lex_dur = df::Column("lex.dur", dur),
    .lex_Cst = df::Column("lex.Cst", cst),
    .lex_Xst = df::Column("lex.Xst", xst),
    .states = df::Column("states", states),
    .transitions_from = df::Column("from", from),
    .transitions_to = df::Column("to", to),
  });
  const std::vector<int> breaks{0, 5, 10, 15};
  const lexis::BoxSet boxing = lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}});
  std::vector<int> t(3), t0(3), t1(3), n(3), n01(3);
  const df::DataFrame frame({
    df::Column("t", t), df::Column("t_[0]", t0), df::Column("t_[1]", t1),
    df::Column("n", n), df::Column("n_[0,1]", n01)});
  lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = boxing, .output = frame});
  CHECK((t == std::vector<int>{5 + 2, 5 + 2, 2}));
  CHECK((t0 == std::vector<int>{5, 5, 2}));
  CHECK((t1 == std::vector<int>{2, 2, 0}));
  CHECK((n == std::vector<int>{0, 0, 1}));
  CHECK((n01 == std::vector<int>{0, 0, 1}));

  // Integer overflow is an error naming the column and the row.
  std::vector<int> big{0, 0, std::numeric_limits<int>::max()};
  const df::DataFrame big_frame({df::Column("n", big)});
  CHECK(throws_invalid_argument_with(
    [&] {
      lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = boxing, .output = big_frame});
    },
    {"integer overflow", "`n`", "output row 2"}));
}

// ---------------------------------------------------------------------------
// Merging
// ---------------------------------------------------------------------------

static void test_merge() {
  // One record: fut 0, age 50.5, dur 2.5. Boxing by fut ]0,1], ]1,2], ]2,3].
  // MergeTable over age: ]50,51] h = 1, ]51,52] h = 2, ]52,53] h = 3, ...
  const std::vector<double> fut{0.0};
  const std::vector<double> age{50.5};
  const std::vector<double> dur{2.5};
  const std::vector<int> cst{0};
  const std::vector<int> xst{1};
  const std::vector<int> states{0, 1};
  const std::vector<int> from{0};
  const std::vector<int> to{1};
  const lexis::Lexis lx({
    .time_scales = {df::Column("ts_fut", fut), df::Column("ts_age", age)},
    .lex_dur = df::Column("lex.dur", dur),
    .lex_Cst = df::Column("lex.Cst", cst),
    .lex_Xst = df::Column("lex.Xst", xst),
    .states = df::Column("states", states),
    .transitions_from = df::Column("from", from),
    .transitions_to = df::Column("to", to),
  });
  const std::vector<double> breaks{0, 1, 2, 3};
  const lexis::BoxSet boxing = lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}});
  const std::vector<double> age_breaks{50, 51, 52, 53, 54, 55};
  const std::vector<double> h{1, 2, 3, 4, 5};
  const lexis::MergeTable mt({
    .box_set = lexis::GridBoxes({{"ts_age", df::Column("age", age_breaks)}}),
    .value_columns = {df::Column("h_exp", h)},
  });

  std::vector<double> e(3), t(3);
  const df::DataFrame frame({df::Column("n_exp_[h_exp]", e), df::Column("t", t)});

  // at = mid: u_at = 0.5, 1.5, 2.25 -> age 51.0, 52.0, 52.75 -> h 1, 2, 3.
  lexis::lexis_box_merge_compute_aggregate(
    {.lexis = lx, .boxing = boxing, .merge_table = &mt, .output = frame});
  CHECK(near(e, {1.0, 2.0, 1.5}));
  CHECK(near(t, {1.0, 1.0, 0.5}));

  // at = end: u_at = 1, 2, 2.5 -> age 51.5, 52.5, 53.0 -> h 2, 3, 3.
  std::fill(e.begin(), e.end(), 0.0);
  lexis::lexis_box_merge_compute_aggregate(
    {.lexis = lx, .boxing = boxing, .merge_table = &mt, .at = lexis::MergeAt::end,
     .output = frame});
  CHECK(near(e, {2.0, 3.0, 1.5}));

  // No match: an age table starting at 51 does not cover age 51.0 (mid of
  // the first record-box).
  const std::vector<double> late_breaks{51, 52, 53, 54};
  const std::vector<double> h3{2, 3, 4};
  const lexis::MergeTable late({
    .box_set = lexis::GridBoxes({{"ts_age", df::Column("age", late_breaks)}}),
    .value_columns = {df::Column("h_exp", h3)},
  });
  CHECK(throws_invalid_argument_with(
    [&] {
      lexis::lexis_box_merge_compute_aggregate(
        {.lexis = lx, .boxing = boxing, .merge_table = &late, .output = frame});
    },
    {"no row of the MergeTable", "row index 0", "ts_fut = 0", "ts_age = 50.5",
     "lex.dur = 2.5", "box 0", "]0, 1]", "looked up: ts_age = 51"}));

  // Without a statistic that needs it, the MergeTable is not consulted.
  std::vector<double> t_only(3);
  const df::DataFrame t_frame({df::Column("t", t_only)});
  CHECK(does_not_throw([&] {
    lexis::lexis_box_merge_compute_aggregate(
      {.lexis = lx, .boxing = boxing, .merge_table = &late, .output = t_frame});
  }));

  // Strata only: merge stratum from merge_index_column.
  const std::vector<int> mi{1};
  const lexis::Lexis lx_s({
    .time_scales = {df::Column("ts_fut", fut), df::Column("ts_age", age)},
    .lex_dur = df::Column("lex.dur", dur),
    .lex_Cst = df::Column("lex.Cst", cst),
    .lex_Xst = df::Column("lex.Xst", xst),
    .states = df::Column("states", states),
    .transitions_from = df::Column("from", from),
    .transitions_to = df::Column("to", to),
    .merge_index_column = df::Column("mi", mi),
    .n_merge_strata = 2,
  });
  const std::vector<int> sex{0, 1};
  const std::vector<int> h_int{10, 20};
  const lexis::MergeTable by_sex({
    .stratum_column = df::Column("sex", sex),
    .n_strata = 2,
    .value_columns = {df::Column("h", h_int)},
  });
  std::vector<double> e2(3);
  const df::DataFrame frame2({df::Column("n_exp_[h]", e2)});
  lexis::lexis_box_merge_compute_aggregate(
    {.lexis = lx_s, .boxing = boxing, .merge_table = &by_sex, .output = frame2});
  CHECK(near(e2, {20.0, 20.0, 10.0}));
  CHECK(throws_invalid_argument_with(
    [&] {
      lexis::lexis_box_merge_compute_aggregate(
        {.lexis = lx, .boxing = boxing, .merge_table = &by_sex, .output = frame2});
    },
    {"no merge_index_column"}));
}

static void test_merge_int_mid_rounds_up() {
  // Days: record fut 0, dur 3, boxed by ]0,1], ]1,3]. Merge by fut cells
  // ]0,1] h = 1, ]1,2] h = 2, ]2,3] h = 3.
  //   ]0,1]: mid rounds up to 1 -> h 1 (rounding down would give 0: no match)
  //   ]1,3]: mid = 1 + (2 + 1) / 2 = 2 -> h 2
  const std::vector<int> fut{0};
  const std::vector<int> dur{3};
  const std::vector<int> cst{0};
  const std::vector<int> states{0, 1};
  const std::vector<int> from{0};
  const std::vector<int> to{1};
  const lexis::Lexis lx({
    .time_scales = {df::Column("ts_fut", fut)},
    .lex_dur = df::Column("lex.dur", dur),
    .lex_Cst = df::Column("lex.Cst", cst),
    .lex_Xst = df::Column("lex.Xst", cst),
    .states = df::Column("states", states),
    .transitions_from = df::Column("from", from),
    .transitions_to = df::Column("to", to),
  });
  const std::vector<int> breaks{0, 1, 3};
  const lexis::BoxSet boxing = lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}});
  const std::vector<int> m_breaks{0, 1, 2, 3};
  const std::vector<double> h{1, 2, 3};
  const lexis::MergeTable mt({
    .box_set = lexis::GridBoxes({{"ts_fut", df::Column("m", m_breaks)}}),
    .value_columns = {df::Column("h", h)},
  });
  std::vector<double> e(2);
  const df::DataFrame frame({df::Column("n_exp_[h]", e)});
  lexis::lexis_box_merge_compute_aggregate(
    {.lexis = lx, .boxing = boxing, .merge_table = &mt, .output = frame});
  CHECK(near(e, {1.0, 4.0}));
}

// ---------------------------------------------------------------------------
// Errors
// ---------------------------------------------------------------------------

static void test_errors() {
  const Records rec;
  const auto lx = rec.lexis();
  const std::vector<double> breaks{0, 1, 2, 3};
  const lexis::BoxSet boxing = lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}});
  auto run = [&](const df::DataFrame& frame) {
    return [&lx, &boxing, frame] {
      lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = boxing, .output = frame});
    };
  };
  std::vector<double> d3(3);
  std::vector<int> i3(3);
  std::vector<double> d2(2);
  const std::vector<double> const_d3(3);

  CHECK(throws_invalid_argument_with(
    run(df::DataFrame({df::Column("pyrs", d3)})), {"`pyrs`", "unknown statistic"}));
  CHECK(throws_invalid_argument_with(
    run(df::DataFrame({df::Column("t_[5]", d3)})), {"`t_[5]`", "state 5 is not in `states`"}));
  CHECK(throws_invalid_argument_with(
    run(df::DataFrame({df::Column("n_[1,0]", i3)})),
    {"`n_[1,0]`", "transition 1 -> 0 is not in `transitions`"}));
  CHECK(throws_invalid_argument_with(
    run(df::DataFrame({df::Column("t", d2)})), {"`t` has 2 rows", "expected 1", "3 boxes = 3"}));
  CHECK(throws_invalid_argument_with(
    run(df::DataFrame({df::Column("t", const_d3)})), {"`t` is not writable"}));
  CHECK(throws_invalid_argument_with(
    run(df::DataFrame({df::Column("t", i3)})), {"`t` holds int", "time is double"}));
  CHECK(throws_invalid_argument_with(
    run(df::DataFrame({df::Column("n_exp_[h]", d3)})), {"needs a MergeTable"}));
  CHECK(throws_invalid_argument_with(
    run(df::DataFrame({df::Column("n_exp_[h]", i3)})), {"holds int", "double column"}));

  const std::vector<double> h{1};
  const std::vector<double> age_breaks{0, 100};
  const lexis::MergeTable mt({
    .box_set = lexis::GridBoxes({{"ts_age", df::Column("a", age_breaks)}}),
    .value_columns = {df::Column("h_exp", h)},
  });
  const df::DataFrame wrong_h({df::Column("n_exp_[h]", d3)});
  CHECK(throws_invalid_argument_with(
    [&] {
      lexis::lexis_box_merge_compute_aggregate(
        {.lexis = lx, .boxing = boxing, .merge_table = &mt, .output = wrong_h});
    },
    {"`n_exp_[h]`", "no value column `h`", "`h_exp`"}));

  const lexis::BoxSet cal = lexis::GridBoxes({{"ts_cal", df::Column("b", breaks)}});
  const df::DataFrame t_frame({df::Column("t", d3)});
  CHECK(throws_invalid_argument_with(
    [&] {
      lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = cal, .output = t_frame});
    },
    {"`ts_cal` of the boxing BoxSet", "`ts_fut`", "`ts_age`"}));
  const std::vector<int> int_breaks{0, 1, 2, 3};
  const lexis::BoxSet int_boxing = lexis::GridBoxes({{"ts_fut", df::Column("b", int_breaks)}});
  CHECK(throws_invalid_argument_with(
    [&] {
      lexis::lexis_box_merge_compute_aggregate(
        {.lexis = lx, .boxing = int_boxing, .output = t_frame});
    },
    {"holds int, not double"}));
  CHECK(throws_invalid_argument_with(
    [&] {
      lexis::lexis_box_merge_compute_aggregate(
        {.lexis = lx, .subset = df::Subset(0, 5), .boxing = boxing, .output = t_frame});
    },
    {"subset"}));
}

int main() {
  test_parse_statistic();
  test_boxing_forms();
  test_subset_and_strata();
  test_exit_rule();
  test_int_time();
  test_merge();
  test_merge_int_mid_rounds_up();
  test_errors();
  return report();
}

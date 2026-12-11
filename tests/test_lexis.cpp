// Unit tests for lexis::Lexis and lexis::assert_lexis.
//
// Build and run (from the repository root): make -C tests

#include "../lexis.hpp"
#include "../df/tests/harness.hpp"

#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

// An illness-death model: 0 = healthy, 1 = sick, 2 = dead.
// Five records over time scales ts_fut and ts_age.
struct Fixture {
  std::vector<double> ts_fut{0.0, 0.0, 1.0, 0.0, 2.0};
  std::vector<double> ts_age{50.0, 60.0, 61.0, 70.0, 72.0};
  std::vector<double> lex_dur{2.5, 1.0, 0.5, 2.0, 1.5};
  std::vector<int> lex_Cst{0, 0, 1, 0, 1};
  std::vector<int> lex_Xst{0, 1, 2, 2, 1};
  std::vector<int> states{0, 1, 2};
  std::vector<int> from{0, 0, 1};
  std::vector<int> to{1, 2, 2};
  std::vector<int> merge_stratum{0, 1, 1, 0, 1};
  std::vector<int> aggregation_stratum{0, 0, 1, 1, 2};

  lexis::Lexis::Args args() const {
    return {
      .time_scales = {df::Column("ts_fut", ts_fut), df::Column("ts_age", ts_age)},
      .lex_dur = df::Column("lex.dur", lex_dur),
      .lex_Cst = df::Column("lex.Cst", lex_Cst),
      .lex_Xst = df::Column("lex.Xst", lex_Xst),
      .states = df::Column("states", states),
      .transitions_from = df::Column("from", from),
      .transitions_to = df::Column("to", to),
      .merge_index_column = df::Column("merge_stratum", merge_stratum),
      .n_merge_strata = 2,
      .aggregation_index_column = df::Column("aggregation_stratum", aggregation_stratum),
      .n_aggregation_strata = 3,
    };
  }
};

// ---------------------------------------------------------------------------
// Construction and accessors
// ---------------------------------------------------------------------------

static void test_construction_and_accessors() {
  Fixture fx;
  const lexis::Lexis lx(fx.args());

  CHECK(lx.n_rows() == 5);
  CHECK(lx.n_time_scales() == 2);
  CHECK((lx.time_scale_names() == std::vector<std::string>{"ts_fut", "ts_age"}));
  CHECK(lx.time_scale(std::size_t{1}).name() == "ts_age");
  CHECK(lx.time_scale("ts_fut").name() == "ts_fut");
  CHECK(lx.has_time_scale("ts_age") && !lx.has_time_scale("lex.dur"));
  CHECK(lx.lex_dur().name() == "lex.dur");
  CHECK(lx.lex_Cst().name() == "lex.Cst" && lx.lex_Xst().name() == "lex.Xst");
  CHECK(lx.states().size() == 3);
  CHECK(lx.n_transitions() == 3);
  CHECK(lx.has_merge_index_column() && lx.n_merge_strata() == 2);
  CHECK(lx.merge_index_column().name() == "merge_stratum");
  CHECK(lx.has_aggregation_index_column() && lx.n_aggregation_strata() == 3);

  // The frame holds the row-aligned columns, read-only here because they
  // were given as const data (Lexis keeps the writability it is given).
  CHECK((lx.frame().names() == std::vector<std::string>{
    "ts_fut", "ts_age", "lex.dur", "lex.Cst", "lex.Xst",
    "merge_stratum", "aggregation_stratum"}));
  for (const auto& c : lx.frame().columns()) {
    CHECK(!c.is_writable());
  }
  CHECK(!lx.states().is_writable() && !lx.transitions_from().is_writable());

  // The frame can be viewed through a Subset, e.g. the last three rows.
  const auto last_three = lx.frame().view(df::make_subset(2, 5));
  CHECK(last_three.visit("lex.dur", [](auto v) {
          double total = 0.0;
          for (auto x : v) total += x;
          return total;
        }) == 0.5 + 2.0 + 1.5);

  // Non-owning: later changes to the data are seen.
  fx.lex_dur[0] = 9.0;
  CHECK(lx.lex_dur().visit([](auto s) { return static_cast<double>(s[0]); }) == 9.0);

  CHECK(throws_invalid_argument_with(
    [&] { (void)lx.time_scale("ts_cal"); },
    {"no time scale `ts_cal`", "`ts_fut`", "`ts_age`"}
  ));
}

static void test_optional_columns() {
  Fixture fx;
  auto args = fx.args();
  args.merge_index_column = std::nullopt;
  args.n_merge_strata = 0;
  args.aggregation_index_column = std::nullopt;
  args.n_aggregation_strata = 1;
  const lexis::Lexis lx(args);

  CHECK(!lx.has_merge_index_column() && !lx.has_aggregation_index_column());
  CHECK(lx.n_aggregation_strata() == 1);
  CHECK(lx.frame().n_cols() == 5);

  bool threw = false;
  try {
    (void)lx.merge_index_column();
  } catch (const std::logic_error&) {
    threw = true;
  }
  CHECK(threw);

}

static void test_constructor_checks() {
  Fixture fx;

  {
    auto a = fx.args();
    a.time_scales.clear();
    CHECK(throws_invalid_argument_with(
      [&] { lexis::Lexis lx(a); }, {"at least one time scale"}));
  }
  {
    // Transitions are mandatory: at least one.
    auto a = fx.args();
    a.transitions_from = df::Column();
    a.transitions_to = df::Column();
    CHECK(throws_invalid_argument_with(
      [&] { lexis::Lexis lx(a); }, {"at least one transition"}));
    const std::vector<int> none;
    a.transitions_from = df::Column("from", none);
    a.transitions_to = df::Column("to", none);
    CHECK(throws_invalid_argument_with(
      [&] { lexis::Lexis lx(a); }, {"at least one transition"}));
  }
  {
    auto a = fx.args();
    a.states = df::Column();
    CHECK(throws_invalid_argument_with(
      [&] { lexis::Lexis lx(a); }, {"at least one state"}));
  }
  {
    // Repeated name.
    auto a = fx.args();
    a.time_scales = {df::Column("ts_fut", fx.ts_fut), df::Column("ts_fut", fx.ts_age)};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::Lexis lx(a); }, {"Lexis:", "duplicate column name `ts_fut`"}));
  }
  {
    // Length mismatch.
    const std::vector<double> short_dur{1.0, 2.0};
    auto a = fx.args();
    a.lex_dur = df::Column("lex.dur", short_dur);
    CHECK(throws_invalid_argument_with(
      [&] { lexis::Lexis lx(a); }, {"Lexis:", "`lex.dur` has 2 rows", "table has 5"}));
  }
  {
    // Non-integer state codes.
    const std::vector<double> cst{0, 0, 1, 0, 1};
    auto a = fx.args();
    a.lex_Cst = df::Column("lex.Cst", cst);
    CHECK(throws_invalid_argument_with(
      [&] { lexis::Lexis lx(a); }, {"lex.Cst", "must hold integers"}));
  }
  {
    const std::vector<double> m{0, 1, 1, 0, 1};
    auto a = fx.args();
    a.merge_index_column = df::Column("merge_stratum", m);
    CHECK(throws_invalid_argument_with(
      [&] { lexis::Lexis lx(a); }, {"merge_index_column", "`merge_stratum`", "integers"}));
  }
  {
    // transitions from/to lengths differ.
    const std::vector<int> short_to{1, 2};
    auto a = fx.args();
    a.transitions_to = df::Column("to", short_to);
    CHECK(throws_invalid_argument_with(
      [&] { lexis::Lexis lx(a); }, {"`from` has 3", "`to` has 2"}));
  }
}

// ---------------------------------------------------------------------------
// assert_lexis
// ---------------------------------------------------------------------------

static void test_assert_lexis_ok() {
  Fixture fx;
  CHECK(does_not_throw([&] { lexis::assert_lexis(lexis::Lexis(fx.args())); }));

  // Integer time scales (e.g. days) with integer lex.dur.
  const std::vector<int> fut{0, 10, 20};
  const std::vector<int> dur{10, 10, 5};
  const std::vector<int> cst{0, 0, 0};
  const std::vector<int> xst{0, 0, 1};
  const std::vector<int> states{0, 1};
  const std::vector<int> from{0};
  const std::vector<int> to{1};
  const lexis::Lexis days({
    .time_scales = {df::Column("ts_fut", fut)},
    .lex_dur = df::Column("lex.dur", dur),
    .lex_Cst = df::Column("lex.Cst", cst),
    .lex_Xst = df::Column("lex.Xst", xst),
    .states = df::Column("states", states),
    .transitions_from = df::Column("from", from),
    .transitions_to = df::Column("to", to),
  });
  CHECK(does_not_throw([&] { lexis::assert_lexis(days); }));
}

static void test_assert_lexis_types_and_values() {
  Fixture fx;

  {
    // Mixed data types between time scales.
    const std::vector<int> age{50, 60, 61, 70, 72};
    auto a = fx.args();
    a.time_scales = {df::Column("ts_fut", fx.ts_fut), df::Column("ts_age", age)};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(a)); },
      {"`ts_age` holds int", "`ts_fut` holds double", "same data type"}));
  }
  {
    // lex.dur of a different type from the time scales.
    const std::vector<int> dur{2, 1, 1, 2, 1};
    auto a = fx.args();
    a.lex_dur = df::Column("lex.dur", dur);
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(a)); },
      {"`lex.dur` holds int"}));
  }
  {
    fx.ts_age[3] = std::numeric_limits<double>::quiet_NaN();
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"`ts_age`", "NaN", "row index 3"}));
    fx.ts_age[3] = 70.0;
  }
  {
    fx.lex_dur[1] = std::numeric_limits<double>::infinity();
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"`lex.dur`", "infinite", "row index 1"}));
    fx.lex_dur[1] = -0.5;
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"`lex.dur`", "non-positive", "row index 1", "value: -0.5"}));
    // Zero-length records are rejected too.
    fx.lex_dur[1] = 0.0;
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"`lex.dur`", "non-positive", "row index 1", "value: 0"}));
    // ... but may be kept in the Lexis if the subset excludes them.
    const std::vector<int> rows{0, 2, 3, 4};
    CHECK(does_not_throw([&] {
      lexis::assert_lexis(lexis::Lexis(fx.args()), df::make_subset(rows));
    }));
    CHECK(does_not_throw([&] {
      lexis::assert_lexis(lexis::Lexis(fx.args()), df::make_subset(2, 5));
    }));
    fx.lex_dur[1] = 1.0;
  }
}

static void test_assert_lexis_states_and_transitions() {
  {
    Fixture fx;
    fx.states = {0, 1, 2, 1};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"`states`", "duplicate value 1", "row index 3"}));
  }
  {
    Fixture fx;
    fx.states = {0, -1, 1, 2};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"`states` contains negative value -1"}));
  }
  {
    Fixture fx;
    fx.lex_Xst[4] = 5;
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"`lex.Xst`", "row index 4", "not in `states`", "value: 5"}));
  }
  {
    Fixture fx;
    fx.lex_Cst[0] = std::numeric_limits<int>::min();  // R's NA_integer_
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"lex.Cst", "row index 0", "not in `states`"}));
  }
  {
    Fixture fx;
    fx.to[1] = 7;
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"transition 1", "(0 -> 7)", "not in `states`"}));
  }
  {
    Fixture fx;
    fx.to[2] = 1;  // 1 -> 1
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"transition 2", "(1 -> 1)", "from == to"}));
  }
  {
    Fixture fx;
    fx.from = {0, 0, 1, 0};
    fx.to = {1, 2, 2, 2};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"transition 3", "(0 -> 2)", "duplicates transition 1"}));
  }
  {
    // An observed transition not in `transitions`: remove 1 -> 2.
    Fixture fx;
    fx.from = {0, 0};
    fx.to = {1, 2};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"row index 2", "transition 1 -> 2", "not in `transitions`"}));
  }
}

static void test_assert_lexis_strata() {
  {
    Fixture fx;
    fx.merge_stratum[2] = 2;  // n_merge_strata = 2
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"`merge_stratum`", "row index 2", "[0, 2)", "value: 2"}));
  }
  {
    Fixture fx;
    fx.aggregation_stratum[0] = -1;
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_lexis(lexis::Lexis(fx.args())); },
      {"`aggregation_stratum`", "row index 0", "value: -1"}));
  }
}

static void test_assert_lexis_subset() {
  Fixture fx;
  fx.ts_fut[1] = std::numeric_limits<double>::quiet_NaN();
  fx.lex_Xst[1] = 9;          // not in states
  fx.merge_stratum[1] = 5;    // out of range
  const lexis::Lexis lx(fx.args());

  // Row 1 is bad in several ways; excluding it passes.
  CHECK(throws_invalid_argument_with([&] { lexis::assert_lexis(lx); }, {"row index 1"}));
  const std::vector<int> without_1{4, 0, 3, 2};
  CHECK(does_not_throw([&] { lexis::assert_lexis(lx, df::make_subset(without_1)); }));
  CHECK(does_not_throw([&] { lexis::assert_lexis(lx, df::make_subset(2, 5)); }));

  // Row indices in messages refer to the whole Lexis, not the subset.
  const std::vector<int> with_1{3, 1};
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_lexis(lx, df::make_subset(with_1)); },
    {"`ts_fut`", "NaN", "row index 1"}));
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_lexis(lx, df::make_subset(1, 2)); },
    {"row index 1"}));

  // The subset itself must be within the Lexis.
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_lexis(lx, df::make_subset(3, 6)); },
    {"`subset`", "row index 5", "[0, 5)"}));
}

int main() {
  test_construction_and_accessors();
  test_optional_columns();
  test_constructor_checks();
  test_assert_lexis_ok();
  test_assert_lexis_types_and_values();
  test_assert_lexis_states_and_transitions();
  test_assert_lexis_strata();
  test_assert_lexis_subset();
  return report();
}

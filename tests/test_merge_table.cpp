// Unit tests for lexis::MergeTable, its typed lookup, assert_merge_table, and
// assert_lexis_and_merge_df.
//
// Build and run (from the repository root): make -C tests

#include "../lexis.hpp"
#include "../df/tests/harness.hpp"

#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using Mt = lexis::MergeTable;

template <class T>
static std::optional<std::size_t> locate(const Mt& mt, std::size_t s, std::vector<T> point) {
  return mt.visit_typed<T>([&](const auto& lookup) {
    return lookup.locate(s, std::span<const T>(point));
  });
}

template <class F>
static bool throws_out_of_range(F&& f) {
  try {
    f();
  } catch (const std::out_of_range&) {
    return true;
  } catch (...) {
    return false;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

static void test_construction_errors() {
  const std::vector<int> sex{0, 0, 1, 1};
  const std::vector<double> h{0.1, 0.2, 0.3, 0.4};
  const std::vector<double> breaks{0, 1, 2};

  CHECK(throws_invalid_argument_with(
    [&] { Mt({.value_columns = {df::Column("h", h)}}); },
    {"MergeTable:", "stratum column or a BoxSet"}));
  CHECK(throws_invalid_argument_with(
    [&] { Mt({.stratum_column = df::Column("sex", sex), .n_strata = 2}); },
    {"at least one value column"}));
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.stratum_column = df::Column("sex", sex), .n_strata = 0,
          .value_columns = {df::Column("h", h)}});
    },
    {"n_strata must be at least 1"}));
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.n_strata = 2,
          .box_set = lexis::GridBoxes({{"ts_age", df::Column("b", breaks)}}),
          .value_columns = {df::Column("h", h)}});
    },
    {"n_strata is 2", "no stratum column"}));
  const std::vector<double> sex_d{0, 0, 1, 1};
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.stratum_column = df::Column("sex", sex_d), .n_strata = 2,
          .value_columns = {df::Column("h", h)}});
    },
    {"`sex` must hold integers"}));
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.stratum_column = df::Column("h", sex), .n_strata = 2,
          .value_columns = {df::Column("h", h)}});
    },
    {"MergeTable:", "duplicate column name `h`"}));
  const std::vector<double> h3{0.1, 0.2, 0.3};
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.stratum_column = df::Column("sex", sex), .n_strata = 2,
          .value_columns = {df::Column("h", h3)}});
    },
    {"MergeTable:", "`h` has 3 rows"}));

  // Rows implied by the form.
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.box_set = lexis::GridBoxes({{"ts_age", df::Column("b", breaks)}}),
          .value_columns = {df::Column("h", h)}});
    },
    {"4 rows", "1 strata x 2 grid cells need 2 rows"}));
  const std::vector<double> lo{0, 1, 2};
  const std::vector<double> hi{1, 2, 3};
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.box_set = lexis::ListBoxes(
            {{"ts_age", df::Column("lo", lo), df::Column("hi", hi)}}),
          .value_columns = {df::Column("h", h)}});
    },
    {"4 rows", "ListBoxes has 3 boxes"}));

  // The stratum column: sorted, in range.
  const std::vector<int> unsorted{0, 1, 0, 1};
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.stratum_column = df::Column("sex", unsorted), .n_strata = 2,
          .box_set = lexis::GridBoxes({{"ts_age", df::Column("b", breaks)}}),
          .value_columns = {df::Column("h", h)}});
    },
    {"the stratum column", "`sex`", "not sorted", "row index 2"}));
  const std::vector<int> out_of_range{0, 0, 1, 2};
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.stratum_column = df::Column("sex", out_of_range), .n_strata = 2,
          .box_set = lexis::GridBoxes({{"ts_age", df::Column("b", breaks)}}),
          .value_columns = {df::Column("h", h)}});
    },
    {"value 2", "outside [0, 2)"}));

  // GridBoxes: every stratum has one row per cell.
  const std::vector<int> uneven{0, 0, 0, 1};
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.stratum_column = df::Column("sex", uneven), .n_strata = 2,
          .box_set = lexis::GridBoxes({{"ts_age", df::Column("b", breaks)}}),
          .value_columns = {df::Column("h", h)}});
    },
    {"stratum 0 has 3 rows", "one row per cell (2)"}));

  // No BoxSet: at most one row per stratum.
  CHECK(throws_invalid_argument_with(
    [&] {
      Mt({.stratum_column = df::Column("sex", sex), .n_strata = 2,
          .value_columns = {df::Column("h", h)}});
    },
    {"stratum 0 has 2 rows", "at most one row"}));
}

static void test_accessors() {
  const std::vector<int> sex{0, 0, 1, 1};
  const std::vector<double> h{0.1, 0.2, 0.3, 0.4};
  const std::vector<double> g{1, 2, 3, 4};
  const std::vector<double> breaks{0, 1, 2};
  const Mt mt({
    .stratum_column = df::Column("sex", sex),
    .n_strata = 2,
    .box_set = lexis::GridBoxes({{"ts_age", df::Column("b", breaks)}}),
    .value_columns = {df::Column("h", h), df::Column("g", g)},
  });
  CHECK(mt.n_rows() == 4);
  CHECK(mt.n_strata() == 2);
  CHECK(mt.has_stratum_column());
  CHECK(mt.stratum_column().name() == "sex");
  CHECK(mt.has_box_set());
  CHECK(mt.box_set().is_grid());
  CHECK(mt.n_value_columns() == 2);
  CHECK(mt.value_column(0).name() == "h");
  CHECK(mt.value_column("g").name() == "g");
  CHECK(throws_invalid_argument_with(
    [&] { (void)mt.value_column("sex"); }, {"no value column `sex`", "`h`", "`g`"}));
  CHECK(throws_out_of_range([&] { (void)mt.value_column(2); }));
  CHECK(mt.rows(1).begin_row() == 2 && mt.rows(1).end_row() == 4);
  CHECK(throws_out_of_range([&] { (void)mt.rows(2); }));
  CHECK(!mt.frame().column(0).is_writable());

  // Without strata or BoxSet.
  const Mt no_strata({
    .box_set = lexis::GridBoxes({{"ts_age", df::Column("b", breaks)}}),
    .value_columns = {df::Column("h", std::span<const double>(h).first(2))},
  });
  CHECK(!no_strata.has_stratum_column());
  CHECK(no_strata.n_strata() == 1);
  CHECK(no_strata.n_value_columns() == 1);
  CHECK(no_strata.value_column(0).name() == "h");
  CHECK(no_strata.rows(0).size() == 2);
  bool threw = false;
  try {
    (void)no_strata.stratum_column();
  } catch (const std::logic_error&) {
    threw = true;
  }
  CHECK(threw);

  const std::vector<int> one{0, 2};
  const Mt no_boxes({
    .stratum_column = df::Column("sex", one),
    .n_strata = 3,
    .value_columns = {df::Column("h", std::span<const double>(h).first(2))},
  });
  CHECK(!no_boxes.has_box_set());
  threw = false;
  try {
    (void)no_boxes.box_set();
  } catch (const std::logic_error&) {
    threw = true;
  }
  CHECK(threw);
  CHECK(no_boxes.rows(0).size() == 1);
  CHECK(no_boxes.rows(1).size() == 0);
  CHECK(no_boxes.rows(2).begin_row() == 1);
}

// ---------------------------------------------------------------------------
// Lookup
// ---------------------------------------------------------------------------

static void test_lookup_strata_only() {
  // Strata 0 and 2 have rows; stratum 1 has none.
  const std::vector<int> sex{0, 2};
  const std::vector<double> h{0.1, 0.3};
  const Mt mt({
    .stratum_column = df::Column("sex", sex),
    .n_strata = 3,
    .value_columns = {df::Column("h", h)},
  });
  CHECK(locate<double>(mt, 0, {}) == 0u);
  CHECK(locate<double>(mt, 1, {}) == std::nullopt);
  CHECK(locate<double>(mt, 2, {}) == 1u);
  CHECK(locate<int>(mt, 2, {123}) == 1u);  // the point is ignored
  CHECK(throws_out_of_range([&] { (void)locate<double>(mt, 3, {}); }));
}

static void test_lookup_grid() {
  // 2 strata x (age ]0,1], ]1,2]) x (cal ]2000,2001], ]2001,2002]): 8 rows.
  const std::vector<int> sex{0, 0, 0, 0, 1, 1, 1, 1};
  const std::vector<double> h{0, 1, 2, 3, 4, 5, 6, 7};
  const std::vector<double> age{0, 1, 2};
  const std::vector<double> cal{2000, 2001, 2002};
  const Mt mt({
    .stratum_column = df::Column("sex", sex),
    .n_strata = 2,
    .box_set = lexis::GridBoxes(
      {{"ts_age", df::Column("age", age)}, {"ts_cal", df::Column("cal", cal)}}),
    .value_columns = {df::Column("h", h)},
  });
  CHECK(locate<double>(mt, 0, {0.5, 2000.5}) == 0u);
  CHECK(locate<double>(mt, 0, {0.5, 2001.5}) == 1u);
  CHECK(locate<double>(mt, 0, {1.5, 2000.5}) == 2u);
  CHECK(locate<double>(mt, 1, {1.5, 2001.5}) == 7u);
  CHECK(locate<double>(mt, 1, {1.0, 2001.0}) == 4u);  // right-inclusive
  CHECK(locate<double>(mt, 1, {0.0, 2001.0}) == std::nullopt);
  CHECK(locate<double>(mt, 1, {2.5, 2001.0}) == std::nullopt);
  CHECK(throws_out_of_range([&] { (void)locate<double>(mt, 2, {0.5, 2000.5}); }));
  CHECK(throws_invalid_argument_with(
    [&] { (void)locate<int>(mt, 0, {1, 2001}); }, {"BoxSet:", "holds double, not int"}));

  // Without strata, int time.
  const std::vector<int> days{0, 30, 60, 90};
  const std::vector<int> v{10, 20, 30};
  const Mt mt_int({
    .box_set = lexis::GridBoxes({{"ts_fut", df::Column("days", days)}}),
    .value_columns = {df::Column("v", v)},
  });
  CHECK(locate<int>(mt_int, 0, {1}) == 0u);
  CHECK(locate<int>(mt_int, 0, {30}) == 0u);
  CHECK(locate<int>(mt_int, 0, {31}) == 1u);
  CHECK(locate<int>(mt_int, 0, {90}) == 2u);
  CHECK(locate<int>(mt_int, 0, {91}) == std::nullopt);
  CHECK(locate<int>(mt_int, 0, {0}) == std::nullopt);
}

static void test_lookup_list() {
  // Stratum 0: age ]0,10], ]10,20]. Stratum 1: none. Stratum 2: age ]0,20].
  const std::vector<int> sex{0, 0, 2};
  const std::vector<double> lo{0, 10, 0};
  const std::vector<double> hi{10, 20, 20};
  const std::vector<double> h{0.1, 0.2, 0.3};
  const Mt mt({
    .stratum_column = df::Column("sex", sex),
    .n_strata = 3,
    .box_set = lexis::ListBoxes({{"ts_age", df::Column("lo", lo), df::Column("hi", hi)}}),
    .value_columns = {df::Column("h", h)},
  });
  CHECK(locate<double>(mt, 0, {5}) == 0u);
  CHECK(locate<double>(mt, 0, {15}) == 1u);
  CHECK(locate<double>(mt, 0, {25}) == std::nullopt);
  CHECK(locate<double>(mt, 1, {5}) == std::nullopt);
  // Stratum 2's box overlaps stratum 0's, but only stratum 2's rows are
  // searched.
  CHECK(locate<double>(mt, 2, {5}) == 2u);
  CHECK(locate<double>(mt, 2, {15}) == 2u);

  // The lookup exposes the stratum rows and the typed boxes.
  mt.visit_typed<double>([&](const auto& lookup) {
    CHECK(lookup.n_strata() == 3);
    CHECK(lookup.rows(2).begin_row() == 2 && lookup.rows(2).size() == 1);
    // Walk a record through stratum 0's boxes only.
    using B = std::remove_cvref_t<decltype(lookup.boxes())>;
    CHECK((std::same_as<B, lexis::ListBoxesOf<double>>));
    if constexpr (std::same_as<B, lexis::ListBoxesOf<double>>) {
      std::vector<std::size_t> boxes;
      const std::vector<double> entry{8.0};
      lookup.boxes().walk(lookup.rows(0), std::span<const double>(entry), 5.0,
                          [&](std::size_t b, double, double) { boxes.push_back(b); });
      CHECK((boxes == std::vector<std::size_t>{0, 1}));
    }
  });

  // Overlap within a stratum: locate reports it.
  const std::vector<int> one_stratum{0, 0, 0};
  const Mt overlapping({
    .stratum_column = df::Column("sex", one_stratum),
    .n_strata = 1,
    .box_set = lexis::ListBoxes({{"ts_age", df::Column("lo", lo), df::Column("hi", hi)}}),
    .value_columns = {df::Column("h", h)},
  });
  CHECK(throws_invalid_argument_with(
    [&] { (void)locate<double>(overlapping, 0, {5}); }, {"several boxes (0 and 2)"}));
}

// ---------------------------------------------------------------------------
// assert_merge_table
// ---------------------------------------------------------------------------

static void test_assert_merge_table() {
  const std::vector<int> sex{0, 0, 1, 1};
  const std::vector<double> lo{0, 10, 0, 5};
  const std::vector<double> hi{10, 20, 10, 15};
  const std::vector<double> h{0.1, 0.2, 0.3, 0.4};
  const auto list_mt = [&](const std::vector<double>& values) {
    return Mt({
      .stratum_column = df::Column("sex", sex),
      .n_strata = 2,
      .box_set = lexis::ListBoxes({{"ts_age", df::Column("lo", lo), df::Column("hi", hi)}}),
      .value_columns = {df::Column("h", values)},
    });
  };

  // Stratum 1's boxes ]0,10] and ]5,15] overlap.
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_merge_table(list_mt(h)); },
    {"MergeTable:", "boxes 2 and 3", "of stratum 1", "overlap"}));

  // Overlap across strata is fine; adjacent boxes ]0,10], ]10,20] too.
  const std::vector<double> hi_ok{10, 20, 5, 15};
  const Mt ok({
    .stratum_column = df::Column("sex", sex),
    .n_strata = 2,
    .box_set = lexis::ListBoxes({{"ts_age", df::Column("lo", lo), df::Column("hi", hi_ok)}}),
    .value_columns = {df::Column("h", h)},
  });
  CHECK(does_not_throw([&] { lexis::assert_merge_table(ok); }));

  // Two dimensions: overlapping on one dimension only is not an overlap.
  const std::vector<int> lo_a{0, 0};
  const std::vector<int> hi_a{10, 10};
  const std::vector<int> lo_c{2000, 2001};
  const std::vector<int> hi_c{2001, 2002};
  const std::vector<int> iv{1, 2};
  const Mt two_d({
    .box_set = lexis::ListBoxes({{"ts_age", df::Column("lo", lo_a), df::Column("hi", hi_a)},
                                 {"ts_cal", df::Column("clo", lo_c), df::Column("chi", hi_c)}}),
    .value_columns = {df::Column("v", iv)},
  });
  CHECK(does_not_throw([&] { lexis::assert_merge_table(two_d); }));
  const std::vector<int> hi_c2{2002, 2002};
  const Mt two_d_overlap({
    .box_set = lexis::ListBoxes({{"ts_age", df::Column("lo", lo_a), df::Column("hi", hi_a)},
                                 {"ts_cal", df::Column("clo", lo_c), df::Column("chi", hi_c2)}}),
    .value_columns = {df::Column("v", iv)},
  });
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_merge_table(two_d_overlap); }, {"boxes 0 and 1 (0-based rows) overlap"}));

  // Value columns: no NaN or infinite values.
  const std::vector<double> nan_h{0.1, std::numeric_limits<double>::quiet_NaN(), 0.3, 0.4};
  const Mt nan_mt({
    .stratum_column = df::Column("sex", sex),
    .n_strata = 2,
    .box_set = lexis::ListBoxes({{"ts_age", df::Column("lo", lo), df::Column("hi", hi_ok)}}),
    .value_columns = {df::Column("h", nan_h)},
  });
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_merge_table(nan_mt); }, {"MergeTable:", "`h`", "row index 1"}));

  // The BoxSet passes assert_box_set.
  const std::vector<double> bad_breaks{0, 2, 1};
  const std::vector<double> h2{0.1, 0.2};
  const Mt bad_grid({
    .box_set = lexis::GridBoxes({{"ts_age", df::Column("b", bad_breaks)}}),
    .value_columns = {df::Column("h", h2)},
  });
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_merge_table(bad_grid); }, {"BoxSet:", "not strictly increasing"}));

  // Strata only.
  const std::vector<int> s1{0, 1};
  const Mt strata_only({
    .stratum_column = df::Column("sex", s1),
    .n_strata = 2,
    .value_columns = {df::Column("h", h2)},
  });
  CHECK(does_not_throw([&] { lexis::assert_merge_table(strata_only); }));
}

// ---------------------------------------------------------------------------
// assert_lexis_and_merge_df
// ---------------------------------------------------------------------------

static void test_assert_lexis_and_merge_df() {
  const std::vector<double> ts_fut{0.0, 0.0, 0.0};
  const std::vector<double> ts_age{50.0, 60.0, 70.0};
  const std::vector<double> dur{1.0, 1.0, 1.0};
  const std::vector<int> cst{0, 0, 0};
  const std::vector<int> xst{0, 1, 0};
  const std::vector<int> states{0, 1};
  const std::vector<int> from{0};
  const std::vector<int> to{1};
  const std::vector<int> merge_strata{0, 2, 1};
  const auto make_lexis = [&](bool with_strata, std::size_t n) {
    lexis::Lexis::Args a{
      .time_scales = {df::Column("ts_fut", ts_fut), df::Column("ts_age", ts_age)},
      .lex_dur = df::Column("lex.dur", dur),
      .lex_Cst = df::Column("lex.Cst", cst),
      .lex_Xst = df::Column("lex.Xst", xst),
      .states = df::Column("states", states),
      .transitions_from = df::Column("from", from),
      .transitions_to = df::Column("to", to),
    };
    if (with_strata) {
      a.merge_index_column = df::Column("mi", merge_strata);
      a.n_merge_strata = n;
    }
    return lexis::Lexis(std::move(a));
  };
  const auto lx = make_lexis(true, 3);
  const auto lx_no_strata = make_lexis(false, 0);

  // Strata 0 and 2 only.
  const std::vector<int> sex{0, 2};
  const std::vector<double> lo{0, 0};
  const std::vector<double> hi{100, 100};
  const std::vector<double> h{0.1, 0.2};
  const Mt mt({
    .stratum_column = df::Column("sex", sex),
    .n_strata = 3,
    .box_set = lexis::ListBoxes({{"ts_age", df::Column("lo", lo), df::Column("hi", hi)}}),
    .value_columns = {df::Column("h", h)},
  });

  // Record 2 has merge stratum 1, which has no rows.
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_lexis_and_merge_df(lx, mt); },
    {"Lexis and MergeTable:", "row index 2", "merge stratum 1", "`mi`", "no rows"}));
  // ... unless the subset excludes it.
  CHECK(does_not_throw([&] {
    lexis::assert_lexis_and_merge_df(lx, mt, df::Subset(0, 2));
  }));
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_lexis_and_merge_df(lx, mt, df::Subset(0, 4)); }, {"subset"}));

  // n_merge_strata must equal n_strata.
  const auto lx2 = make_lexis(true, 4);
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_lexis_and_merge_df(lx2, mt, df::Subset(0, 2)); },
    {"n_merge_strata = 4", "n_strata = 3"}));

  // A stratum column on one side only.
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_lexis_and_merge_df(lx_no_strata, mt); },
    {"stratum column (`sex`)", "no merge_index_column"}));
  const std::vector<double> breaks{0, 100};
  const std::vector<double> h1{0.1};
  const Mt grid_no_strata({
    .box_set = lexis::GridBoxes({{"ts_age", df::Column("b", breaks)}}),
    .value_columns = {df::Column("h", h1)},
  });
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_lexis_and_merge_df(lx, grid_no_strata); },
    {"merge_index_column (`mi`)", "no stratum column"}));
  CHECK(does_not_throw([&] { lexis::assert_lexis_and_merge_df(lx_no_strata, grid_no_strata); }));

  // Time scales: names and types.
  const Mt wrong_ts({
    .box_set = lexis::GridBoxes({{"ts_cal", df::Column("b", breaks)}}),
    .value_columns = {df::Column("h", h1)},
  });
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_lexis_and_merge_df(lx_no_strata, wrong_ts); },
    {"`ts_cal` is not a time scale"}));
  const std::vector<int> int_breaks{0, 100};
  const Mt wrong_type({
    .box_set = lexis::GridBoxes({{"ts_age", df::Column("b", int_breaks)}}),
    .value_columns = {df::Column("h", h1)},
  });
  CHECK(throws_invalid_argument_with(
    [&] { lexis::assert_lexis_and_merge_df(lx_no_strata, wrong_type); },
    {"bounds hold int", "`ts_age` holds double"}));

  // Strata only, all strata present.
  const std::vector<int> all{0, 1, 2};
  const std::vector<double> h3{0.1, 0.2, 0.3};
  const Mt strata_only({
    .stratum_column = df::Column("sex", all),
    .n_strata = 3,
    .value_columns = {df::Column("h", h3)},
  });
  CHECK(does_not_throw([&] { lexis::assert_lexis_and_merge_df(lx, strata_only); }));
}

int main() {
  test_construction_errors();
  test_accessors();
  test_lookup_strata_only();
  test_lookup_grid();
  test_lookup_list();
  test_assert_merge_table();
  test_assert_lexis_and_merge_df();
  return report();
}

// Unit tests for lexis::BoxSet, its forms, typed views, walking, locating,
// and the BoxSet assertions.
//
// Build and run (from the repository root): make -C tests

#include "../lexis.hpp"
#include "../df/tests/harness.hpp"

#include <cmath>
#include <limits>
#include <random>
#include <string>
#include <tuple>
#include <vector>

template <class T>
using Piece = std::tuple<std::size_t, T, T>;  // (box, u_lo, u_hi)

// Walk a record through a BoxSet and collect the pieces.
template <class T>
static std::vector<Piece<T>> walk(const lexis::BoxSet& bs, std::vector<T> entry, T dur) {
  std::vector<Piece<T>> out;
  bs.visit_typed<T>([&](const auto& b) {
    b.walk(std::span<const T>(entry), dur,
           [&](std::size_t box, T lo, T hi) { out.emplace_back(box, lo, hi); });
  });
  return out;
}

template <class T>
static std::optional<std::size_t> locate(const lexis::BoxSet& bs, std::vector<T> point) {
  return bs.visit_typed<T>([&](const auto& b) {
    return b.locate(std::span<const T>(point));
  });
}

// ---------------------------------------------------------------------------
// Construction and metadata
// ---------------------------------------------------------------------------

static void test_list_boxes() {
  // README example: ts_fut ]0, 1], ]1, 2], ..., ]4, 5].
  const std::vector<double> lo{0, 1, 2, 3, 4};
  const std::vector<double> hi{1, 2, 3, 4, 5};
  const lexis::BoxSet bs(lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}}));

  CHECK(bs.is_list() && !bs.is_grid());
  CHECK(bs.n_dims() == 1 && bs.n_boxes() == 5);
  CHECK(bs.time_scale(0) == "ts_fut");
  CHECK((bs.time_scales() == std::vector<std::string>{"ts_fut"}));
  CHECK(bs.dim_index("ts_fut") == 0u && !bs.dim_index("ts_age"));
  CHECK(bs.lo(3, 0) == 3.0 && bs.hi(3, 0) == 4.0);

  CHECK(throws_invalid_argument_with(
    [] { lexis::ListBoxes(std::vector<lexis::ListDim>{}); }, {"at least one dimension"}));
  const std::vector<double> short_hi{1, 2};
  CHECK(throws_invalid_argument_with(
    [&] { lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", short_hi)}}); },
    {"`ts_fut`", "5 lo and 2 hi"}));
  CHECK(throws_invalid_argument_with(
    [&] {
      lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)},
                        {"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}});
    },
    {"duplicate time scale `ts_fut`"}));
  CHECK(throws_invalid_argument_with(
    [&] { lexis::ListBoxes({{"", df::Column("lo", lo), df::Column("hi", hi)}}); },
    {"non-empty"}));
}

static void test_grid_boxes() {
  // ts_age ]50,51], ]51,52], ]52,53]  x  ts_cal ]2000,2001], ]2001,2002].
  const std::vector<int> age{50, 51, 52, 53};
  const std::vector<int> cal{2000, 2001, 2002};
  const lexis::GridBoxes g({{"ts_age", df::Column("age", age)},
                            {"ts_cal", df::Column("cal", cal)}});
  const lexis::BoxSet bs(g);

  CHECK(bs.is_grid());
  CHECK(bs.n_dims() == 2 && bs.n_boxes() == 6);
  CHECK(g.n_intervals(0) == 3 && g.n_intervals(1) == 2);
  // Row-major: box = age_idx * 2 + cal_idx.
  CHECK(g.stride(0) == 2 && g.stride(1) == 1);
  CHECK(g.interval_index(5, 0) == 2 && g.interval_index(5, 1) == 1);
  CHECK(bs.lo(3, 0) == 51 && bs.hi(3, 0) == 52);      // age_idx 1
  CHECK(bs.lo(3, 1) == 2001 && bs.hi(3, 1) == 2002);  // cal_idx 1

  const std::vector<int> one{50};
  CHECK(throws_invalid_argument_with(
    [&] { lexis::GridBoxes({{"ts_age", df::Column("age", one)}}); },
    {"`ts_age`", "at least two breaks"}));
  std::vector<lexis::GridDim> many;
  for (int d = 0; d < 17; ++d) {
    many.push_back({"ts" + std::to_string(d), df::Column("b", age)});
  }
  CHECK(throws_invalid_argument_with(
    [&] { lexis::GridBoxes(std::move(many)); }, {"at most 16"}));
}

static void test_to_list() {
  const std::vector<int> age{50, 51, 52, 53};
  const std::vector<int> cal{2000, 2001, 2002};
  const lexis::BoxSet grid(lexis::GridBoxes({{"ts_age", df::Column("age", age)},
                                             {"ts_cal", df::Column("cal", cal)}}));
  const auto bounds = grid.to_list<int>();
  CHECK((bounds.time_scales == std::vector<std::string>{"ts_age", "ts_cal"}));
  CHECK((bounds.lo[0] == std::vector<int>{50, 50, 51, 51, 52, 52}));
  CHECK((bounds.hi[0] == std::vector<int>{51, 51, 52, 52, 53, 53}));
  CHECK((bounds.lo[1] == std::vector<int>{2000, 2001, 2000, 2001, 2000, 2001}));
  CHECK((bounds.hi[1] == std::vector<int>{2001, 2002, 2001, 2002, 2001, 2002}));

  const lexis::BoxSet list(bounds.boxes());
  CHECK(list.is_list() && list.n_boxes() == 6);
  for (std::size_t b = 0; b < 6; ++b) {
    for (std::size_t d = 0; d < 2; ++d) {
      CHECK(list.lo(b, d) == grid.lo(b, d) && list.hi(b, d) == grid.hi(b, d));
    }
  }

  // Wrong type requested.
  CHECK(throws_invalid_argument_with(
    [&] { (void)grid.to_list<double>(); }, {"`ts_age` breaks", "holds int, not double"}));
}

// ---------------------------------------------------------------------------
// Walking
// ---------------------------------------------------------------------------

static void test_walk_one_dimension() {
  const std::vector<double> lo{0, 1, 2, 3, 4};
  const std::vector<double> hi{1, 2, 3, 4, 5};
  const std::vector<double> breaks{0, 1, 2, 3, 4, 5};
  const lexis::BoxSet list(lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}}));
  const lexis::BoxSet grid(lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}}));

  // Follow-up from ts_fut = 0 for 2.5: pieces ]0,1], ]1,2], ]2,2.5].
  const std::vector<Piece<double>> expected{{0, 0.0, 1.0}, {1, 1.0, 2.0}, {2, 2.0, 2.5}};
  CHECK(walk<double>(list, {0.0}, 2.5) == expected);
  CHECK(walk<double>(grid, {0.0}, 2.5) == expected);

  // The exit is in the box whose piece ends at u == dur.
  const auto pieces = walk<double>(grid, {0.0}, 2.5);
  CHECK(std::get<2>(pieces.back()) == 2.5 && std::get<0>(pieces.back()) == 2);

  // Right-inclusive: exiting exactly at 2.0 belongs to ]1, 2], not ]2, 3].
  const std::vector<Piece<double>> to_two{{0, 0.0, 1.0}, {1, 1.0, 2.0}};
  CHECK(walk<double>(list, {0.0}, 2.0) == to_two);
  CHECK(walk<double>(grid, {0.0}, 2.0) == to_two);

  // Entering mid-box: ts_fut = 1.5 for 1.0 -> ]1.5,2] then ]2,2.5] (u: 0..0.5..1).
  const std::vector<Piece<double>> mid{{1, 0.0, 0.5}, {2, 0.5, 1.0}};
  CHECK(walk<double>(list, {1.5}, 1.0) == mid);
  CHECK(walk<double>(grid, {1.5}, 1.0) == mid);

  // Starting before the boxes: ts_fut = -2 for 3 -> only ]0, 1] (u 2..3).
  const std::vector<Piece<double>> before{{0, 2.0, 3.0}};
  CHECK(walk<double>(list, {-2.0}, 3.0) == before);
  CHECK(walk<double>(grid, {-2.0}, 3.0) == before);

  // Ending before / starting after the boxes: no pieces.
  CHECK(walk<double>(list, {-2.0}, 2.0).empty());
  CHECK(walk<double>(grid, {-2.0}, 2.0).empty());
  CHECK(walk<double>(list, {5.0}, 1.0).empty());
  CHECK(walk<double>(grid, {5.0}, 1.0).empty());

  // Running past the end: truncated at the last break.
  const std::vector<Piece<double>> past{{4, 0.0, 0.5}};
  CHECK(walk<double>(list, {4.5}, 3.0) == past);
  CHECK(walk<double>(grid, {4.5}, 3.0) == past);
}

static void test_walk_two_dimensions() {
  // README example: ts_fut = 0, ts_age = 50.5, lex.dur = 2.5 through a grid
  // ts_fut {0,1,2,3} x ts_age {50,51,52,53,54}.
  const std::vector<double> fut{0, 1, 2, 3};
  const std::vector<double> age{50, 51, 52, 53, 54};
  const lexis::BoxSet grid(lexis::GridBoxes({{"ts_fut", df::Column("f", fut)},
                                             {"ts_age", df::Column("a", age)}}));
  const auto bounds = grid.to_list<double>();
  const lexis::BoxSet list(bounds.boxes());

  // Crossings: age 51 at u=0.5, fut 1 at u=1, age 52 at u=1.5, fut 2 at u=2.
  // box = fut_idx * 4 + age_idx.
  const std::vector<Piece<double>> expected{
    {0 * 4 + 0, 0.0, 0.5}, {0 * 4 + 1, 0.5, 1.0}, {1 * 4 + 1, 1.0, 1.5},
    {1 * 4 + 2, 1.5, 2.0}, {2 * 4 + 2, 2.0, 2.5}};
  CHECK(walk<double>(grid, {0.0, 50.5}, 2.5) == expected);
  // The list form visits the same boxes in box id order (already sorted here).
  CHECK(walk<double>(list, {0.0, 50.5}, 2.5) == expected);

  // Crossing two breaks at once (a corner): fut 1 and age 51 both at u = 1.
  const std::vector<Piece<double>> corner{{0, 0.0, 1.0}, {5, 1.0, 1.5}};
  CHECK(walk<double>(grid, {0.0, 50.0}, 1.5) == corner);
  CHECK(walk<double>(list, {0.0, 50.0}, 1.5) == corner);

  // Entering the grid late on one dimension: age 49 -> enters at u = 1.
  const std::vector<Piece<double>> late{{1 * 4 + 0, 1.0, 1.5}};
  CHECK(walk<double>(grid, {0.0, 49.0}, 1.5) == late);
  CHECK(walk<double>(list, {0.0, 49.0}, 1.5) == late);

  // Leaving the grid on one dimension: age 53.5 -> leaves at u = 0.5.
  const std::vector<Piece<double>> leave{{0 * 4 + 3, 0.0, 0.5}};
  CHECK(walk<double>(grid, {0.0, 53.5}, 3.0) == leave);
  CHECK(walk<double>(list, {0.0, 53.5}, 3.0) == leave);
}

static void test_walk_list_overlaps_and_gaps() {
  // ]0,1], ]0,5] overlap; ]3,4] leaves a gap ]1,3] for the first box.
  const std::vector<int> lo{0, 0, 3};
  const std::vector<int> hi{1, 5, 4};
  const lexis::BoxSet bs(lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}}));
  const std::vector<Piece<int>> expected{{0, 0, 1}, {1, 0, 4}, {2, 3, 4}};
  CHECK(walk<int>(bs, {0}, 4) == expected);
}

// A grid and its to_list() give identical pieces (as sets), also in floating
// point, for random grids and records.
template <class T>
static void test_walk_grid_equals_list_random(unsigned seed) {
  std::mt19937 rng(seed);
  int mismatches = 0;
  for (int trial = 0; trial < 300; ++trial) {
    const std::size_t nd = 1 + rng() % 3;
    std::vector<std::vector<T>> breaks(nd);
    std::vector<lexis::GridDim> dims;
    for (std::size_t d = 0; d < nd; ++d) {
      T x = static_cast<T>(static_cast<int>(rng() % 5));
      const std::size_t nb = 2 + rng() % 5;
      for (std::size_t i = 0; i < nb; ++i) {
        breaks[d].push_back(x);
        if constexpr (std::same_as<T, double>) {
          x += 0.1 + std::uniform_real_distribution<double>(0.0, 1.5)(rng);
        } else {
          x += static_cast<T>(1 + rng() % 4);
        }
      }
    }
    for (std::size_t d = 0; d < nd; ++d) {
      dims.push_back({"ts" + std::to_string(d), df::Column("b", breaks[d])});
    }
    const lexis::BoxSet grid(lexis::GridBoxes(std::move(dims)));
    const auto bounds = grid.to_list<T>();
    const lexis::BoxSet list(bounds.boxes());

    for (int r = 0; r < 20; ++r) {
      std::vector<T> entry(nd);
      T dur;
      if constexpr (std::same_as<T, double>) {
        std::uniform_real_distribution<double> u(-2.0, 10.0);
        for (auto& e : entry) e = u(rng);
        dur = std::uniform_real_distribution<double>(0.01, 8.0)(rng);
      } else {
        for (auto& e : entry) e = static_cast<T>(static_cast<int>(rng() % 14) - 2);
        dur = static_cast<T>(1 + rng() % 8);
      }
      auto pg = walk<T>(grid, entry, dur);
      auto pl = walk<T>(list, entry, dur);
      std::sort(pg.begin(), pg.end());
      std::sort(pl.begin(), pl.end());
      if (pg != pl) {
        ++mismatches;
      }
      // The pieces tile the part of ]0, dur] inside the grid without gaps:
      // consecutive grid pieces (in time order) meet exactly.
      auto pt = walk<T>(grid, entry, dur);
      for (std::size_t k = 1; k < pt.size(); ++k) {
        if (std::get<1>(pt[k]) != std::get<2>(pt[k - 1])) {
          ++mismatches;
        }
      }
    }
  }
  CHECK(mismatches == 0);
}

// ---------------------------------------------------------------------------
// Locating points
// ---------------------------------------------------------------------------

static void test_locate() {
  const std::vector<double> age{50, 51, 52, 53};
  const std::vector<double> cal{2000, 2001, 2002};
  const lexis::BoxSet grid(lexis::GridBoxes({{"ts_age", df::Column("a", age)},
                                             {"ts_cal", df::Column("c", cal)}}));
  const auto bounds = grid.to_list<double>();
  const lexis::BoxSet list(bounds.boxes());

  for (const lexis::BoxSet* bs : {&grid, &list}) {
    CHECK(locate<double>(*bs, {50.5, 2000.5}) == 0u);
    CHECK(locate<double>(*bs, {52.5, 2001.5}) == 5u);
    // Right-inclusive: the upper limit belongs to the box, the lower does not.
    CHECK(locate<double>(*bs, {51.0, 2001.0}) == 0u);
    CHECK(locate<double>(*bs, {53.0, 2002.0}) == 5u);
    CHECK(!locate<double>(*bs, {50.0, 2000.5}));
    // Outside.
    CHECK(!locate<double>(*bs, {53.5, 2000.5}));
    CHECK(!locate<double>(*bs, {51.5, 1999.0}));
  }

  // Overlapping list boxes: ambiguous points are an error for locate().
  const std::vector<int> lo{0, 0};
  const std::vector<int> hi{1, 5};
  const lexis::BoxSet overlap(lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}}));
  CHECK(locate<int>(overlap, {3}) == 1u);
  CHECK(throws_invalid_argument_with(
    [&] { (void)locate<int>(overlap, {1}); }, {"several boxes (0 and 1)"}));
  std::vector<std::size_t> all;
  overlap.visit_typed<int>([&](const auto& b) {
    const std::vector<int> p{1};
    b.for_each_containing(std::span<const int>(p), [&](std::size_t box) { all.push_back(box); });
  });
  CHECK((all == std::vector<std::size_t>{0, 1}));
}

static void test_visit_typed_mismatch() {
  const std::vector<int> breaks{0, 1, 2};
  const lexis::BoxSet bs(lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}}));
  CHECK(throws_invalid_argument_with(
    [&] { (void)walk<double>(bs, {0.0}, 1.0); },
    {"`ts_fut` breaks", "holds int, not double"}));
  CHECK(walk<int>(bs, {0}, 2).size() == 2);
}

// ---------------------------------------------------------------------------
// Assertions
// ---------------------------------------------------------------------------

static void test_assert_box_set() {
  {
    const std::vector<double> lo{0, 1};
    const std::vector<double> hi{1, 2};
    const std::vector<double> breaks{0, 1, 2};
    CHECK(does_not_throw([&] {
      lexis::assert_box_set(lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}}));
      lexis::assert_box_set(lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}}));
    }));
  }
  {
    // Mixed data types.
    const std::vector<double> lo{0, 1};
    const std::vector<int> hi{1, 2};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_box_set(lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}})); },
      {"`ts_fut` hi holds int", "same data type"}));
    const std::vector<double> fut{0, 1};
    const std::vector<int> age{50, 51};
    CHECK(throws_invalid_argument_with(
      [&] {
        lexis::assert_box_set(lexis::GridBoxes({{"ts_fut", df::Column("f", fut)},
                                                {"ts_age", df::Column("a", age)}}));
      },
      {"`ts_age` breaks holds int"}));
  }
  {
    // NaN and infinity.
    const std::vector<double> lo{0, std::numeric_limits<double>::quiet_NaN()};
    const std::vector<double> hi{1, 2};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_box_set(lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}})); },
      {"`ts_fut` lo", "NaN", "index 1"}));
    const std::vector<double> breaks{0, 1, std::numeric_limits<double>::infinity()};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_box_set(lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}})); },
      {"`ts_fut` breaks", "infinite", "index 2"}));
  }
  {
    // lo >= hi.
    const std::vector<int> lo{0, 2};
    const std::vector<int> hi{1, 2};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_box_set(lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}})); },
      {"`ts_fut`", "box 1", "lo (2) >= hi (2)"}));
  }
  {
    // Breaks not strictly increasing.
    const std::vector<int> breaks{0, 1, 1, 2};
    CHECK(throws_invalid_argument_with(
      [&] { lexis::assert_box_set(lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}})); },
      {"`ts_fut`", "not strictly increasing", "index 2", "1 after 1"}));
  }
}

static void test_assert_box_set_matches_lexis() {
  const std::vector<double> ts_fut{0.0, 1.0};
  const std::vector<double> ts_age{50.0, 60.0};
  const std::vector<double> dur{1.0, 1.0};
  const std::vector<int> cst{0, 0};
  const std::vector<int> xst{0, 1};
  const std::vector<int> states{0, 1};
  const std::vector<int> from{0};
  const std::vector<int> to{1};
  const lexis::Lexis lx({
    .time_scales = {df::Column("ts_fut", ts_fut), df::Column("ts_age", ts_age)},
    .lex_dur = df::Column("lex.dur", dur),
    .lex_Cst = df::Column("lex.Cst", cst),
    .lex_Xst = df::Column("lex.Xst", xst),
    .states = df::Column("states", states),
    .transitions_from = df::Column("from", from),
    .transitions_to = df::Column("to", to),
  });

  const std::vector<double> breaks{0, 1, 2};
  CHECK(does_not_throw([&] {
    lexis::assert_box_set_matches_lexis(
      lexis::GridBoxes({{"ts_age", df::Column("b", breaks)}}), lx);
  }));
  CHECK(throws_invalid_argument_with(
    [&] {
      lexis::assert_box_set_matches_lexis(
        lexis::GridBoxes({{"ts_cal", df::Column("b", breaks)}}), lx);
    },
    {"`ts_cal` is not a time scale", "`ts_fut`", "`ts_age`"}));
  const std::vector<int> int_breaks{0, 1, 2};
  CHECK(throws_invalid_argument_with(
    [&] {
      lexis::assert_box_set_matches_lexis(
        lexis::GridBoxes({{"ts_fut", df::Column("b", int_breaks)}}), lx);
    },
    {"bounds hold int", "`ts_fut` holds double"}));
}

int main() {
  test_list_boxes();
  test_grid_boxes();
  test_to_list();
  test_walk_one_dimension();
  test_walk_two_dimensions();
  test_walk_list_overlaps_and_gaps();
  test_walk_grid_equals_list_random<double>(1);
  test_walk_grid_equals_list_random<double>(2);
  test_walk_grid_equals_list_random<int>(3);
  test_locate();
  test_visit_typed_mismatch();
  test_assert_box_set();
  test_assert_box_set_matches_lexis();
  return report();
}

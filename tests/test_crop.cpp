// Unit tests for lexis::lexis_crop.
//
// Build and run (from the repository root): make -C tests

#include "../lexis.hpp"
#include "../df/tests/harness.hpp"

#include <cmath>
#include <random>
#include <string>
#include <vector>

// Writable records over ts_fut and ts_age; states {0, 1}, transition 0 -> 1.
template <class T>
struct Records {
  std::vector<T> fut;
  std::vector<T> age;
  std::vector<T> dur;
  std::vector<int> cst;
  std::vector<int> xst;
  std::vector<int> states{0, 1};
  std::vector<int> from{0};
  std::vector<int> to{1};

  lexis::Lexis lexis() {
    return lexis::Lexis({
      .time_scales = {df::Column("ts_fut", fut), df::Column("ts_age", age)},
      .lex_dur = df::Column("lex.dur", dur),
      .lex_Cst = df::Column("lex.Cst", cst),
      .lex_Xst = df::Column("lex.Xst", xst),
      .states = df::Column("states", std::as_const(states)),
      .transitions_from = df::Column("from", std::as_const(from)),
      .transitions_to = df::Column("to", std::as_const(to)),
    });
  }
};

static bool near(double a, double b) { return std::fabs(a - b) < 1e-12; }

static void test_example() {
  // The example: ts_fut = 0, lex.dur = 1, 0 -> 1, cropped to ]0.5, 0.75].
  Records<double> r{.fut = {0.0}, .age = {50.0}, .dur = {1.0}, .cst = {0}, .xst = {1}};
  auto lx = r.lexis();
  const std::vector<double> lo{0.5};
  const std::vector<double> hi{0.75};
  const lexis::BoxSet box = lexis::ListBoxes({{"ts_fut", df::Column("lo", lo), df::Column("hi", hi)}});
  CHECK(lexis::lexis_crop(lx, box) == 0);
  CHECK(near(r.fut[0], 0.5));
  CHECK(near(r.age[0], 50.5));  // not a box dimension, moved along
  CHECK(near(r.dur[0], 0.25));
  CHECK(r.cst[0] == 0);
  CHECK(r.xst[0] == 0);  // the transition no longer happens in the box
}

static void test_cases() {
  // Box ts_fut ]1, 2] as a one-cell grid.
  //   row  fut   dur   Cst Xst   -> fut   dur   Xst
  //   0    0.0   1.5   0   1        1.0   0.5   1     exit at 1.5, inside
  //   1    0.0   2.0   0   1        1.0   1.0   1     exit at 2.0 = hi, inside
  //   2    0.0   3.0   0   1        1.0   1.0   0     exit at 3.0, outside
  //   3    1.2   0.3   0   0        1.2   0.3   0     entirely inside
  //   4    0.0   1.0   0   1        0.0   0.0   0     exit at 1.0 = lo: emptied
  //   5    2.5   1.0   0   1        2.5   0.0   0     after the box: emptied
  //   6    0.0   3.0   1   1        1.0   1.0   1     no transition
  Records<double> r{
    .fut = {0.0, 0.0, 0.0, 1.2, 0.0, 2.5, 0.0},
    .age = {50, 60, 70, 80, 90, 40, 30},
    .dur = {1.5, 2.0, 3.0, 0.3, 1.0, 1.0, 3.0},
    .cst = {0, 0, 0, 0, 0, 0, 1},
    .xst = {1, 1, 1, 0, 1, 1, 1},
  };
  auto lx = r.lexis();
  const std::vector<double> breaks{1, 2};
  const lexis::BoxSet box = lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}});
  CHECK(lexis::lexis_crop(lx, box) == 2);
  const std::vector<double> fut{1.0, 1.0, 1.0, 1.2, 0.0, 2.5, 1.0};
  const std::vector<double> age{51, 61, 71, 80, 90, 40, 31};
  const std::vector<double> dur{0.5, 1.0, 1.0, 0.3, 0.0, 0.0, 1.0};
  const std::vector<int> xst{1, 1, 0, 0, 0, 0, 1};
  for (std::size_t i = 0; i < fut.size(); ++i) {
    CHECK(near(r.fut[i], fut[i]));
    CHECK(near(r.age[i], age[i]));
    CHECK(near(r.dur[i], dur[i]));
    CHECK(r.xst[i] == xst[i]);
  }
}

static void test_two_dimensions_and_subset() {
  // Box fut ]0, 10] x age ]50, 60]. Row 0 enters the box at age 50 (u = 2)
  // and leaves it at age 60 (u = 12) through the age edge. Row 1 is outside
  // the subset and not touched.
  Records<double> r{
    .fut = {0.0, 0.0}, .age = {48.0, 48.0}, .dur = {20.0, 20.0},
    .cst = {0, 0}, .xst = {1, 1},
  };
  auto lx = r.lexis();
  const std::vector<double> fut_b{0, 10};
  const std::vector<double> age_b{50, 60};
  const lexis::BoxSet box = lexis::GridBoxes(
    {{"ts_fut", df::Column("f", fut_b)}, {"ts_age", df::Column("a", age_b)}});
  const std::vector<int> rows{0};
  CHECK(lexis::lexis_crop(lx, box, df::Subset(std::span<const int>(rows))) == 0);
  CHECK(near(r.fut[0], 2.0) && near(r.age[0], 50.0));
  CHECK(near(r.dur[0], 8.0));  // fut leaves ]0, 10] at u = 10 first
  CHECK(r.xst[0] == 0);
  CHECK(near(r.fut[1], 0.0) && near(r.age[1], 48.0) && near(r.dur[1], 20.0));
  CHECK(r.xst[1] == 1);
}

static void test_int_time() {
  // Days. Box ts_fut ]30, 60].
  Records<int> r{
    .fut = {0, 40, 0}, .age = {1000, 2000, 3000}, .dur = {45, 10, 100},
    .cst = {0, 0, 0}, .xst = {1, 1, 1},
  };
  auto lx = r.lexis();
  const std::vector<int> breaks{30, 60};
  const lexis::BoxSet box = lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}});
  CHECK(lexis::lexis_crop(lx, box) == 0);
  CHECK((r.fut == std::vector<int>{30, 40, 30}));
  CHECK((r.age == std::vector<int>{1030, 2000, 3030}));
  CHECK((r.dur == std::vector<int>{15, 10, 30}));
  CHECK((r.xst == std::vector<int>{1, 1, 0}));
}

// Cropping to a box and summing equals aggregating over that box: both box
// records the same way.
static void test_matches_aggregate() {
  std::mt19937 rng(7);
  std::uniform_real_distribution<double> unif(0.0, 1.0);
  const std::size_t n = 500;
  Records<double> r;
  for (std::size_t i = 0; i < n; ++i) {
    r.fut.push_back(std::floor(unif(rng) * 4) * 0.5);
    r.age.push_back(40 + 40 * unif(rng));
    r.dur.push_back(0.1 + 6 * unif(rng));
    r.cst.push_back(0);
    r.xst.push_back(unif(rng) < 0.5 ? 1 : 0);
  }
  const std::vector<double> fut_b{1, 3};
  const std::vector<double> age_b{50, 65};
  const lexis::BoxSet box = lexis::GridBoxes(
    {{"ts_fut", df::Column("f", fut_b)}, {"ts_age", df::Column("a", age_b)}});

  // Aggregate first (cropping modifies the records).
  std::vector<double> t(1);
  std::vector<int> n01(1);
  {
    const auto lx = r.lexis();
    const df::DataFrame out({df::Column("t", t), df::Column("n_[0,1]", n01)});
    lexis::lexis_box_merge_compute_aggregate({.lexis = lx, .boxing = box, .output = out});
  }
  auto lx = r.lexis();
  const std::size_t n_emptied = lexis::lexis_crop(lx, box);
  double t_crop = 0;
  int n_crop = 0;
  std::size_t n_zero = 0;
  for (std::size_t i = 0; i < n; ++i) {
    t_crop += r.dur[i];
    n_crop += (r.cst[i] != r.xst[i]) ? 1 : 0;
    n_zero += r.dur[i] == 0.0 ? 1 : 0;
  }
  CHECK(n_emptied > 0 && n_emptied < n);
  CHECK(n_zero == n_emptied);
  CHECK(std::fabs(t_crop - t[0]) < 1e-9);
  CHECK(n_crop == n01[0]);

  // Every cropped record lies in the box.
  bool all_inside = true;
  for (std::size_t i = 0; i < n; ++i) {
    if (r.dur[i] > 0) {
      all_inside = all_inside && r.fut[i] >= 1 - 1e-12 && r.fut[i] + r.dur[i] <= 3 + 1e-12 &&
                   r.age[i] >= 50 - 1e-12 && r.age[i] + r.dur[i] <= 65 + 1e-12;
    }
  }
  CHECK(all_inside);
}

static void test_errors() {
  Records<double> r{.fut = {0.0}, .age = {50.0}, .dur = {1.0}, .cst = {0}, .xst = {1}};
  auto lx = r.lexis();
  const std::vector<double> breaks{0, 1, 2};
  CHECK(throws_invalid_argument_with(
    [&] {
      (void)lexis::lexis_crop(lx, lexis::GridBoxes({{"ts_fut", df::Column("b", breaks)}}));
    },
    {"lexis_crop:", "exactly one box", "holds 2"}));
  const std::vector<double> one{0, 1};
  CHECK(throws_invalid_argument_with(
    [&] {
      (void)lexis::lexis_crop(lx, lexis::GridBoxes({{"ts_cal", df::Column("b", one)}}));
    },
    {"lexis_crop:", "`ts_cal` of the box", "`ts_fut`"}));
  const std::vector<int> int_one{0, 1};
  CHECK(throws_invalid_argument_with(
    [&] {
      (void)lexis::lexis_crop(lx, lexis::GridBoxes({{"ts_fut", df::Column("b", int_one)}}));
    },
    {"holds int, not double"}));
  CHECK(throws_invalid_argument_with(
    [&] {
      (void)lexis::lexis_crop(lx, lexis::GridBoxes({{"ts_fut", df::Column("b", one)}}),
                              df::Subset(0, 2));
    },
    {"lexis_crop:", "subset"}));

  // Read-only columns: nothing is modified.
  const std::vector<double> const_age{50.0};
  auto ro = lexis::Lexis({
    .time_scales = {df::Column("ts_fut", r.fut), df::Column("ts_age", const_age)},
    .lex_dur = df::Column("lex.dur", r.dur),
    .lex_Cst = df::Column("lex.Cst", r.cst),
    .lex_Xst = df::Column("lex.Xst", r.xst),
    .states = df::Column("states", std::as_const(r.states)),
    .transitions_from = df::Column("from", std::as_const(r.from)),
    .transitions_to = df::Column("to", std::as_const(r.to)),
  });
  CHECK(throws_invalid_argument_with(
    [&] {
      (void)lexis::lexis_crop(ro, lexis::GridBoxes({{"ts_fut", df::Column("b", one)}}));
    },
    {"time scale (column `ts_age`) is read-only"}));
  CHECK(r.fut[0] == 0.0 && r.dur[0] == 1.0 && r.xst[0] == 1);
}

int main() {
  test_example();
  test_cases();
  test_two_dimensions_and_subset();
  test_int_time();
  test_matches_aggregate();
  test_errors();
  return report();
}

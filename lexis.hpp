// lexis.hpp: split-merge-aggregate for Lexis data, built on df.hpp.
//
// Like df.hpp, nothing in this header depends on R, Rcpp, or Python. The
// bindings translate their objects into df::Column / df::DataFrame and the
// types below.

#ifndef LEXIS_HPP
#define LEXIS_HPP

#include "df/df.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <exception>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace lexis {

// ---------------------------------------------------------------------------
// Lexis
// ---------------------------------------------------------------------------
//
// The records of a Lexis object, with the role of each column:
//   - one or more time scales (ValueColumns, all of the same data type);
//   - lex.dur (a ValueColumn of the same data type as the time scales);
//   - lex.Cst and lex.Xst (IndexColumns of state codes);
//   - optionally, merge_index_column: stratum ids for merging with merge_df,
//     in [0, n_merge_strata);
//   - optionally, aggregation_index_column: stratum ids for aggregation, in
//     [0, n_aggregation_strata). Absent means a single stratum.
// plus, not row-aligned with the records:
//   - states: the allowed state codes (an IndexColumn without duplicates);
//   - transitions: the allowed transitions, as pairs (from[k], to[k]). The
//     transition id is k. At least one transition is required.
//
// The strata columns belong to a particular call (a particular merge_df and
// aggre_by), so a Lexis is built per call.
//
// Lexis contains a df::DataFrame rather than inheriting from it, so that the
// column roles cannot be lost or bypassed (e.g. via DataFrame::add or
// DataFrame::select). Non-owning, like df::Column: the data must outlive
// the Lexis. The record columns (time scales, lex.dur, lex.Cst, lex.Xst, and
// the strata columns) keep the writability they were given: only lexis_crop
// writes to them, and it requires writable time scales, lex.dur, and
// lex.Xst. states and transitions are stored read-only.
//
// The constructor does only cheap, structural checks. The data checks (types
// match, no NaN, lex.dur >= 0, codes in states, ...) are done by the optional
// assert_lexis().

class Lexis {
public:
  // Constructor arguments, intended for designated initialisers:
  //
  //   lexis::Lexis lx({
  //     .time_scales = {df::Column("ts_fut", fut), df::Column("ts_age", age)},
  //     .lex_dur = df::Column("lex.dur", dur),
  //     ...
  //   });
  struct Args {
    std::vector<df::Column> time_scales;
    df::Column lex_dur;
    df::Column lex_Cst;
    df::Column lex_Xst;
    df::Column states;
    df::Column transitions_from;
    df::Column transitions_to;
    std::optional<df::Column> merge_index_column = std::nullopt;
    std::size_t n_merge_strata = 0;
    std::optional<df::Column> aggregation_index_column = std::nullopt;
    std::size_t n_aggregation_strata = 1;
  };

  // Throws std::invalid_argument if
  //   - there is no time scale, no state, or no transition;
  //   - column names are empty or repeated (all row-aligned columns share one
  //     df::DataFrame);
  //   - the row-aligned columns differ in length;
  //   - lex.Cst, lex.Xst, states, transitions, or a strata column does not
  //     hold integers;
  //   - transitions_from and transitions_to differ in length.
  explicit Lexis(Args args)
    : states_(args.states.as_const()),
      transitions_from_(args.transitions_from.as_const()),
      transitions_to_(args.transitions_to.as_const()),
      n_merge_strata_(args.n_merge_strata),
      n_aggregation_strata_(args.n_aggregation_strata) {
    if (args.time_scales.empty()) {
      throw std::invalid_argument("Lexis: at least one time scale is required");
    }
    if (args.states.size() == 0) {
      throw std::invalid_argument("Lexis: at least one state is required");
    }
    if (args.transitions_from.size() == 0 && args.transitions_to.size() == 0) {
      throw std::invalid_argument("Lexis: at least one transition is required");
    }

    require_integer(args.lex_Cst, "lex.Cst");
    require_integer(args.lex_Xst, "lex.Xst");
    require_integer(args.states, "states");
    require_integer(args.transitions_from, "transitions from");
    require_integer(args.transitions_to, "transitions to");
    if (args.merge_index_column) {
      require_integer(*args.merge_index_column, "merge_index_column");
    }
    if (args.aggregation_index_column) {
      require_integer(*args.aggregation_index_column, "aggregation_index_column");
    }
    if (args.transitions_from.size() != args.transitions_to.size()) {
      std::ostringstream os;
      os << "Lexis: transitions `from` has " << args.transitions_from.size()
         << " values but `to` has " << args.transitions_to.size();
      throw std::invalid_argument(os.str());
    }

    // All row-aligned columns go into one DataFrame, which checks names and
    // lengths. Record the position of each role.
    std::vector<df::Column> cols;
    for (const auto& ts : args.time_scales) {
      cols.push_back(ts);
    }
    n_time_scales_ = cols.size();
    i_dur_ = push(cols, args.lex_dur);
    i_Cst_ = push(cols, args.lex_Cst);
    i_Xst_ = push(cols, args.lex_Xst);
    if (args.merge_index_column) {
      i_merge_ = push(cols, *args.merge_index_column);
    }
    if (args.aggregation_index_column) {
      i_aggregation_ = push(cols, *args.aggregation_index_column);
    }
    try {
      frame_ = df::DataFrame(std::move(cols));
    } catch (const std::invalid_argument& e) {
      throw std::invalid_argument(std::string("Lexis: ") + e.what());
    }
  }

  // All row-aligned columns. E.g. frame().view(subset).
  const df::DataFrame& frame() const noexcept { return frame_; }

  std::size_t n_rows() const noexcept { return frame_.n_rows(); }

  // Time scales, in the order given.
  std::size_t n_time_scales() const noexcept { return n_time_scales_; }
  const df::Column& time_scale(std::size_t i) const {
    if (i >= n_time_scales_) {
      throw std::out_of_range("Lexis: time scale index out of range");
    }
    return frame_.column(i);
  }
  // The time scale named `name`. Throws std::invalid_argument listing the
  // time scales if there is none.
  const df::Column& time_scale(std::string_view name) const {
    for (std::size_t i = 0; i < n_time_scales_; ++i) {
      if (frame_.column(i).name() == name) {
        return frame_.column(i);
      }
    }
    std::ostringstream os;
    os << "Lexis has no time scale `" << name << "`; time scales:";
    for (std::size_t i = 0; i < n_time_scales_; ++i) {
      os << " `" << frame_.column(i).name() << "`";
    }
    throw std::invalid_argument(os.str());
  }
  bool has_time_scale(std::string_view name) const noexcept {
    for (std::size_t i = 0; i < n_time_scales_; ++i) {
      if (frame_.column(i).name() == name) {
        return true;
      }
    }
    return false;
  }
  std::vector<std::string> time_scale_names() const {
    std::vector<std::string> out;
    out.reserve(n_time_scales_);
    for (std::size_t i = 0; i < n_time_scales_; ++i) {
      out.push_back(frame_.column(i).name());
    }
    return out;
  }

  const df::Column& lex_dur() const noexcept { return frame_.columns()[i_dur_]; }
  const df::Column& lex_Cst() const noexcept { return frame_.columns()[i_Cst_]; }
  const df::Column& lex_Xst() const noexcept { return frame_.columns()[i_Xst_]; }

  const df::Column& states() const noexcept { return states_; }
  const df::Column& transitions_from() const noexcept { return transitions_from_; }
  const df::Column& transitions_to() const noexcept { return transitions_to_; }
  std::size_t n_transitions() const noexcept { return transitions_from_.size(); }

  bool has_merge_index_column() const noexcept { return i_merge_.has_value(); }
  // Throws std::logic_error if absent.
  const df::Column& merge_index_column() const {
    if (!i_merge_) {
      throw std::logic_error("Lexis: no merge_index_column");
    }
    return frame_.columns()[*i_merge_];
  }
  std::size_t n_merge_strata() const noexcept { return n_merge_strata_; }

  bool has_aggregation_index_column() const noexcept {
    return i_aggregation_.has_value();
  }
  // Throws std::logic_error if absent (meaning: a single stratum).
  const df::Column& aggregation_index_column() const {
    if (!i_aggregation_) {
      throw std::logic_error("Lexis: no aggregation_index_column");
    }
    return frame_.columns()[*i_aggregation_];
  }
  std::size_t n_aggregation_strata() const noexcept {
    return n_aggregation_strata_;
  }

private:
  df::DataFrame frame_;
  std::size_t n_time_scales_ = 0;
  std::size_t i_dur_ = 0;
  std::size_t i_Cst_ = 0;
  std::size_t i_Xst_ = 0;
  std::optional<std::size_t> i_merge_;
  std::optional<std::size_t> i_aggregation_;

  df::Column states_;
  df::Column transitions_from_;
  df::Column transitions_to_;
  std::size_t n_merge_strata_ = 0;
  std::size_t n_aggregation_strata_ = 1;

  static std::size_t push(std::vector<df::Column>& cols, const df::Column& c) {
    cols.push_back(c);
    return cols.size() - 1;
  }

  static void require_integer(const df::Column& c, std::string_view role) {
    if (!c.holds<int>()) {
      std::ostringstream os;
      os << "Lexis: " << role;
      if (!c.name().empty()) {
        os << " (column `" << c.name() << "`)";
      }
      os << " must hold integers";
      throw std::invalid_argument(os.str());
    }
  }
};

// ---------------------------------------------------------------------------
// assert_lexis
// ---------------------------------------------------------------------------

namespace detail {

[[noreturn]] inline void throw_lexis_error(const std::string& message) {
  throw std::invalid_argument("Lexis: " + message);
}

// Whether two Columns hold the same element type.
inline bool same_element_type(const df::Column& a, const df::Column& b) {
  return a.holds<double>() == b.holds<double>();
}

inline const char* element_type_name(const df::Column& c) {
  return c.holds<double>() ? "double" : "int";
}

// Copy an integer Column's values. Only used on small, non-row-aligned
// columns (states, transitions).
inline std::vector<int> int_values(const df::Column& c) {
  return c.visit([](auto s) {
    std::vector<int> out;
    if constexpr (df::IndexColumn<decltype(s)>) {
      out.assign(s.begin(), s.end());
    }
    return out;
  });
}

// Membership test for state codes: codes are non-negative (checked before
// use), so a bitmap over [0, max + 1) suffices.
class StateSet {
public:
  explicit StateSet(const std::vector<int>& states) {
    int max = -1;
    for (int s : states) {
      max = std::max(max, s);
    }
    member_.assign(static_cast<std::size_t>(max + 1), false);
    for (int s : states) {
      member_[static_cast<std::size_t>(s)] = true;
    }
  }
  bool contains(int s) const noexcept {
    return s >= 0 && static_cast<std::size_t>(s) < member_.size() &&
           member_[static_cast<std::size_t>(s)];
  }

private:
  std::vector<bool> member_;
};

// Call f(row) for every row selected by `subset`, dispatching once on the
// subset's form.
template <class F>
void for_each_row(const df::Subset& subset, F&& f) {
  subset.visit([&](const auto& form) {
    for (std::size_t i = 0; i < form.size(); ++i) {
      f(static_cast<std::size_t>(form[i]));
    }
  });
}

template <class T>
[[noreturn]] void throw_row_error(
  const df::Column& column,
  std::string_view problem,
  std::size_t row,
  const T& value
) {
  std::ostringstream os;
  os << "column `" << column.name() << "` contains " << problem
     << " at row index " << row << " (0-based); value: " << +value;
  throw_lexis_error(os.str());
}

// No NaN or infinite values in the selected rows.
inline void assert_finite(const df::Column& column, const df::Subset& subset) {
  column.visit([&](auto s) {
    using T = typename decltype(s)::value_type;
    if constexpr (std::floating_point<T>) {
      for_each_row(subset, [&](std::size_t row) {
        if (std::isnan(s[row])) {
          throw_row_error(column, "NaN", row, s[row]);
        }
        if (std::isinf(s[row])) {
          throw_row_error(column, "an infinite value", row, s[row]);
        }
      });
    }
  });
}

inline void assert_codes_in_states(
  const df::Column& column,
  const df::Subset& subset,
  const StateSet& states
) {
  column.visit([&](auto s) {
    for_each_row(subset, [&](std::size_t row) {
      if (!states.contains(static_cast<int>(s[row]))) {
        throw_row_error(column, "a value not in `states`", row, s[row]);
      }
    });
  });
}

inline void assert_strata_in_range(
  const df::Column& column,
  const df::Subset& subset,
  std::size_t n
) {
  column.visit([&](auto s) {
    for_each_row(subset, [&](std::size_t row) {
      if (s[row] < 0 || static_cast<std::size_t>(s[row]) >= n) {
        std::ostringstream problem;
        problem << "a stratum id outside [0, " << n << ")";
        throw_row_error(column, problem.str(), row, s[row]);
      }
    });
  });
}

} // namespace detail

// Check the data of a Lexis object. Optional: nothing calls it implicitly.
//
// Checks on the records are restricted to the rows selected by `subset`
// (default: all rows), i.e. the rows the main function will use. A Lexis may
// thus keep records which fail these checks (e.g. lex.dur == 0) as long as
// the subset excludes them. Row indices in error messages refer to the whole
// Lexis, not to positions within the subset.
//
//   - the subset selects rows within [0, n_rows);
//   - the time scales and lex.dur all have the same data type, and no
//     missing (NaN, R's NA) or infinite values;
//   - lex.dur > 0;
//   - states has no duplicates and no negative values;
//   - every value of lex.Cst and lex.Xst is in states;
//   - transitions are proper: every pair is unique, from != to, and from and
//     to are in states;
//   - every observed transition (lex.Cst != lex.Xst) is in transitions;
//   - merge_index_column, if present, is in [0, n_merge_strata);
//   - aggregation_index_column, if present, is in [0, n_aggregation_strata).
//
// Throws std::invalid_argument naming the column, the first offending row
// index (0-based), and its value.
inline void assert_lexis(const Lexis& lx, const df::Subset& subset) {
  df::assert_subset(subset, lx.n_rows(), "subset");

  // Time scales and lex.dur: one data type, no NaN or infinite values.
  const df::Column& first = lx.time_scale(std::size_t{0});
  auto check_type = [&](const df::Column& c) {
    if (!detail::same_element_type(c, first)) {
      std::ostringstream os;
      os << "column `" << c.name() << "` holds " << detail::element_type_name(c)
         << " but time scale `" << first.name() << "` holds "
         << detail::element_type_name(first)
         << "; all time scales and lex.dur must have the same data type";
      detail::throw_lexis_error(os.str());
    }
  };
  for (std::size_t i = 0; i < lx.n_time_scales(); ++i) {
    check_type(lx.time_scale(i));
    detail::assert_finite(lx.time_scale(i), subset);
  }
  check_type(lx.lex_dur());
  detail::assert_finite(lx.lex_dur(), subset);

  // lex.dur > 0.
  lx.lex_dur().visit([&](auto s) {
    detail::for_each_row(subset, [&](std::size_t row) {
      if (!(s[row] > 0)) {
        detail::throw_row_error(
          lx.lex_dur(), "a non-positive value (lex.dur must be > 0)", row, s[row]);
      }
    });
  });

  // states: no duplicates, no negative values.
  const std::vector<int> states = detail::int_values(lx.states());
  for (std::size_t k = 0; k < states.size(); ++k) {
    if (states[k] < 0) {
      std::ostringstream os;
      os << "`states` contains negative value " << states[k]
         << " at index " << k << " (0-based)";
      detail::throw_lexis_error(os.str());
    }
  }
  const int max_state = *std::max_element(states.begin(), states.end());
  df::assert_index_column(
    states, static_cast<std::size_t>(max_state) + 1, "states", {.unique = true});
  const detail::StateSet state_set(states);

  // lex.Cst and lex.Xst in states.
  detail::assert_codes_in_states(lx.lex_Cst(), subset, state_set);
  detail::assert_codes_in_states(lx.lex_Xst(), subset, state_set);

  // transitions: in states, from != to, unique pairs.
  const std::vector<int> from = detail::int_values(lx.transitions_from());
  const std::vector<int> to = detail::int_values(lx.transitions_to());
  std::vector<std::pair<int, int>> pairs;
  pairs.reserve(from.size());
  for (std::size_t k = 0; k < from.size(); ++k) {
    std::ostringstream os;
    if (!state_set.contains(from[k]) || !state_set.contains(to[k])) {
      os << "transition " << k << " (0-based) (" << from[k] << " -> " << to[k]
         << ") involves a state which is not in `states`";
      detail::throw_lexis_error(os.str());
    }
    if (from[k] == to[k]) {
      os << "transition " << k << " (0-based) (" << from[k] << " -> " << to[k]
         << ") has from == to";
      detail::throw_lexis_error(os.str());
    }
    pairs.emplace_back(from[k], to[k]);
  }
  std::vector<std::pair<int, int>> sorted_pairs = pairs;
  std::sort(sorted_pairs.begin(), sorted_pairs.end());
  const auto dup = std::adjacent_find(sorted_pairs.begin(), sorted_pairs.end());
  if (dup != sorted_pairs.end()) {
    const auto first_k = static_cast<std::size_t>(
      std::find(pairs.begin(), pairs.end(), *dup) - pairs.begin());
    const auto second_k = static_cast<std::size_t>(
      std::find(pairs.begin() + static_cast<std::ptrdiff_t>(first_k) + 1,
                pairs.end(), *dup) - pairs.begin());
    std::ostringstream os;
    os << "transition " << second_k << " (0-based) (" << dup->first << " -> "
       << dup->second << ") duplicates transition " << first_k;
    detail::throw_lexis_error(os.str());
  }

  // Every observed transition is allowed.
  lx.lex_Cst().visit([&](auto cst) {
    lx.lex_Xst().visit([&](auto xst) {
      detail::for_each_row(subset, [&](std::size_t row) {
        if (cst[row] == xst[row]) {
          return;
        }
        const std::pair<int, int> p(static_cast<int>(cst[row]),
                                    static_cast<int>(xst[row]));
        if (!std::binary_search(sorted_pairs.begin(), sorted_pairs.end(), p)) {
          std::ostringstream os;
          os << "row index " << row << " (0-based) makes the transition "
             << p.first << " -> " << p.second
             << " (lex.Cst -> lex.Xst), which is not in `transitions`";
          detail::throw_lexis_error(os.str());
        }
      });
    });
  });

  // Strata columns in range.
  if (lx.has_merge_index_column()) {
    detail::assert_strata_in_range(
      lx.merge_index_column(), subset, lx.n_merge_strata());
  }
  if (lx.has_aggregation_index_column()) {
    detail::assert_strata_in_range(
      lx.aggregation_index_column(), subset, lx.n_aggregation_strata());
  }
}

// assert_lexis over all rows.
inline void assert_lexis(const Lexis& lx) {
  assert_lexis(lx, df::full_subset(lx.n_rows()));
}

// ---------------------------------------------------------------------------
// BoxSet
// ---------------------------------------------------------------------------
//
// A set of n-dimensional boxes over named time scales, used for boxing (the
// boxes we aggregate over) and in merge_df. Every interval is right-inclusive,
// ]lo, hi]. A box is unbounded on every time scale which is not one of its
// dimensions.
//
// Two forms, held by the class BoxSet (decided at run time, like df::Subset):
//   - ListBoxes: one box per row; each dimension has a `lo` and a `hi`
//     Column. Boxes may overlap or leave gaps. Box id = row index.
//   - GridBoxes: the product of per-dimension breaks; k + 1 breaks give k
//     intervals. A partition. Box id = flattened cell index, first dimension
//     slowest (row-major).
//
// Bounds and breaks are type-erased df::Columns (double or int). For hot
// loops, BoxSet::visit_typed<T>(f) builds a typed view once (ListBoxesOf<T>
// or GridBoxesOf<T>, holding plain spans) and calls f with it.
//
// Walking a record: a record enters at point `entry` (one value per BoxSet
// dimension, in the BoxSet's dimension order) and lasts `dur`. In terms of
// u, the time since entry, the record covers u in ]0, dur], and its point on
// dimension d is entry[d] + u. walk(entry, dur, f) calls f(box, u_lo, u_hi)
// for every box the record passes through with positive length: the piece
// covers u in ]u_lo, u_hi]. The record's exit (e.g. an event) is in a box iff
// the exit point entry[k] + dur lies in ]lo_k, hi_k] on every dimension k;
// test it on the time scales, not via u_hi == dur (equivalent in exact
// arithmetic, but hi_k - entry[k] is rounded in floating point).
//
// Both forms compute u_lo = max(0, max_d(lo_d - entry[d])) and
// u_hi = min(dur, min_d(hi_d - entry[d])) with the same expressions, so a
// GridBoxes and its to_list() give identical pieces, also in floating point,
// and the pieces of adjacent boxes meet exactly.
//
// The constructors do cheap structural checks; the data checks (types match,
// no NaN or infinite values, lo < hi, increasing breaks) are done by the
// optional assert_box_set().

// The time types supported: those a df::Column can hold.
template <class T>
concept TimeType = std::same_as<T, double> || std::same_as<T, int>;

namespace detail {

[[noreturn]] inline void throw_box_set_error(const std::string& message) {
  throw std::invalid_argument("BoxSet: " + message);
}

template <class T>
constexpr const char* time_type_name() {
  return std::same_as<T, double> ? "double" : "int";
}

// The data of a Column as std::span<const T>; throws if it holds another
// element type.
template <TimeType T>
std::span<const T> span_of(const df::Column& c, std::string_view what) {
  return c.visit([&](auto s) -> std::span<const T> {
    if constexpr (std::same_as<typename decltype(s)::value_type, T>) {
      return s;
    } else {
      std::ostringstream os;
      os << what << " holds " << (c.holds<double>() ? "double" : "int")
         << ", not " << time_type_name<T>();
      throw_box_set_error(os.str());
    }
  });
}

inline double value_as_double(const df::Column& c, std::size_t i) {
  return c.visit([&](auto s) { return static_cast<double>(s[i]); });
}

inline void check_dim_names(const std::vector<std::string>& names) {
  if (names.empty()) {
    throw_box_set_error("at least one dimension is required");
  }
  for (std::size_t d = 0; d < names.size(); ++d) {
    if (names[d].empty()) {
      throw_box_set_error("time scale names must be non-empty");
    }
    for (std::size_t e = 0; e < d; ++e) {
      if (names[e] == names[d]) {
        throw_box_set_error("duplicate time scale `" + names[d] + "`");
      }
    }
  }
}

} // namespace detail

// A dimension of a ListBoxes: box b covers ]lo[b], hi[b]] on `time_scale`.
struct ListDim {
  std::string time_scale;
  df::Column lo;
  df::Column hi;
};

// A dimension of a GridBoxes: breaks b_0 < b_1 < ... < b_k give the k
// intervals ]b_i, b_{i+1}] on `time_scale`.
struct GridDim {
  std::string time_scale;
  df::Column breaks;
};

class ListBoxes {
public:
  // Throws std::invalid_argument if there is no dimension, a time scale name
  // is empty or repeated, or the lo and hi Columns differ in length.
  explicit ListBoxes(std::vector<ListDim> dims) {
    std::vector<std::string> names;
    for (const auto& d : dims) {
      names.push_back(d.time_scale);
    }
    detail::check_dim_names(names);
    n_boxes_ = dims.front().lo.size();
    for (auto& d : dims) {
      if (d.lo.size() != n_boxes_ || d.hi.size() != n_boxes_) {
        std::ostringstream os;
        os << "dimension `" << d.time_scale << "` has " << d.lo.size()
           << " lo and " << d.hi.size() << " hi values; expected " << n_boxes_;
        detail::throw_box_set_error(os.str());
      }
      dims_.push_back({std::move(d.time_scale), d.lo.as_const(), d.hi.as_const()});
    }
  }

  std::size_t n_dims() const noexcept { return dims_.size(); }
  std::size_t n_boxes() const noexcept { return n_boxes_; }
  const std::string& time_scale(std::size_t d) const { return dims_.at(d).time_scale; }
  const std::vector<ListDim>& dims() const noexcept { return dims_; }

  // Bounds as double, for messages and output. Use ListBoxesOf<T> in loops.
  double lo(std::size_t box, std::size_t d) const {
    return detail::value_as_double(dims_.at(d).lo, box);
  }
  double hi(std::size_t box, std::size_t d) const {
    return detail::value_as_double(dims_.at(d).hi, box);
  }

private:
  std::vector<ListDim> dims_;
  std::size_t n_boxes_ = 0;
};

class GridBoxes {
public:
  // At most this many dimensions (walking uses fixed-size scratch space).
  static constexpr std::size_t max_dims = 16;

  // Throws std::invalid_argument if there is no dimension or more than
  // max_dims, a time scale name is empty or repeated, or a breaks Column has
  // fewer than two values.
  explicit GridBoxes(std::vector<GridDim> dims) {
    std::vector<std::string> names;
    for (const auto& d : dims) {
      names.push_back(d.time_scale);
    }
    detail::check_dim_names(names);
    if (dims.size() > max_dims) {
      std::ostringstream os;
      os << "a GridBoxes has at most " << max_dims << " dimensions; got "
         << dims.size();
      detail::throw_box_set_error(os.str());
    }
    for (auto& d : dims) {
      if (d.breaks.size() < 2) {
        detail::throw_box_set_error(
          "dimension `" + d.time_scale + "` needs at least two breaks");
      }
      n_intervals_.push_back(d.breaks.size() - 1);
      dims_.push_back({std::move(d.time_scale), d.breaks.as_const()});
    }
    // Row-major strides: the last dimension varies fastest.
    strides_.assign(dims_.size(), 1);
    for (std::size_t d = dims_.size() - 1; d > 0; --d) {
      strides_[d - 1] = strides_[d] * n_intervals_[d];
    }
    n_boxes_ = strides_[0] * n_intervals_[0];
  }

  std::size_t n_dims() const noexcept { return dims_.size(); }
  std::size_t n_boxes() const noexcept { return n_boxes_; }
  const std::string& time_scale(std::size_t d) const { return dims_.at(d).time_scale; }
  const std::vector<GridDim>& dims() const noexcept { return dims_; }

  // The number of intervals (breaks - 1) on dimension d.
  std::size_t n_intervals(std::size_t d) const { return n_intervals_.at(d); }
  std::size_t stride(std::size_t d) const { return strides_.at(d); }

  // The interval index of `box` on dimension d.
  std::size_t interval_index(std::size_t box, std::size_t d) const {
    return (box / strides_.at(d)) % n_intervals_.at(d);
  }

  double lo(std::size_t box, std::size_t d) const {
    return detail::value_as_double(dims_.at(d).breaks, interval_index(box, d));
  }
  double hi(std::size_t box, std::size_t d) const {
    return detail::value_as_double(dims_.at(d).breaks, interval_index(box, d) + 1);
  }

private:
  std::vector<GridDim> dims_;
  std::vector<std::size_t> n_intervals_;
  std::vector<std::size_t> strides_;
  std::size_t n_boxes_ = 0;
};

// Owning list-form bounds, e.g. from BoxSet::to_list(). boxes() gives a
// (non-owning) ListBoxes over them; this object must outlive it.
template <TimeType T>
struct ListBounds {
  std::vector<std::string> time_scales;
  std::vector<std::vector<T>> lo;  // lo[d][box]
  std::vector<std::vector<T>> hi;  // hi[d][box]

  ListBoxes boxes() const& {
    std::vector<ListDim> dims;
    for (std::size_t d = 0; d < time_scales.size(); ++d) {
      dims.push_back({time_scales[d],
                      df::Column(time_scales[d] + "_start", lo[d]),
                      df::Column(time_scales[d] + "_stop", hi[d])});
    }
    return ListBoxes(std::move(dims));
  }
  ListBoxes boxes() const&& = delete;
};

// Typed view of a ListBoxes. Non-owning; built once per call, used in loops.
template <TimeType T>
class ListBoxesOf {
public:
  // Throws std::invalid_argument if a bound does not hold T.
  explicit ListBoxesOf(const ListBoxes& boxes) : n_boxes_(boxes.n_boxes()) {
    for (const auto& d : boxes.dims()) {
      lo_.push_back(detail::span_of<T>(d.lo, "dimension `" + d.time_scale + "` lo"));
      hi_.push_back(detail::span_of<T>(d.hi, "dimension `" + d.time_scale + "` hi"));
    }
  }

  std::size_t n_dims() const noexcept { return lo_.size(); }
  std::size_t n_boxes() const noexcept { return n_boxes_; }
  T lo(std::size_t box, std::size_t d) const { return lo_[d][box]; }
  T hi(std::size_t box, std::size_t d) const { return hi_[d][box]; }

  // Call f(box, u_lo, u_hi) for every box the record passes through, in box
  // id order. O(n_boxes * n_dims). See the BoxSet comment for the meaning.
  template <class F>
  void walk(std::span<const T> entry, T dur, F&& f) const {
    walk(df::RangeSubset(0, n_boxes_), entry, dur, std::forward<F>(f));
  }
  // As above, restricted to the boxes in `boxes` (e.g. one stratum's rows of
  // a MergeTable). The range must lie within [0, n_boxes).
  template <class F>
  void walk(df::RangeSubset boxes, std::span<const T> entry, T dur, F&& f) const {
    const std::size_t nd = n_dims();
    for (std::size_t b = boxes.begin_row(); b < boxes.end_row(); ++b) {
      T u_lo = T(0);
      T u_hi = dur;
      for (std::size_t d = 0; d < nd && u_lo < u_hi; ++d) {
        u_lo = std::max(u_lo, static_cast<T>(lo_[d][b] - entry[d]));
        u_hi = std::min(u_hi, static_cast<T>(hi_[d][b] - entry[d]));
      }
      if (u_lo < u_hi) {
        f(b, u_lo, u_hi);
      }
    }
  }

  // Call f(box) for every box containing `point`, in box id order.
  template <class F>
  void for_each_containing(std::span<const T> point, F&& f) const {
    for_each_containing(df::RangeSubset(0, n_boxes_), point, std::forward<F>(f));
  }
  template <class F>
  void for_each_containing(df::RangeSubset boxes, std::span<const T> point, F&& f) const {
    const std::size_t nd = n_dims();
    for (std::size_t b = boxes.begin_row(); b < boxes.end_row(); ++b) {
      bool inside = true;
      for (std::size_t d = 0; d < nd && inside; ++d) {
        inside = lo_[d][b] < point[d] && point[d] <= hi_[d][b];
      }
      if (inside) {
        f(b);
      }
    }
  }

  // The box containing `point`, or nullopt if none. Throws
  // std::invalid_argument if several boxes contain it.
  std::optional<std::size_t> locate(std::span<const T> point) const {
    return locate(df::RangeSubset(0, n_boxes_), point);
  }
  std::optional<std::size_t> locate(df::RangeSubset boxes, std::span<const T> point) const {
    std::optional<std::size_t> found;
    for_each_containing(boxes, point, [&](std::size_t b) {
      if (found) {
        std::ostringstream os;
        os << "point is contained in several boxes (" << *found << " and " << b
           << "); a unique box was required";
        detail::throw_box_set_error(os.str());
      }
      found = b;
    });
    return found;
  }

private:
  std::vector<std::span<const T>> lo_;
  std::vector<std::span<const T>> hi_;
  std::size_t n_boxes_;
};

// Typed view of a GridBoxes. Non-owning; built once per call, used in loops.
template <TimeType T>
class GridBoxesOf {
public:
  // Throws std::invalid_argument if breaks do not hold T.
  explicit GridBoxesOf(const GridBoxes& boxes) : grid_(&boxes) {
    for (const auto& d : boxes.dims()) {
      breaks_.push_back(
        detail::span_of<T>(d.breaks, "dimension `" + d.time_scale + "` breaks"));
    }
  }

  std::size_t n_dims() const noexcept { return breaks_.size(); }
  std::size_t n_boxes() const noexcept { return grid_->n_boxes(); }
  T lo(std::size_t box, std::size_t d) const {
    return breaks_[d][grid_->interval_index(box, d)];
  }
  T hi(std::size_t box, std::size_t d) const {
    return breaks_[d][grid_->interval_index(box, d) + 1];
  }

  // Call f(box, u_lo, u_hi) for every cell the record passes through, in
  // time order. O(d log k) to find the first cell, O(d) per cell crossed.
  template <class F>
  void walk(std::span<const T> entry, T dur, F&& f) const {
    const std::size_t nd = n_dims();

    // The record can only be inside the grid once it has reached the first
    // break on every dimension.
    T u = T(0);
    for (std::size_t d = 0; d < nd; ++d) {
      u = std::max(u, static_cast<T>(breaks_[d].front() - entry[d]));
    }
    if (!(u < dur)) {
      return;
    }

    // The cell just after u: on each dimension the last interval whose lower
    // break satisfies b - entry <= u.
    std::array<std::size_t, GridBoxes::max_dims> idx{};
    for (std::size_t d = 0; d < nd; ++d) {
      const auto& b = breaks_[d];
      const auto it = std::partition_point(b.begin(), b.end(), [&](T x) {
        return static_cast<T>(x - entry[d]) <= u;
      });
      const auto n_le = static_cast<std::size_t>(it - b.begin());  // >= 1
      if (n_le >= b.size()) {
        return;  // past the last break on d; the record never comes back
      }
      idx[d] = n_le - 1;
    }

    for (;;) {
      T u_lo = T(0);
      T u_hi = dur;
      std::size_t box = 0;
      for (std::size_t d = 0; d < nd; ++d) {
        u_lo = std::max(u_lo, static_cast<T>(breaks_[d][idx[d]] - entry[d]));
        u_hi = std::min(u_hi, static_cast<T>(breaks_[d][idx[d] + 1] - entry[d]));
        box += idx[d] * grid_->stride(d);
      }
      if (u_lo < u_hi) {
        f(box, u_lo, u_hi);
      }
      if (!(u_hi < dur)) {
        return;
      }
      // Step into the next cell on every dimension whose upper break was
      // reached at u_hi.
      for (std::size_t d = 0; d < nd; ++d) {
        if (static_cast<T>(breaks_[d][idx[d] + 1] - entry[d]) == u_hi) {
          if (++idx[d] + 1 >= breaks_[d].size()) {
            return;  // left the grid
          }
        }
      }
    }
  }

  // The cell containing `point`, or nullopt if it is outside the grid.
  // O(d log k).
  std::optional<std::size_t> locate(std::span<const T> point) const {
    std::size_t box = 0;
    for (std::size_t d = 0; d < n_dims(); ++d) {
      const auto& b = breaks_[d];
      // First break >= point: the interval ]b[j-1], b[j]] contains point.
      const auto j = static_cast<std::size_t>(
        std::lower_bound(b.begin(), b.end(), point[d]) - b.begin());
      if (j == 0 || j >= b.size()) {
        return std::nullopt;
      }
      box += (j - 1) * grid_->stride(d);
    }
    return box;
  }

  template <class F>
  void for_each_containing(std::span<const T> point, F&& f) const {
    if (const auto box = locate(point)) {
      f(*box);
    }
  }

private:
  const GridBoxes* grid_;
  std::vector<std::span<const T>> breaks_;
};

class BoxSet {
public:
  BoxSet(ListBoxes boxes) : form_(std::move(boxes)) {}
  BoxSet(GridBoxes boxes) : form_(std::move(boxes)) {}

  bool is_list() const noexcept { return std::holds_alternative<ListBoxes>(form_); }
  bool is_grid() const noexcept { return std::holds_alternative<GridBoxes>(form_); }

  std::size_t n_dims() const {
    return std::visit([](const auto& b) { return b.n_dims(); }, form_);
  }
  std::size_t n_boxes() const {
    return std::visit([](const auto& b) { return b.n_boxes(); }, form_);
  }
  const std::string& time_scale(std::size_t d) const {
    return std::visit(
      [&](const auto& b) -> const std::string& { return b.time_scale(d); }, form_);
  }
  std::vector<std::string> time_scales() const {
    std::vector<std::string> out;
    for (std::size_t d = 0; d < n_dims(); ++d) {
      out.push_back(time_scale(d));
    }
    return out;
  }
  // The dimension index of time scale `name`, or nullopt.
  std::optional<std::size_t> dim_index(std::string_view name) const {
    for (std::size_t d = 0; d < n_dims(); ++d) {
      if (time_scale(d) == name) {
        return d;
      }
    }
    return std::nullopt;
  }

  // Bounds as double, for messages and output.
  double lo(std::size_t box, std::size_t d) const {
    return std::visit([&](const auto& b) { return b.lo(box, d); }, form_);
  }
  double hi(std::size_t box, std::size_t d) const {
    return std::visit([&](const auto& b) { return b.hi(box, d); }, form_);
  }

  // All bounds / breaks Columns, e.g. for checking their types and values.
  std::vector<const df::Column*> bound_columns() const {
    std::vector<const df::Column*> out;
    if (const auto* l = std::get_if<ListBoxes>(&form_)) {
      for (const auto& d : l->dims()) {
        out.push_back(&d.lo);
        out.push_back(&d.hi);
      }
    } else {
      for (const auto& d : std::get<GridBoxes>(form_).dims()) {
        out.push_back(&d.breaks);
      }
    }
    return out;
  }

  // Call f with the form (const ListBoxes& or const GridBoxes&).
  template <class F>
  decltype(auto) visit(F&& f) const {
    return std::visit(std::forward<F>(f), form_);
  }

  // Call f with a typed view (const ListBoxesOf<T>& or const GridBoxesOf<T>&),
  // built once. Throws std::invalid_argument if the bounds do not hold T.
  template <TimeType T, class F>
  decltype(auto) visit_typed(F&& f) const {
    return std::visit(
      [&](const auto& b) -> decltype(auto) {
        using B = std::remove_cvref_t<decltype(b)>;
        if constexpr (std::same_as<B, ListBoxes>) {
          const ListBoxesOf<T> typed(b);
          return std::invoke(f, typed);
        } else {
          const GridBoxesOf<T> typed(b);
          return std::invoke(f, typed);
        }
      },
      form_);
  }

  // The boxes in list form, owning their bounds, e.g. for writing the
  // `*_start` / `*_stop` output columns. Box ids are preserved.
  template <TimeType T>
  ListBounds<T> to_list() const {
    ListBounds<T> out;
    const std::size_t nd = n_dims();
    const std::size_t nb = n_boxes();
    out.time_scales = time_scales();
    out.lo.assign(nd, std::vector<T>(nb));
    out.hi.assign(nd, std::vector<T>(nb));
    visit_typed<T>([&](const auto& b) {
      for (std::size_t d = 0; d < nd; ++d) {
        for (std::size_t box = 0; box < nb; ++box) {
          out.lo[d][box] = b.lo(box, d);
          out.hi[d][box] = b.hi(box, d);
        }
      }
    });
    return out;
  }

private:
  std::variant<ListBoxes, GridBoxes> form_;
};

// ---------------------------------------------------------------------------
// BoxSet assertions
// ---------------------------------------------------------------------------

namespace detail {

inline void assert_finite_bounds(const df::Column& c, std::string_view what) {
  c.visit([&](auto s) {
    using V = typename decltype(s)::value_type;
    if constexpr (std::floating_point<V>) {
      for (std::size_t i = 0; i < s.size(); ++i) {
        if (std::isnan(s[i]) || std::isinf(s[i])) {
          std::ostringstream os;
          os << what << " contains " << (std::isnan(s[i]) ? "NaN" : "an infinite value")
             << " at index " << i << " (0-based); value: " << s[i];
          throw_box_set_error(os.str());
        }
      }
    }
  });
}

} // namespace detail

// Check that a BoxSet is proper. Optional: nothing calls it implicitly.
//
//   - all bounds or breaks of all dimensions have the same data type;
//   - no missing (NaN, R's NA) or infinite values;
//   - ListBoxes: lo < hi for every box and dimension;
//   - GridBoxes: every breaks Column is strictly increasing.
//
// (Non-empty, unique time scale names, equal lengths, and at least two
// breaks are already checked by the constructors.)
//
// Throws std::invalid_argument naming the dimension, the offending box or
// index, and the values.
inline void assert_box_set(const BoxSet& box_set) {
  const auto cols = box_set.bound_columns();
  const bool is_double = cols.front()->holds<double>();
  box_set.visit([&](const auto& b) {
    using B = std::remove_cvref_t<decltype(b)>;
    for (std::size_t d = 0; d < b.n_dims(); ++d) {
      const std::string dim = "dimension `" + b.time_scale(d) + "`";
      auto check = [&](const df::Column& c, const std::string& what) {
        if (c.holds<double>() != is_double) {
          std::ostringstream os;
          os << what << " holds " << (c.holds<double>() ? "double" : "int")
             << " but the first bounds hold " << (is_double ? "double" : "int")
             << "; all bounds must have the same data type";
          detail::throw_box_set_error(os.str());
        }
        detail::assert_finite_bounds(c, what);
      };
      if constexpr (std::same_as<B, ListBoxes>) {
        const auto& dd = b.dims()[d];
        check(dd.lo, dim + " lo");
        check(dd.hi, dim + " hi");
        dd.lo.visit([&](auto lo) {
          dd.hi.visit([&](auto hi) {
            for (std::size_t box = 0; box < lo.size(); ++box) {
              if (!(lo[box] < hi[box])) {
                std::ostringstream os;
                os << dim << ": box " << box << " (0-based) has lo (" << lo[box]
                   << ") >= hi (" << hi[box] << ")";
                detail::throw_box_set_error(os.str());
              }
            }
          });
        });
      } else {
        const auto& dd = b.dims()[d];
        check(dd.breaks, dim + " breaks");
        dd.breaks.visit([&](auto br) {
          for (std::size_t i = 1; i < br.size(); ++i) {
            if (!(br[i - 1] < br[i])) {
              std::ostringstream os;
              os << dim << ": breaks are not strictly increasing at index " << i
                 << " (0-based): " << br[i] << " after " << br[i - 1];
              detail::throw_box_set_error(os.str());
            }
          }
        });
      }
    }
  });
}

// Check that a BoxSet matches the records of a Lexis: every time scale of the
// BoxSet is a time scale of the Lexis, with the same data type as the
// BoxSet's bounds. Optional: nothing calls it implicitly.
inline void assert_box_set_matches_lexis(const BoxSet& box_set, const Lexis& lx) {
  const auto cols = box_set.bound_columns();
  const bool box_double = cols.front()->holds<double>();
  for (std::size_t d = 0; d < box_set.n_dims(); ++d) {
    const std::string& name = box_set.time_scale(d);
    if (!lx.has_time_scale(name)) {
      std::ostringstream os;
      os << "time scale `" << name << "` is not a time scale of the Lexis;"
         << " its time scales:";
      for (const auto& ts : lx.time_scale_names()) {
        os << " `" << ts << "`";
      }
      detail::throw_box_set_error(os.str());
    }
    const bool lexis_double = lx.time_scale(name).holds<double>();
    if (lexis_double != box_double) {
      std::ostringstream os;
      os << "the bounds hold " << (box_double ? "double" : "int")
         << " but the Lexis time scale `" << name << "` holds "
         << (lexis_double ? "double" : "int")
         << "; they must have the same data type";
      detail::throw_box_set_error(os.str());
    }
  }
}

// ---------------------------------------------------------------------------
// MergeTable
// ---------------------------------------------------------------------------
//
// The values to merge onto the records (R's merge_df):
//   - optionally, a stratum column: an IndexColumn of stratum ids in
//     [0, n_strata), sorted. Absent means a single stratum;
//   - optionally, a BoxSet over one or more time scales. Absent means the
//     values do not depend on time;
//   - one or more value columns (ValueColumns, e.g. h_exp).
// At least one of the stratum column and the BoxSet is required.
//
// Rows are sorted by stratum first and box id second:
//   - strata only: at most one row per stratum;
//   - ListBoxes: row r is box r (of stratum stratum[r]); strata may have
//     different boxes;
//   - GridBoxes: the grid is shared by all strata; row r is cell
//     r % n_boxes of stratum r / n_boxes, so n_rows == n_strata * n_boxes.
//
// The constructor builds offsets_, where stratum s has the rows
// [offsets_[s], offsets_[s + 1]). This is the only data a MergeTable owns;
// the columns are non-owning, like df::Column, and must outlive it.
//
// Looking up rows in hot loops: visit_typed<T>(f) calls f with a typed
// MergeLookup, built once, whose locate(stratum, point) gives the row.

// The BoxSet form of a MergeTable without a BoxSet.
struct NoBoxes {};

namespace detail {

[[noreturn]] inline void throw_merge_table_error(const std::string& message) {
  throw std::invalid_argument("MergeTable: " + message);
}

} // namespace detail

// Typed row lookup in a MergeTable. B is ListBoxesOf<T>, GridBoxesOf<T>, or
// NoBoxes. Non-owning: built by MergeTable::visit_typed, used within it.
template <TimeType T, class B>
class MergeLookup {
public:
  MergeLookup(const B& boxes, std::span<const std::size_t> offsets, std::size_t n_boxes)
    : boxes_(&boxes), offsets_(offsets), n_boxes_(n_boxes) {}

  std::size_t n_strata() const noexcept { return offsets_.size() - 1; }

  // The rows of stratum s.
  df::RangeSubset rows(std::size_t stratum) const {
    check_stratum(stratum);
    return df::RangeSubset(offsets_[stratum], offsets_[stratum + 1]);
  }

  // The row for stratum `stratum` (0 without strata) and `point` (one value
  // per BoxSet dimension, in the BoxSet's dimension order; ignored without a
  // BoxSet), or nullopt if there is none. Throws std::out_of_range if the
  // stratum is not in [0, n_strata), and std::invalid_argument if several
  // ListBoxes of the stratum contain the point.
  std::optional<std::size_t> locate(std::size_t stratum, std::span<const T> point) const {
    check_stratum(stratum);
    if constexpr (std::same_as<B, NoBoxes>) {
      (void)point;
      if (offsets_[stratum] < offsets_[stratum + 1]) {
        return offsets_[stratum];
      }
      return std::nullopt;
    } else if constexpr (std::same_as<B, GridBoxesOf<T>>) {
      if (const auto cell = boxes_->locate(point)) {
        return stratum * n_boxes_ + *cell;
      }
      return std::nullopt;
    } else {
      // ListBoxes: box id == row.
      return boxes_->locate(rows(stratum), point);
    }
  }

  // The typed boxes (not for NoBoxes).
  const B& boxes() const noexcept { return *boxes_; }

private:
  const B* boxes_;
  std::span<const std::size_t> offsets_;
  std::size_t n_boxes_;

  void check_stratum(std::size_t stratum) const {
    if (stratum >= n_strata()) {
      std::ostringstream os;
      os << "MergeTable: stratum " << stratum << " outside [0, " << n_strata() << ")";
      throw std::out_of_range(os.str());
    }
  }
};

class MergeTable {
public:
  // Constructor arguments, intended for designated initialisers:
  //
  //   lexis::MergeTable mt({
  //     .stratum_column = df::Column("sex", sex),
  //     .n_strata = 2,
  //     .box_set = lexis::GridBoxes({{"ts_age", df::Column("age", age_breaks)}}),
  //     .value_columns = {df::Column("h_exp", h_exp)},
  //   });
  struct Args {
    std::optional<df::Column> stratum_column = std::nullopt;
    std::size_t n_strata = 1;
    std::optional<BoxSet> box_set = std::nullopt;
    std::vector<df::Column> value_columns = {};
  };

  // Throws std::invalid_argument if
  //   - neither a stratum column nor a BoxSet is given;
  //   - there is no value column;
  //   - n_strata is 0, or not 1 without a stratum column;
  //   - column names are empty or repeated, or the columns differ in length;
  //   - the stratum column does not hold integers, is not sorted, or has a
  //     value outside [0, n_strata);
  //   - the number of rows does not fit the form: n_boxes rows (ListBoxes),
  //     n_boxes rows per stratum (GridBoxes), or at most one row per stratum
  //     (no BoxSet).
  // These checks take one pass over the stratum column, which is needed
  // anyway to build the row offsets.
  explicit MergeTable(Args args)
    : box_set_(std::move(args.box_set)), n_strata_(args.n_strata) {
    const bool has_strata = args.stratum_column.has_value();
    if (!has_strata && !box_set_) {
      detail::throw_merge_table_error(
        "a stratum column or a BoxSet (or both) is required");
    }
    if (args.value_columns.empty()) {
      detail::throw_merge_table_error("at least one value column is required");
    }
    if (n_strata_ == 0) {
      detail::throw_merge_table_error("n_strata must be at least 1");
    }
    if (!has_strata && n_strata_ != 1) {
      std::ostringstream os;
      os << "n_strata is " << n_strata_
         << " but there is no stratum column; without one there is a single stratum";
      detail::throw_merge_table_error(os.str());
    }
    if (has_strata && !args.stratum_column->holds<int>()) {
      detail::throw_merge_table_error(
        "the stratum column `" + args.stratum_column->name() + "` must hold integers");
    }

    std::vector<df::Column> cols;
    if (has_strata) {
      cols.push_back(args.stratum_column->as_const());
    }
    for (const auto& c : args.value_columns) {
      cols.push_back(c.as_const());
    }
    try {
      frame_ = df::DataFrame(std::move(cols));
    } catch (const std::invalid_argument& e) {
      detail::throw_merge_table_error(e.what());
    }
    has_stratum_column_ = has_strata;

    const std::size_t n = frame_.n_rows();
    if (box_set_) {
      const std::size_t expected = box_set_->is_list()
        ? box_set_->n_boxes()
        : n_strata_ * box_set_->n_boxes();
      if (n != expected) {
        std::ostringstream os;
        os << "the columns have " << n << " rows but ";
        if (box_set_->is_list()) {
          os << "the ListBoxes has " << box_set_->n_boxes()
             << " boxes (one row per box)";
        } else {
          os << n_strata_ << " strata x " << box_set_->n_boxes()
             << " grid cells need " << expected << " rows";
        }
        detail::throw_merge_table_error(os.str());
      }
    }

    // Row offsets per stratum.
    offsets_.assign(n_strata_ + 1, 0);
    if (!has_strata) {
      offsets_[1] = n;
      return;
    }
    const df::Column& sc = frame_.column(0);
    try {
      df::assert_index_column(sc, n_strata_, {.sorted = true});
    } catch (const std::invalid_argument& e) {
      detail::throw_merge_table_error(std::string("the stratum column: ") + e.what());
    }
    sc.visit([&](auto s) {
      for (std::size_t r = 0; r < n; ++r) {
        ++offsets_[static_cast<std::size_t>(s[r]) + 1];
      }
    });
    for (std::size_t k = 0; k < n_strata_; ++k) {
      const std::size_t count = offsets_[k + 1];
      if (box_set_ && box_set_->is_grid() && count != box_set_->n_boxes()) {
        std::ostringstream os;
        os << "stratum " << k << " has " << count << " rows; with a GridBoxes"
           << " every stratum has one row per cell (" << box_set_->n_boxes() << ")";
        detail::throw_merge_table_error(os.str());
      }
      if (!box_set_ && count > 1) {
        std::ostringstream os;
        os << "stratum " << k << " has " << count << " rows; without a BoxSet"
           << " every stratum has at most one row";
        detail::throw_merge_table_error(os.str());
      }
      offsets_[k + 1] += offsets_[k];
    }
  }

  // The stratum column (if any) and the value columns, read-only.
  const df::DataFrame& frame() const noexcept { return frame_; }
  std::size_t n_rows() const noexcept { return frame_.n_rows(); }

  bool has_stratum_column() const noexcept { return has_stratum_column_; }
  // Throws std::logic_error if absent (meaning: a single stratum).
  const df::Column& stratum_column() const {
    if (!has_stratum_column_) {
      throw std::logic_error("MergeTable: no stratum column");
    }
    return frame_.column(0);
  }
  std::size_t n_strata() const noexcept { return n_strata_; }

  // The rows of stratum s: [offsets[s], offsets[s + 1]).
  df::RangeSubset rows(std::size_t stratum) const {
    if (stratum >= n_strata_) {
      std::ostringstream os;
      os << "MergeTable: stratum " << stratum << " outside [0, " << n_strata_ << ")";
      throw std::out_of_range(os.str());
    }
    return df::RangeSubset(offsets_[stratum], offsets_[stratum + 1]);
  }

  bool has_box_set() const noexcept { return box_set_.has_value(); }
  // Throws std::logic_error if absent (meaning: values constant in time).
  const BoxSet& box_set() const {
    if (!box_set_) {
      throw std::logic_error("MergeTable: no BoxSet");
    }
    return *box_set_;
  }

  // Value columns, in the order given.
  std::size_t n_value_columns() const noexcept {
    return frame_.n_cols() - (has_stratum_column_ ? 1 : 0);
  }
  const df::Column& value_column(std::size_t i) const {
    if (i >= n_value_columns()) {
      throw std::out_of_range("MergeTable: value column index out of range");
    }
    return frame_.column(i + (has_stratum_column_ ? 1 : 0));
  }
  // Throws std::invalid_argument listing the names if there is none (or if
  // `name` is the stratum column).
  const df::Column& value_column(std::string_view name) const {
    for (std::size_t i = 0; i < n_value_columns(); ++i) {
      if (value_column(i).name() == name) {
        return value_column(i);
      }
    }
    std::ostringstream os;
    os << "MergeTable has no value column `" << name << "`; value columns:";
    for (std::size_t i = 0; i < n_value_columns(); ++i) {
      os << " `" << value_column(i).name() << "`";
    }
    throw std::invalid_argument(os.str());
  }

  // Call f with a typed lookup (const MergeLookup<T, B>&, B being
  // ListBoxesOf<T>, GridBoxesOf<T>, or NoBoxes), built once. Throws
  // std::invalid_argument if the BoxSet's bounds do not hold T.
  template <TimeType T, class F>
  decltype(auto) visit_typed(F&& f) const {
    const std::span<const std::size_t> offsets(offsets_);
    if (!box_set_) {
      const NoBoxes none;
      const MergeLookup<T, NoBoxes> lookup(none, offsets, 0);
      return std::invoke(f, lookup);
    }
    const std::size_t n_boxes = box_set_->n_boxes();
    return box_set_->visit_typed<T>([&](const auto& b) -> decltype(auto) {
      using B = std::remove_cvref_t<decltype(b)>;
      const MergeLookup<T, B> lookup(b, offsets, n_boxes);
      return std::invoke(f, lookup);
    });
  }

private:
  df::DataFrame frame_;
  bool has_stratum_column_ = false;
  std::optional<BoxSet> box_set_;
  std::size_t n_strata_ = 1;
  std::vector<std::size_t> offsets_;
};

// ---------------------------------------------------------------------------
// MergeTable assertions
// ---------------------------------------------------------------------------

namespace detail {

// Whether ListBoxes boxes a and b overlap (share a point with positive
// volume): on every dimension lo_a < hi_b and lo_b < hi_a.
template <TimeType T>
bool boxes_overlap(const ListBoxesOf<T>& boxes, std::size_t a, std::size_t b) {
  for (std::size_t d = 0; d < boxes.n_dims(); ++d) {
    if (!(boxes.lo(a, d) < boxes.hi(b, d) && boxes.lo(b, d) < boxes.hi(a, d))) {
      return false;
    }
  }
  return true;
}

template <TimeType T>
void assert_no_overlap_within_strata(const MergeTable& mt, const ListBoxes& lb) {
  const ListBoxesOf<T> boxes(lb);
  for (std::size_t s = 0; s < mt.n_strata(); ++s) {
    const auto rows = mt.rows(s);
    for (std::size_t a = rows.begin_row(); a < rows.end_row(); ++a) {
      for (std::size_t b = a + 1; b < rows.end_row(); ++b) {
        if (boxes_overlap(boxes, a, b)) {
          std::ostringstream os;
          os << "boxes " << a << " and " << b << " (0-based rows)";
          if (mt.has_stratum_column()) {
            os << " of stratum " << s;
          }
          os << " overlap; a point must lie in at most one box";
          throw_merge_table_error(os.str());
        }
      }
    }
  }
}

} // namespace detail

// Check that a MergeTable is proper. Optional: nothing calls it implicitly.
//
//   - the BoxSet, if any, passes assert_box_set;
//   - the value columns have no missing (NaN, R's NA) or infinite values;
//   - ListBoxes: boxes of the same stratum do not overlap. O(m^2) per
//     stratum of m boxes.
//
// (The stratum column's type, order, and range, and the number of rows per
// stratum, are already checked by the constructor.)
inline void assert_merge_table(const MergeTable& mt) {
  if (mt.has_box_set()) {
    assert_box_set(mt.box_set());
  }
  for (std::size_t i = 0; i < mt.n_value_columns(); ++i) {
    try {
      df::assert_value_column(mt.value_column(i));
    } catch (const std::invalid_argument& e) {
      detail::throw_merge_table_error(e.what());
    }
  }
  if (mt.has_box_set() && mt.box_set().is_list()) {
    mt.box_set().visit([&](const auto& b) {
      if constexpr (std::same_as<std::remove_cvref_t<decltype(b)>, ListBoxes>) {
        if (mt.box_set().bound_columns().front()->holds<double>()) {
          detail::assert_no_overlap_within_strata<double>(mt, b);
        } else {
          detail::assert_no_overlap_within_strata<int>(mt, b);
        }
      }
    });
  }
}

namespace detail {

[[noreturn]] inline void throw_join_error(const std::string& message) {
  throw std::invalid_argument("Lexis and MergeTable: " + message);
}

} // namespace detail

// Check that a Lexis and a MergeTable fit together. Optional: nothing calls
// it implicitly.
//
//   - the subset selects rows within [0, lexis.n_rows());
//   - time scales (if the MergeTable has a BoxSet): every time scale of the
//     BoxSet is a time scale of the Lexis with the same data type
//     (assert_box_set_matches_lexis);
//   - strata: the MergeTable has a stratum column exactly when the Lexis has
//     a merge_index_column, and then n_merge_strata == n_strata;
//   - strata: every merge stratum of the records in `subset` has at least
//     one row in the MergeTable (and is in [0, n_strata)).
//
// Row indices in error messages refer to the whole Lexis.
inline void assert_lexis_and_merge_df(
  const Lexis& lx,
  const MergeTable& mt,
  const df::Subset& subset
) {
  df::assert_subset(subset, lx.n_rows(), "subset");
  if (mt.has_box_set()) {
    assert_box_set_matches_lexis(mt.box_set(), lx);
  }
  if (mt.has_stratum_column() && !lx.has_merge_index_column()) {
    detail::throw_join_error(
      "the MergeTable has a stratum column (`" + mt.stratum_column().name() +
      "`) but the Lexis has no merge_index_column");
  }
  if (!mt.has_stratum_column() && lx.has_merge_index_column()) {
    detail::throw_join_error(
      "the Lexis has a merge_index_column (`" + lx.merge_index_column().name() +
      "`) but the MergeTable has no stratum column");
  }
  if (!mt.has_stratum_column()) {
    return;
  }
  if (lx.n_merge_strata() != mt.n_strata()) {
    std::ostringstream os;
    os << "the Lexis has n_merge_strata = " << lx.n_merge_strata()
       << " but the MergeTable has n_strata = " << mt.n_strata();
    detail::throw_join_error(os.str());
  }
  const df::Column& mic = lx.merge_index_column();
  mic.visit([&](auto s) {
    detail::for_each_row(subset, [&](std::size_t row) {
      const auto k = s[row];
      std::ostringstream os;
      if (k < 0 || static_cast<std::size_t>(k) >= mt.n_strata()) {
        os << "column `" << mic.name() << "` has merge stratum " << +k
           << " at row index " << row << " (0-based), outside [0, "
           << mt.n_strata() << ")";
        detail::throw_join_error(os.str());
      }
      if (mt.rows(static_cast<std::size_t>(k)).size() == 0) {
        os << "the record at row index " << row << " (0-based) has merge stratum "
           << +k << " (column `" << mic.name() << "`), which has no rows in the"
           << " MergeTable";
        detail::throw_join_error(os.str());
      }
    });
  });
}

inline void assert_lexis_and_merge_df(const Lexis& lx, const MergeTable& mt) {
  assert_lexis_and_merge_df(lx, mt, df::full_subset(lx.n_rows()));
}

// ---------------------------------------------------------------------------
// Boxing records
// ---------------------------------------------------------------------------
//
// Shared by lexis_box_merge_compute_aggregate and lexis_crop. A record of a
// Lexis enters at its time scale values and lasts lex.dur. Boxing it in a
// BoxSet gives
//   - its record-boxes: a piece ]u_lo, u_hi] (u = time since entry) for every
//     box it passes through with positive length (the BoxSet walk), and
//   - the boxes containing its exit point: ts_k + lex.dur in ]l_k, u_k] on
//     every dimension k of the box. This exit rule is applied on the time
//     scales directly, not derived from the pieces (see BoxSet).

namespace detail {

[[noreturn]] inline void throw_function_error(std::string_view function, const std::string& message) {
  throw std::invalid_argument(std::string(function) + ": " + message);
}

// A Column holding T as std::span<const T>. The caller has checked the type.
template <TimeType T>
std::span<const T> const_span_of(const df::Column& c) {
  return c.visit([](auto s) -> std::span<const T> {
    if constexpr (std::same_as<typename decltype(s)::value_type, T>) {
      return s;
    } else {
      return {};
    }
  });
}

// The time scale `name` of the Lexis as std::span<const T>. Throws
// std::invalid_argument, prefixed by `function`, if the Lexis has no such
// time scale (`user` names what refers to it) or it does not hold T.
template <TimeType T>
std::span<const T> typed_time_scale(
  const Lexis& lx, std::string_view name, std::string_view user, std::string_view function
) {
  if (!lx.has_time_scale(name)) {
    std::ostringstream os;
    os << "time scale `" << name << "` of the " << user
       << " is not a time scale of the Lexis; its time scales:";
    for (const auto& ts : lx.time_scale_names()) {
      os << " `" << ts << "`";
    }
    throw_function_error(function, os.str());
  }
  const df::Column& c = lx.time_scale(name);
  if (!c.holds<T>()) {
    std::ostringstream os;
    os << "time scale `" << name << "` holds " << element_type_name(c)
       << " but lex.dur holds " << time_type_name<T>()
       << "; they must have the same data type";
    throw_function_error(function, os.str());
  }
  return const_span_of<T>(c);
}

// Boxes the records of a Lexis in a BoxSet, one record at a time. Built once
// per call: it maps the BoxSet's dimensions to the Lexis time scales (by
// name) and holds the scratch space for entry and exit points.
template <TimeType T>
class RecordBoxer {
public:
  // lex.dur must hold T. Throws std::invalid_argument, prefixed by
  // `function`, if a dimension of `box_set` is not a time scale of the Lexis
  // holding T; `user` names the BoxSet in that message.
  RecordBoxer(
    const Lexis& lx, const BoxSet& box_set, std::string_view user, std::string_view function
  )
    : dur_(const_span_of<T>(lx.lex_dur())) {
    for (std::size_t d = 0; d < box_set.n_dims(); ++d) {
      box_ts_.push_back(typed_time_scale<T>(lx, box_set.time_scale(d), user, function));
    }
    entry_.resize(box_ts_.size());
    exit_.resize(box_ts_.size());
  }

  // Box the record at `row` in `boxes` (a ListBoxesOf<T> or GridBoxesOf<T> of
  // the BoxSet given to the constructor): call on_piece(box, u_lo, u_hi) for
  // every record-box, in walk order, and then, if test_exit, on_exit(box) for
  // every box containing the exit point.
  template <class Boxes, class OnPiece, class OnExit>
  void box(const Boxes& boxes, std::size_t row, bool test_exit, OnPiece&& on_piece,
           OnExit&& on_exit) {
    const T dur = dur_[row];
    for (std::size_t d = 0; d < entry_.size(); ++d) {
      entry_[d] = box_ts_[d][row];
      exit_[d] = static_cast<T>(entry_[d] + dur);
    }
    boxes.walk(std::span<const T>(entry_), dur, on_piece);
    if (test_exit) {
      boxes.for_each_containing(std::span<const T>(exit_), on_exit);
    }
  }

private:
  std::span<const T> dur_;
  std::vector<std::span<const T>> box_ts_;
  std::vector<T> entry_;
  std::vector<T> exit_;
};

} // namespace detail

// ---------------------------------------------------------------------------
// Statistics
// ---------------------------------------------------------------------------
//
// The output storage decides what is computed: the name of each output
// column is the request. States are the integer codes of Lexis::states().
//
//   t            time:              u_hi - u_lo of every record-box
//   t_[x]        time in state x:   u_hi - u_lo if lex.Cst == x
//   n            transitions:       1 if the exit is in the box and
//                                   lex.Cst != lex.Xst
//   n_[x,y]      transitions x->y:  1 if the exit is in the box,
//                                   lex.Cst == x, and lex.Xst == y
//   n_exp_[h]    expected events:   h * (u_hi - u_lo), where h is the
//                                   MergeTable value column named `h`
//
// The exit is in a box iff the exit point ts_k + lex.dur lies in ]l_k, u_k]
// on every dimension k of the box.

enum class StatisticKind {
  time,
  time_in_state,
  transitions,
  transitions_from_to,
  expected,
};

struct Statistic {
  StatisticKind kind = StatisticKind::time;
  int x = 0;                 // t_[x]: the state; n_[x,y]: from
  int y = 0;                 // n_[x,y]: to
  std::string value_column = {};  // n_exp_[h]: the MergeTable value column
};

namespace detail {

[[noreturn]] inline void throw_statistic_error(std::string_view name, const std::string& problem) {
  std::ostringstream os;
  os << "output column `" << name << "`: " << problem;
  throw std::invalid_argument(os.str());
}

inline std::string_view trim(std::string_view s) {
  while (!s.empty() && s.front() == ' ') {
    s.remove_prefix(1);
  }
  while (!s.empty() && s.back() == ' ') {
    s.remove_suffix(1);
  }
  return s;
}

inline std::vector<std::string_view> split_args(std::string_view s) {
  std::vector<std::string_view> out;
  for (;;) {
    const auto comma = s.find(',');
    out.push_back(trim(s.substr(0, comma)));
    if (comma == std::string_view::npos) {
      return out;
    }
    s.remove_prefix(comma + 1);
  }
}

inline int parse_state(std::string_view name, std::string_view token) {
  int value = 0;
  const auto* first = token.data();
  const auto* last = token.data() + token.size();
  const auto [ptr, ec] = std::from_chars(first, last, value);
  if (token.empty() || ec != std::errc() || ptr != last) {
    throw_statistic_error(
      name, "`" + std::string(token) + "` is not an integer state code");
  }
  return value;
}

} // namespace detail

// Parse an output column name into a Statistic. Throws std::invalid_argument
// naming the column if the name is not one of the forms above. (Whether the
// states and transitions exist is checked by the main function.)
inline Statistic parse_statistic(std::string_view name) {
  std::string_view base = name;
  std::optional<std::vector<std::string_view>> args;
  if (const auto open = name.find("_["); open != std::string_view::npos) {
    if (name.back() != ']') {
      detail::throw_statistic_error(name, "expected `]` at the end");
    }
    base = name.substr(0, open);
    args = detail::split_args(name.substr(open + 2, name.size() - open - 3));
  }
  const auto n_args = args ? args->size() : 0;
  auto require_args = [&](std::size_t n, const char* form) {
    if (n_args != n) {
      detail::throw_statistic_error(
        name, std::string("expected the form ") + form);
    }
  };
  if (base == "t") {
    if (!args) {
      return {StatisticKind::time};
    }
    require_args(1, "`t` or `t_[x]`");
    return {StatisticKind::time_in_state, detail::parse_state(name, (*args)[0])};
  }
  if (base == "n") {
    if (!args) {
      return {StatisticKind::transitions};
    }
    require_args(2, "`n` or `n_[x,y]`");
    return {StatisticKind::transitions_from_to,
            detail::parse_state(name, (*args)[0]),
            detail::parse_state(name, (*args)[1])};
  }
  if (base == "n_exp") {
    require_args(1, "`n_exp_[h]`, h being a MergeTable value column");
    if ((*args)[0].empty()) {
      detail::throw_statistic_error(name, "the value column name is empty");
    }
    return {StatisticKind::expected, 0, 0, std::string((*args)[0])};
  }
  detail::throw_statistic_error(
    name, "unknown statistic; expected one of `t`, `t_[x]`, `n`, `n_[x,y]`,"
          " `n_exp_[h]`");
}

// ---------------------------------------------------------------------------
// lexis_box_merge_compute_aggregate
// ---------------------------------------------------------------------------
//
// Walk every record of the subset through the boxing BoxSet, merge values
// from the MergeTable onto each record-box (if a statistic needs them), and
// add the statistics to the output storage. See README.md: Main function.
//
// Output row r = aggregation_stratum * n_boxes + box. The output columns are
// added to (+=), not overwritten; the caller initialises them (normally to
// zero).
//
// No assertions are called; the caller runs assert_lexis, assert_box_set,
// assert_box_set_matches_lexis, assert_merge_table, and
// assert_lexis_and_merge_df first, as appropriate. Cheap checks that guard
// memory safety are always done (subset bounds, strata in range, output
// sizes).
//
// Threads: with n_threads > 1 the subset is split into n_threads contiguous
// chunks, one per thread (the calling thread takes the first). Each chunk
// adds to its own zeroed buffers, laid out as the output (int statistics in
// long long); after all chunks finish, the buffers are summed in chunk order
// and added to the output. Hence:
//   - extra memory: n_threads x n_output_rows x n_statistics x 8 bytes;
//   - the result is deterministic for a given n_threads, but double sums may
//     differ in the last bits from another n_threads (summation order);
//   - on a throw, the output is not modified (a serial run may leave it
//     partially updated), and the error is the one a serial run would report
//     (that of the first failing record in subset order);
//   - no callbacks into the caller run on the worker threads, so bindings
//     only need to release their interpreter lock (e.g. Python's GIL) around
//     the call, if they hold one.
// n_threads = 0 uses std::thread::hardware_concurrency(). The number of
// threads is never more than the number of records.

enum class MergeAt { mid, end };

struct AggregateArgs {
  const Lexis& lexis;
  std::optional<df::Subset> subset = std::nullopt;  // default: all rows
  const BoxSet& boxing;
  const MergeTable* merge_table = nullptr;
  MergeAt at = MergeAt::mid;
  const df::DataFrame& output;
  std::size_t n_threads = 1;  // 1: serial; 0: hardware concurrency
};

namespace detail {

inline constexpr std::string_view main_function_name = "lexis_box_merge_compute_aggregate";

[[noreturn]] inline void throw_main_error(const std::string& message) {
  throw_function_error(main_function_name, message);
}

// A resolved output column.
struct OutputSlot {
  Statistic stat;
  const df::Column* column = nullptr;
  double* d = nullptr;  // exactly one of d and i is set
  int* i = nullptr;
  const double* h_double = nullptr;  // expected: the merged value column
  const int* h_int = nullptr;
};

[[noreturn]] inline void throw_int_overflow(const OutputSlot& s, std::size_t row) {
  std::ostringstream os;
  os << "integer overflow in output column `" << s.column->name()
     << "` at output row " << row << " (0-based); use a double column";
  throw_main_error(os.str());
}

inline void add_int(const OutputSlot& s, std::size_t row, long long v) {
  const long long sum = static_cast<long long>(s.i[row]) + v;
  if (sum > std::numeric_limits<int>::max() || sum < std::numeric_limits<int>::min()) {
    throw_int_overflow(s, row);
  }
  s.i[row] = static_cast<int>(sum);
}

// Where the values of an OutputSlot are added. Exactly one pointer is set:
//   - serial: the output column itself, d or i (i = OutputSlot::i, checked
//     for int overflow at every addition);
//   - threaded: a chunk's buffer, d or ll (the int sums are checked when the
//     buffers are added to the output).
struct SlotTarget {
  double* d = nullptr;
  int* i = nullptr;
  long long* ll = nullptr;
};

// Typed views of the record columns used in the loop.
template <TimeType T>
struct RecordColumns {
  std::vector<std::span<const T>> merge_ts;  // per MergeTable dimension
  std::span<const int> cst;
  std::span<const int> xst;
  std::span<const int> aggregation;  // empty: a single stratum
  std::span<const int> merge_strata; // empty: a single stratum
};

inline std::span<const int> int_span(const df::Column& c) {
  return c.visit([](auto s) -> std::span<const int> {
    if constexpr (std::same_as<typename decltype(s)::value_type, int>) {
      return s;
    } else {
      return {};  // unreachable: the Lexis constructor requires int
    }
  });
}

template <TimeType T>
[[noreturn]] void throw_no_merge_match(
  const Lexis& lx, std::size_t row, std::size_t stratum, bool has_strata,
  std::size_t box, T u_lo, T u_hi, const BoxSet& merge_boxes,
  std::span<const T> point
) {
  std::ostringstream os;
  os << "no row of the MergeTable matches the record at row index " << row
     << " (0-based)";
  if (has_strata) {
    os << ", merge stratum " << stratum;
  }
  os << "; record:";
  for (std::size_t k = 0; k < lx.n_time_scales(); ++k) {
    os << " " << lx.time_scale(k).name() << " = "
       << value_as_double(lx.time_scale(k), row) << ",";
  }
  os << " lex.dur = " << value_as_double(lx.lex_dur(), row)
     << "; record-box: box " << box << ", u in ]" << u_lo << ", " << u_hi
     << "]; looked up:";
  for (std::size_t d = 0; d < point.size(); ++d) {
    os << " " << merge_boxes.time_scale(d) << " = " << point[d]
       << (d + 1 < point.size() ? "," : "");
  }
  throw_main_error(os.str());
}

// No MergeTable lookup is needed.
struct NoMerge {};

// Stops a chunk of a threaded run once an earlier chunk (in subset order) has
// failed: its error is the one reported, so later chunks need not finish.
// Chunks before the failing one run to the end, as they may hold an earlier
// error.
struct ChunkStop {
  const std::atomic<std::size_t>* first_failed = nullptr;  // null: serial
  std::size_t chunk = 0;
  bool requested() const noexcept {
    return first_failed && first_failed->load(std::memory_order_relaxed) < chunk;
  }
};

// Process the records at positions [begin, end) of `subset`, adding to
// `targets` (one per slot). Everything else is only read, so calls on
// disjoint position ranges with their own boxer and targets may run
// concurrently.
template <TimeType T, class Boxes, class Lookup>
void aggregate_records(
  const AggregateArgs& a,
  const df::Subset& subset,
  std::size_t begin,
  std::size_t end,
  const RecordColumns<T>& rc,
  RecordBoxer<T>& boxer,
  const std::vector<OutputSlot>& slots,
  std::span<const SlotTarget> targets,
  bool need_exit,
  const Boxes& boxes,
  const Lookup& lookup,
  ChunkStop stop
) {
  constexpr bool merging = !std::same_as<Lookup, NoMerge>;
  const std::size_t n_boxes = boxes.n_boxes();
  const std::size_t n_agg = a.lexis.n_aggregation_strata();
  const std::size_t n_slots = slots.size();
  std::vector<T> point(rc.merge_ts.size());

  auto add_time = [&](std::size_t k, std::size_t r, T len) {
    const SlotTarget& t = targets[k];
    if (t.d) {
      t.d[r] += static_cast<double>(len);
    } else if constexpr (std::same_as<T, int>) {
      if (t.i) {
        add_int(slots[k], r, len);
      } else {
        t.ll[r] += len;
      }
    }
  };
  auto add_count = [&](std::size_t k, std::size_t r) {
    const SlotTarget& t = targets[k];
    if (t.d) {
      t.d[r] += 1.0;
    } else if (t.i) {
      add_int(slots[k], r, 1);
    } else {
      t.ll[r] += 1;
    }
  };

  auto process = [&](std::size_t row) {
    const int cst = rc.cst[row];
    const int xst = rc.xst[row];
    std::size_t agg = 0;
    if (!rc.aggregation.empty()) {
      const int k = rc.aggregation[row];
      if (k < 0 || static_cast<std::size_t>(k) >= n_agg) {
        std::ostringstream os;
        os << "aggregation_index_column `"
           << a.lexis.aggregation_index_column().name() << "` has value " << k
           << " at row index " << row << " (0-based), outside [0, " << n_agg << ")";
        throw_main_error(os.str());
      }
      agg = static_cast<std::size_t>(k);
    }
    std::size_t mstratum = 0;
    if constexpr (merging) {
      if (!rc.merge_strata.empty()) {
        const int k = rc.merge_strata[row];
        if (k < 0 || static_cast<std::size_t>(k) >= lookup.n_strata()) {
          std::ostringstream os;
          os << "merge_index_column `" << a.lexis.merge_index_column().name()
             << "` has value " << k << " at row index " << row
             << " (0-based), outside [0, " << lookup.n_strata() << ")";
          throw_main_error(os.str());
        }
        mstratum = static_cast<std::size_t>(k);
      }
    }
    const std::size_t base = agg * n_boxes;

    auto on_piece = [&](std::size_t box, T u_lo, T u_hi) {
      const std::size_t r = base + box;
      const T len = static_cast<T>(u_hi - u_lo);
      [[maybe_unused]] std::size_t mrow = 0;
      if constexpr (merging) {
        T u_at = u_hi;
        if (a.at == MergeAt::mid) {
          if constexpr (std::same_as<T, int>) {
            u_at = u_lo + (u_hi - u_lo + 1) / 2;  // round up: stays in ]u_lo, u_hi]
          } else {
            u_at = u_lo + (u_hi - u_lo) / 2;
          }
        }
        for (std::size_t d = 0; d < point.size(); ++d) {
          point[d] = static_cast<T>(rc.merge_ts[d][row] + u_at);
        }
        const auto found = lookup.locate(mstratum, std::span<const T>(point));
        if (!found) {
          throw_no_merge_match<T>(a.lexis, row, mstratum, !rc.merge_strata.empty(),
                                  box, u_lo, u_hi, a.merge_table->box_set(),
                                  std::span<const T>(point));
        }
        mrow = *found;
      }
      for (std::size_t k = 0; k < n_slots; ++k) {
        const OutputSlot& s = slots[k];
        switch (s.stat.kind) {
          case StatisticKind::time:
            add_time(k, r, len);
            break;
          case StatisticKind::time_in_state:
            if (cst == s.stat.x) {
              add_time(k, r, len);
            }
            break;
          case StatisticKind::expected:
            if constexpr (merging) {
              const double h = s.h_double ? s.h_double[mrow]
                                          : static_cast<double>(s.h_int[mrow]);
              targets[k].d[r] += h * static_cast<double>(len);
            }
            break;
          default:
            break;
        }
      }
    };

    // The exit is in every box containing the exit point.
    auto on_exit = [&](std::size_t box) {
      const std::size_t r = base + box;
      for (std::size_t k = 0; k < n_slots; ++k) {
        const OutputSlot& s = slots[k];
        if (s.stat.kind == StatisticKind::transitions ||
            (s.stat.kind == StatisticKind::transitions_from_to &&
             cst == s.stat.x && xst == s.stat.y)) {
          add_count(k, r);
        }
      }
    };

    boxer.box(boxes, row, need_exit && cst != xst, on_piece, on_exit);
  };

  subset.visit([&](const auto& form) {
    for (std::size_t i = begin; i < end; ++i) {
      if (stop.requested()) {
        return;
      }
      process(static_cast<std::size_t>(form[i]));
    }
  });
}

inline std::size_t resolve_n_threads(std::size_t requested, std::size_t n_records) {
  std::size_t n = requested;
  if (n == 0) {
    n = std::max<std::size_t>(1, std::thread::hardware_concurrency());
  }
  return std::max<std::size_t>(1, std::min(n, n_records));
}

// Run aggregate_records over the subset, serially or in threads (see the
// comment above AggregateArgs).
template <TimeType T, class Boxes, class Lookup>
void aggregate(
  const AggregateArgs& a,
  const df::Subset& subset,
  const RecordColumns<T>& rc,
  const RecordBoxer<T>& boxer,
  const std::vector<OutputSlot>& slots,
  bool need_exit,
  const Boxes& boxes,
  const Lookup& lookup,
  std::size_t n_out_rows
) {
  const std::size_t n_records = subset.size();
  const std::size_t n_threads = resolve_n_threads(a.n_threads, n_records);

  if (n_threads == 1) {
    std::vector<SlotTarget> targets;
    for (const auto& s : slots) {
      targets.push_back({.d = s.d, .i = s.i});
    }
    RecordBoxer<T> b = boxer;
    aggregate_records<T>(a, subset, 0, n_records, rc, b, slots, targets,
                         need_exit, boxes, lookup, ChunkStop{});
    return;
  }

  // Buffer offsets: slot k adds to d[d_off[k] ...] or ll[ll_off[k] ...].
  std::size_t n_d = 0;
  std::size_t n_ll = 0;
  std::vector<std::size_t> offset(slots.size());
  for (std::size_t k = 0; k < slots.size(); ++k) {
    offset[k] = (slots[k].d ? n_d++ : n_ll++) * n_out_rows;
  }

  struct Chunk {
    std::vector<double> d;
    std::vector<long long> ll;
    std::exception_ptr error;
  };
  std::vector<Chunk> chunks(n_threads);
  std::atomic<std::size_t> first_failed{n_threads};

  auto work = [&](std::size_t c) {
    try {
      Chunk& ch = chunks[c];
      // Allocated (and zeroed) by the thread that uses it.
      ch.d.assign(n_d * n_out_rows, 0.0);
      ch.ll.assign(n_ll * n_out_rows, 0);
      std::vector<SlotTarget> targets(slots.size());
      for (std::size_t k = 0; k < slots.size(); ++k) {
        if (slots[k].d) {
          targets[k].d = ch.d.data() + offset[k];
        } else {
          targets[k].ll = ch.ll.data() + offset[k];
        }
      }
      RecordBoxer<T> b = boxer;
      aggregate_records<T>(a, subset, c * n_records / n_threads,
                           (c + 1) * n_records / n_threads, rc, b, slots, targets,
                           need_exit, boxes, lookup, ChunkStop{&first_failed, c});
    } catch (...) {
      chunks[c].error = std::current_exception();
      std::size_t f = first_failed.load(std::memory_order_relaxed);
      while (c < f && !first_failed.compare_exchange_weak(f, c, std::memory_order_relaxed)) {
      }
    }
  };

  {
    std::vector<std::jthread> workers;  // joined at the end of this scope
    workers.reserve(n_threads - 1);
    for (std::size_t c = 1; c < n_threads; ++c) {
      workers.emplace_back(work, c);
    }
    work(0);
  }

  // Chunks before the first failing one ran to the end without error, so its
  // error is the one a serial run would have thrown.
  for (const Chunk& ch : chunks) {
    if (ch.error) {
      std::rethrow_exception(ch.error);
    }
  }

  // Sum the buffers in chunk order into the first one.
  Chunk& sum = chunks[0];
  for (std::size_t c = 1; c < n_threads; ++c) {
    for (std::size_t j = 0; j < sum.d.size(); ++j) {
      sum.d[j] += chunks[c].d[j];
    }
    for (std::size_t j = 0; j < sum.ll.size(); ++j) {
      sum.ll[j] += chunks[c].ll[j];
    }
  }

  // Check the int sums before writing anything, so a throw leaves the output
  // as it was.
  for (std::size_t k = 0; k < slots.size(); ++k) {
    const OutputSlot& s = slots[k];
    if (s.i) {
      for (std::size_t r = 0; r < n_out_rows; ++r) {
        const long long v = static_cast<long long>(s.i[r]) + sum.ll[offset[k] + r];
        if (v > std::numeric_limits<int>::max() || v < std::numeric_limits<int>::min()) {
          throw_int_overflow(s, r);
        }
      }
    }
  }
  for (std::size_t k = 0; k < slots.size(); ++k) {
    const OutputSlot& s = slots[k];
    for (std::size_t r = 0; r < n_out_rows; ++r) {
      if (s.d) {
        s.d[r] += sum.d[offset[k] + r];
      } else {
        s.i[r] = static_cast<int>(s.i[r] + sum.ll[offset[k] + r]);
      }
    }
  }
}

template <TimeType T>
void run_aggregate(const AggregateArgs& a) {
  const Lexis& lx = a.lexis;
  const df::Subset subset = a.subset ? *a.subset : df::full_subset(lx.n_rows());
  try {
    df::assert_subset(subset, lx.n_rows(), "subset");
  } catch (const std::invalid_argument& e) {
    throw_main_error(e.what());
  }

  RecordBoxer<T> boxer(lx, a.boxing, "boxing BoxSet", main_function_name);
  RecordColumns<T> rc;
  rc.cst = int_span(lx.lex_Cst());
  rc.xst = int_span(lx.lex_Xst());
  if (lx.has_aggregation_index_column()) {
    rc.aggregation = int_span(lx.aggregation_index_column());
  }

  // Resolve the output columns.
  const std::size_t n_out_rows = lx.n_aggregation_strata() * a.boxing.n_boxes();
  const StateSet states(int_values(lx.states()));
  const auto from = int_values(lx.transitions_from());
  const auto to = int_values(lx.transitions_to());
  std::vector<OutputSlot> slots;
  bool need_merge = false;
  bool need_exit = false;
  for (const df::Column& c : a.output.columns()) {
    OutputSlot s;
    s.stat = parse_statistic(c.name());
    s.column = &c;
    const std::string col = "output column `" + c.name() + "`";
    if (!c.is_writable()) {
      throw_main_error(col + " is not writable");
    }
    if (c.size() != n_out_rows) {
      std::ostringstream os;
      os << col << " has " << c.size() << " rows; expected "
         << lx.n_aggregation_strata() << " aggregation strata x "
         << a.boxing.n_boxes() << " boxes = " << n_out_rows;
      throw_main_error(os.str());
    }
    c.visit_writable([&](auto w) {
      if constexpr (std::same_as<typename decltype(w)::value_type, double>) {
        s.d = w.data();
      } else {
        s.i = w.data();
      }
    });
    switch (s.stat.kind) {
      case StatisticKind::time_in_state:
        if (!states.contains(s.stat.x)) {
          std::ostringstream os;
          os << col << ": state " << s.stat.x << " is not in `states`";
          throw_main_error(os.str());
        }
        [[fallthrough]];
      case StatisticKind::time:
        if (s.i && !std::same_as<T, int>) {
          throw_main_error(col + " holds int, but time is double; use a double column");
        }
        break;
      case StatisticKind::transitions_from_to: {
        bool allowed = false;
        for (std::size_t k = 0; k < from.size(); ++k) {
          allowed = allowed || (from[k] == s.stat.x && to[k] == s.stat.y);
        }
        if (!allowed) {
          std::ostringstream os;
          os << col << ": transition " << s.stat.x << " -> " << s.stat.y
             << " is not in `transitions`";
          throw_main_error(os.str());
        }
        need_exit = true;
        break;
      }
      case StatisticKind::transitions:
        need_exit = true;
        break;
      case StatisticKind::expected: {
        if (s.i) {
          throw_main_error(col + " holds int; expected events need a double column");
        }
        if (!a.merge_table) {
          throw_main_error(col + " needs a MergeTable, but none was given");
        }
        const df::Column* h = nullptr;
        try {
          h = &a.merge_table->value_column(s.stat.value_column);
        } catch (const std::invalid_argument& e) {
          throw_main_error(col + ": " + e.what());
        }
        h->visit([&](auto v) {
          if constexpr (std::same_as<typename decltype(v)::value_type, double>) {
            s.h_double = v.data();
          } else {
            s.h_int = v.data();
          }
        });
        need_merge = true;
        break;
      }
    }
    slots.push_back(std::move(s));
  }

  if (!need_merge) {
    a.boxing.visit_typed<T>([&](const auto& boxes) {
      aggregate<T>(a, subset, rc, boxer, slots, need_exit, boxes, NoMerge{}, n_out_rows);
    });
    return;
  }

  const MergeTable& mt = *a.merge_table;
  if (mt.has_box_set()) {
    for (std::size_t d = 0; d < mt.box_set().n_dims(); ++d) {
      rc.merge_ts.push_back(
        typed_time_scale<T>(lx, mt.box_set().time_scale(d), "MergeTable's BoxSet",
                            main_function_name));
    }
  }
  if (mt.has_stratum_column()) {
    if (!lx.has_merge_index_column()) {
      throw_main_error(
        "the MergeTable has a stratum column but the Lexis has no merge_index_column");
    }
    rc.merge_strata = int_span(lx.merge_index_column());
  }
  a.boxing.visit_typed<T>([&](const auto& boxes) {
    mt.visit_typed<T>([&](const auto& lookup) {
      aggregate<T>(a, subset, rc, boxer, slots, need_exit, boxes, lookup, n_out_rows);
    });
  });
}

} // namespace detail

// See the comment above AggregateArgs and README.md: Main function. Throws
// std::invalid_argument with an informative message on bad input. On a
// throw, the output is unchanged if more than one thread ran, and may be
// partially updated otherwise.
inline void lexis_box_merge_compute_aggregate(const AggregateArgs& args) {
  if (args.lexis.lex_dur().holds<double>()) {
    detail::run_aggregate<double>(args);
  } else {
    detail::run_aggregate<int>(args);
  }
}

// ---------------------------------------------------------------------------
// lexis_crop
// ---------------------------------------------------------------------------
//
// Crop records in place to a single box: each record of the subset is
// replaced by its record-box (see Boxing records), i.e. the part of its
// follow-up inside the box. For a record with the record-box ]u_lo, u_hi]:
//   - every time scale of the Lexis (also those not in the box) is moved to
//     the start of the record-box: ts += u_lo;
//   - if the exit point is in the box (the exit rule), the record keeps its
//     exit: lex.dur -= u_lo, and lex.Xst is unchanged;
//   - otherwise the record now ends at the box's edge without a transition:
//     lex.dur = u_hi - u_lo and lex.Xst = lex.Cst.
// E.g. ts_fut = 0, lex.dur = 1, lex.Cst = 0, lex.Xst = 1 cropped to
// ts_fut = ]0.5, 0.75] becomes ts_fut = 0.5, lex.dur = 0.25, lex.Xst = 0.
//
// A record with no follow-up in the box is emptied: lex.dur = 0 and
// lex.Xst = lex.Cst; its time scales are unchanged. Rows cannot be removed in
// place, so the caller drops these, e.g. via a subset of lex.dur > 0. Rows
// outside the subset are not touched.
//
// Requires writable time scales, lex.dur, and lex.Xst, and a BoxSet of
// exactly one box whose time scales are time scales of the Lexis. No
// assertions are called (run assert_lexis and assert_box_set first, as
// appropriate); the subset is checked to be within the rows.
//
// Returns the number of records emptied. Throws std::invalid_argument on bad
// input, before modifying anything.

namespace detail {

inline constexpr std::string_view crop_function_name = "lexis_crop";

// A writable Column holding V as std::span<V>; throws if it is read-only or
// holds another type.
template <class V>
std::span<V> writable_span_of(const df::Column& c, std::string_view role) {
  if (!c.is_writable()) {
    throw_function_error(crop_function_name,
      std::string(role) + " (column `" + c.name() + "`) is read-only; lexis_crop "
      "modifies it in place and needs a writable column");
  }
  if (!c.holds<V>()) {
    std::ostringstream os;
    os << role << " (column `" << c.name() << "`) holds " << element_type_name(c)
       << " but lex.dur holds " << time_type_name<V>()
       << "; they must have the same data type";
    throw_function_error(crop_function_name, os.str());
  }
  return c.visit_writable([](auto s) -> std::span<V> {
    if constexpr (std::same_as<typename decltype(s)::value_type, V>) {
      return s;
    } else {
      return {};
    }
  });
}

template <TimeType T>
std::size_t crop_records(const Lexis& lx, const BoxSet& box, const df::Subset& subset) {
  try {
    df::assert_subset(subset, lx.n_rows(), "subset");
  } catch (const std::invalid_argument& e) {
    throw_function_error(crop_function_name, e.what());
  }
  if (box.n_boxes() != 1) {
    std::ostringstream os;
    os << "the BoxSet must hold exactly one box; it holds " << box.n_boxes();
    throw_function_error(crop_function_name, os.str());
  }
  RecordBoxer<T> boxer(lx, box, "box", crop_function_name);

  // Everything written to, checked before anything is modified.
  std::vector<std::span<T>> ts;
  for (std::size_t k = 0; k < lx.n_time_scales(); ++k) {
    ts.push_back(writable_span_of<T>(lx.time_scale(k), "time scale"));
  }
  const std::span<T> dur = writable_span_of<T>(lx.lex_dur(), "lex.dur");
  const std::span<int> xst = writable_span_of<int>(lx.lex_Xst(), "lex.Xst");
  const std::span<const int> cst = int_span(lx.lex_Cst());

  std::size_t n_emptied = 0;
  box.visit_typed<T>([&](const auto& boxes) {
    for_each_row(subset, [&](std::size_t row) {
      bool inside = false;
      bool exit_inside = false;
      T u_lo = T(0);
      T u_hi = T(0);
      boxer.box(
        boxes, row, true,
        [&](std::size_t, T lo, T hi) {
          inside = true;
          u_lo = lo;
          u_hi = hi;
        },
        [&](std::size_t) { exit_inside = true; });
      if (!inside) {
        dur[row] = T(0);
        xst[row] = cst[row];
        ++n_emptied;
        return;
      }
      for (auto& t : ts) {
        t[row] = static_cast<T>(t[row] + u_lo);
      }
      if (exit_inside) {
        dur[row] = static_cast<T>(dur[row] - u_lo);
      } else {
        dur[row] = static_cast<T>(u_hi - u_lo);
        xst[row] = cst[row];
      }
    });
  });
  return n_emptied;
}

} // namespace detail

// Crop the records of `subset` in place to the single box of `box`. See the
// comment above.
inline std::size_t lexis_crop(Lexis& lexis, const BoxSet& box, const df::Subset& subset) {
  if (lexis.lex_dur().holds<double>()) {
    return detail::crop_records<double>(lexis, box, subset);
  }
  return detail::crop_records<int>(lexis, box, subset);
}

// Crop all records of `lexis` in place to the single box of `box`.
inline std::size_t lexis_crop(Lexis& lexis, const BoxSet& box) {
  return lexis_crop(lexis, box, df::full_subset(lexis.n_rows()));
}

} // namespace lexis

#endif // LEXIS_HPP

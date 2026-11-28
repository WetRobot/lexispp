// lexis.hpp: split-merge-aggregate for Lexis data, built on df.hpp.
//
// Like df.hpp, nothing in this header depends on R, Rcpp, or Python. The
// bindings translate their objects into df::Column / df::DataFrame and the
// types below.

#ifndef LEXIS_LEXIS_HPP
#define LEXIS_LEXIS_HPP

#include "df/df.hpp"

#include <algorithm>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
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
// DataFrame::select). All columns are stored read-only. Non-owning, like
// df::Column: the data must outlive the Lexis.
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
      cols.push_back(ts.as_const());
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

  // All row-aligned columns, read-only. E.g. frame().view(subset).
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
    cols.push_back(c.as_const());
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

} // namespace lexis

#endif // LEXIS_LEXIS_HPP

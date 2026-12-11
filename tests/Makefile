CXX ?= g++
CXXFLAGS ?= -std=c++20 -Wall -Wextra -Wpedantic -Werror -g

TESTS := test_lexis test_box_set test_merge_table test_aggregate test_crop

.PHONY: test clean
test: $(TESTS)
	@for t in $(TESTS); do echo "== $$t"; ./$$t || exit 1; done

%: %.cpp ../lexis.hpp ../df/df.hpp ../df/tests/harness.hpp
	$(CXX) $(CXXFLAGS) -pthread $< -o $@

clean:
	rm -f $(TESTS)

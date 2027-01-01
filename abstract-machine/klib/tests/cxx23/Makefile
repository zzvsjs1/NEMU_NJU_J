NAME = am-cxx-test
SRCS = main.cc initialiser.cc features.cc
include $(AM_HOME)/Makefile

# C++23 [compliance], Table 27. Compile separate translation units so a
# preceding header cannot hide a missing include on any one ABI.
FREESTANDING_HEADERS := cstddef cfloat climits limits version cstdint cstdlib new typeinfo source_location \
                        exception initializer_list compare coroutine cstdarg concepts type_traits bit atomic \
                        utility tuple memory functional ratio iterator ranges
.PHONY: check-headers
check-headers:
	@set -e; for header in $(FREESTANDING_HEADERS); do \
	  printf '#include <%s>\n' "$$header" | $(CXX) -std=$(CXX_STANDARD) $(filter-out -MMD,$(CXXFLAGS)) -x c++ -fsyntax-only -; \
	done

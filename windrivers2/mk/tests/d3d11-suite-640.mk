suite640 := tests/suite640
$(BUILD)/d3d11_suite_640.exe: $(addprefix $(suite640)/,main.cpp scene11.cpp scene10.cpp suite.hpp scene.inc bytecode.hpp) mk/tests/d3d11-suite-640.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -O2 -Wall -Wextra -Werror -static -Wl,--no-insert-timestamp -o "$@" $(filter %.cpp,$^) -ld3d11 -ldxgi -ldxguid

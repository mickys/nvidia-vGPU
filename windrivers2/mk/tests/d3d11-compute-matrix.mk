.PHONY: d3d11-compute-matrix
d3d11-compute-matrix: $(BUILD)/d3d11_compute_matrix.exe

$(BUILD)/d3d11_compute_matrix.exe: tests/d3d11_compute_matrix.c tests/d3d11_compute_cases.h mk/tests/d3d11-compute-matrix.mk
	mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -o $@ $< -ld3d11 -ld3dcompiler_47

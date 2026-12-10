.PHONY: test-d3d11-nvenc-corpus
test-d3d11-nvenc-corpus:
	+@python3 -B tests/tools/trace_corpus.py run tests/trace-corpus "$(abspath $(BUILD))" "$(MAKE)" "$(WINDOWS_TEST_RUNNER)"

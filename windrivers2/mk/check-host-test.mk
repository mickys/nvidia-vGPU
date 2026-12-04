.PHONY: check-host-test

# Audit before make can start any prerequisites, including prerequisites added
# to check-host-test itself. The probe traverses all audited goals without
# re-entering the audit.
ifeq ($(host-test-probe),)
ifneq ($(filter test test-c check-host-test,$(MAKECMDGOALS)),)
host-test-quote = '$(subst ','"'"',$(1))'
host-test-options := $(foreach var,$(.VARIABLES),$(if $(filter command line,$(origin $(var))),$(call host-test-quote,$(var)=$(value $(var)))))
host-test-denied-tools := MAKE CLANG CLANGXX LLD_LINK WINCC WINCXX WINRC WIN32CC WIN32CXX \
  WIN32RC OPENCL_WINCC WINDOWS_TEST_RUNNER OSVGPU_CATGEN OSVGPU_SIGN
host-test-denied-paths := SDK_SHARED SDK_UM WDK_SHARED WDK_UM WDK_KM WDK_KM_LIB WIN_KERNEL32_IMPORT
# Expanding a Windows tool fails inside make even when another variable
# aliases it. SDK/WDK paths are used in immediate flag assignments, so
# substitute nonexistent paths and check whether they reach a recipe.
host-test-deny = $$(error host test plan expands forbidden tool $(1))
# GNU make can execute + and explicit recursive recipe lines even with -n.
# Use a failing shell for those lines and inspect the rest of the dry run for
# literal commands, cross-target operands, Windows artifacts, and LSan flags
# on ctest link commands. The sweep runner itself is a host binary.
host-test-plan-errors := $(shell \
  plan="$$(MAKEFLAGS= MFLAGS= $(MAKE) --no-print-directory -nB test test-c check-host-test "$(BUILD)/c_run_umd_sweep" \
    $(host-test-options) host-test-probe=1 SHELL=/bin/false \
    $(foreach var,$(host-test-denied-tools),$(call host-test-quote,$(var)=$(call host-test-deny,$(var)))) \
    $(foreach var,$(host-test-denied-paths),$(var)=/host-test-forbidden/$(var)) 2>&1)" || \
    { printf '%s\n' "$$plan" | tail -n 3; exit 1; }; \
  printf '%s\n' "$$plan" | LC_ALL=C grep -Ei \
    -e 'host-test-forbidden|mingw|--?target[=[:space:]]+[^[:space:]]*(windows|win32)' \
    -e '(^|[[:space:]/"'"'"';&|])(g?make|wine[[:alnum:]_-]*|lld-link|osslsigncode)([[:space:]"'"'"';&|]|$$)' \
    -e '\.(exe|sys|dll|cat)([^[:alnum:]_.-]|$$)|/(sdk|wdk)/'; \
  test "$$?" -eq 1 || exit 1; \
  printf '%s\n' "$$plan" | LC_ALL=C awk \
    -v targets="$(filter c_test_%,$(C_HOST_TEST_CASES)) c_run_umd_sweep" ' \
    BEGIN { \
      count = split(targets, names); \
      for (i = 1; i <= count; i++) missing[names[i]] = 1; \
    } \
    { \
      for (i = 1; i < NF; i++) if ($$i == "-o") { \
        output = $$(i + 1); gsub(/"/, "", output); sub(/^.*\//, "", output); \
        if (output in missing && $$0 ~ /(^|[[:space:]])-fsanitize=([^[:space:],]+,)*(leak|address)([,[:space:]]|$$)/) \
          delete missing[output]; \
      } \
    } \
    END { for (output in missing) { print output " must link the LeakSanitizer runtime"; failed = 1 } exit failed }')
ifneq ($(.SHELLSTATUS),0)
$(error host test goals must be independent of WDK and Wine and link required sanitizers: $(host-test-plan-errors))
endif
endif
endif

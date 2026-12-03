Add each case in its own numbered `.mk` file. Make includes these files in
filename order. Use unused numbers to place cases with ordering requirements,
and use distinct case names so independent additions can use the same number.

Append the case name to `HOST_TEST_CASES` and define `host-test-<case>` as its
command. For a compiled case, add its binary as a prerequisite of `test`.
Keep these cases runnable with host tools. `make check-host-test` checks the
forced dry-run plan for WDK and Windows tool or runner references.

The check runs before either explicit goal can start its prerequisites. It
forces a dry run of both goals with Windows tools and SDK/WDK paths poisoned
and the recipe shell disabled. Use host commands directly. Recursive make and
literal Windows tool references are rejected in the resulting plan. Keep
recipe logic visible to make instead of hiding tool selection in a script.

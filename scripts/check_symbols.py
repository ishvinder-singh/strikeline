"""Checks that the libraries given on the command line use no operating system, clock, thread or C maths function.

The simulator repeats a run exactly only if the trading logic depends on nothing but its inputs.
"""

import re
import subprocess
import sys

ALLOWED = re.compile(
    r"mem(cpy|move|set|cmp|chr)|bcmp|bzero|sqrt|floor|ceil|trunc|abort|strlen"
    r"|__mem(cpy|move|set)_chk|__stack_chk_(fail|guard)"  # added by compilers that harden code
    r"|__chkstk_darwin"  # Apple Clang: makes room for more than 4 KB of local variables
    r"|__cxa_\w+|_Unwind_Resume|__gxx_personality_v0|__clang_call_terminate"
)
# The C++ standard library is allowed, except for these parts.
FORBIDDEN_CXX = re.compile(r"chrono|thread|mutex|condition_variable|random_device|filesystem|stream|filebuf|locale")
# Prints the message of a failed check before it aborts.
ALLOWED_IN_CHECK = re.compile(r"f?printf|__fprintf_chk|stderr|__stderrp|fwrite|fputs")


def undefined_symbols(library):
    """Yields (object file, symbol) without the leading underscore that macOS adds."""
    listing = subprocess.run(["nm", "-A", "-u", library], capture_output=True, text=True, check=True).stdout
    for line in listing.splitlines():
        place, _, symbol = line.replace(" U ", " ").strip().rpartition(" ")
        name = symbol[1:] if sys.platform == "darwin" else symbol
        yield place, name


def main():
    errors = set()
    count = 0
    for library in sys.argv[1:]:
        for place, name in undefined_symbols(library):
            count += 1
            if name.startswith("_Z"):
                bad = "strikeline" not in name and FORBIDDEN_CXX.search(name)
            else:
                bad = not ALLOWED.fullmatch(name) and not ("check.cc" in place and ALLOWED_IN_CHECK.fullmatch(name))
            if bad:
                errors.add(f"{place} uses {name}")
    print(f"{count} symbols checked")
    if count == 0:
        errors.add("no symbols found, so nothing was checked")
    print("\n".join(sorted(errors)), file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())

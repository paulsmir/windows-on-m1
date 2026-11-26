#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build=$(mktemp -d "${TMPDIR:-/tmp}/applesmc-common.XXXXXXXX")
trap 'rm -rf "$build"' EXIT HUP INT TERM
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../smc_proto.c" "$here/../smc_value.c" "$here/../smc_battery.c" \
    "$here/../smc_events.c" "$here/../smc_rtkit.c" "$here/../smc_client.c" "$here/../smc_ring.c" "$here/../smc_buttons.c" "$here/../smc_keys.c" \
    "$here/sim_smc.c" "$here/test_smc.c" -lm -o "$build/test_smc"
"$build/test_smc"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../smc_thermal.c" "$here/test_smc_thermal.c" -o "$build/test_smc_thermal"
"$build/test_smc_thermal"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../smc_acpi_props.c" "$here/test_smc_acpi_props.c" -o "$build/test_smc_acpi_props"
"$build/test_smc_acpi_props"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../smc_hwid.c" "$here/test_smc_hwid.c" -o "$build/test_smc_hwid"
"$build/test_smc_hwid"

# Local development helpers for slook.
#
# slook is a header-only INTERFACE library over aglio, which CMake fetches.
# `just build` is a smoke check (slook and aglio configure); `just test` builds and runs tests/ (the datagram's bytes, a host and a
# firmware family hearing each other, what is dropped and refused).
#
#   just              # configure + compile the smoke check
#   just test         # the host tests, clang (ASan + UBSan); `just test gcc`
#   just test-all     # the host tests with every configuration
#   just reconfigure  # after moving the checkout
#
# The first configure fetches cmake_helpers, aglio, glaze and enchantum from
# GitHub (aglio and cmake_helpers from the checkouts next to this one when there
# are), so it needs network. `just --list` shows everything.

set shell := ["bash", "-euo", "pipefail", "-c"]

root := source_directory()

# The Kvasir_SDK checkout whose tools/tidy.py and .clang-tidy `tidy` uses (the sibling, or KVASIR_ROOT)
kvasir_root := env('KVASIR_ROOT', parent_directory(root) / 'Kvasir_SDK')
# The SDK's tools (tidy.py, layer_check.py): kvasir_root if it has them, else a shallow clone of master (no submodules)
# in .kvasir_sdk/, made by the first recipe that needs it (sdk-tools); `just clean-all` removes it.
sdk_tools := if path_exists(kvasir_root / "tools" / "tidy.py") == "true" { kvasir_root } else { root / ".kvasir_sdk" }
self := source_file()   # not justfile(): that names the ROOT justfile when loaded as a module
build_root := root / "build"
tree := parent_directory(root)
# aglio and cmake_helpers: the checkouts next to this one when there are (a change in them counts before it is pushed),
# else CMake fetches their masters.
sibling_aglio := if path_exists(tree / "aglio" / "CMakeLists.txt") == "true" { "-DFETCHCONTENT_SOURCE_DIR_AGLIO=" + tree / "aglio" } else { "" }
sibling_helpers := if path_exists(tree / "cmake_helpers" / "FindOrFetch.cmake") == "true" { "-DFETCHCONTENT_SOURCE_DIR_CMAKE_HELPERS=" + tree / "cmake_helpers" } else { "" }
siblings := sibling_aglio + " " + sibling_helpers
jobs := num_cpus()

default_config := "clang"
configs := "clang gcc"

default: build

[private]
flags config:
    #!/usr/bin/env bash
    set -euo pipefail
    case "{{ config }}" in
        clang) echo "clang clang++" ;;
        gcc)   echo "gcc g++" ;;
        *)
            echo "unknown config '{{ config }}'; known: {{ configs }}" >&2
            exit 1 ;;
    esac

# Wipe a build tree whose recorded source directory is not this one any more -
# what a moved checkout leaves behind. Without this CMake refuses outright:
# "the current CMakeCache.txt directory ... is different than the directory".
#
# Also wipes a tree configured with another generator: every recipe here drives
# Ninja, and CMake refuses to switch a tree's generator in place.
[private]
guard dir src:
    #!/usr/bin/env bash
    set -euo pipefail
    cache="{{ dir }}/CMakeCache.txt"
    [ -f "$cache" ] || exit 0
    why=""
    home=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$cache")
    [ "$home" = "{{ src }}" ] || why="source moved ($home)"
    gen=$(sed -n 's/^CMAKE_GENERATOR:INTERNAL=//p' "$cache")
    [ "$gen" = Ninja ] || why="generator is '$gen', not Ninja"
    if [ -n "$why" ]; then
        echo "==> wiping {{ dir }}: $why"
        rm -rf "{{ dir }}"
    fi

# Configure build/<config> if it does not exist yet (no-op afterwards)
configure config=default_config: (guard (build_root / config) root)
    #!/usr/bin/env bash
    set -euo pipefail
    dir="{{ build_root }}/{{ config }}"
    if [ -f "$dir/build.ninja" ]; then exit 0; fi
    read -r cc cxx < <(just --justfile "{{ self }}" flags "{{ config }}")
    launcher=""
    command -v ccache >/dev/null && launcher="-DCMAKE_CXX_COMPILER_LAUNCHER=ccache"
    env CC="$cc" CXX="$cxx" cmake -S "{{ root }}" -B "$dir" -G Ninja \
        -DCMAKE_BUILD_TYPE=Debug -DCMAKE_EXPORT_COMPILE_COMMANDS=ON {{ siblings }} $launcher

# Wipe build/<config> and configure it again
reconfigure config=default_config: (clean config) (configure config)

# Configure and compile - the smoke check (the tests: `just test`)
build config=default_config: (configure config)
    cmake --build "{{ build_root }}/{{ config }}" -j{{ jobs }}

# Build every configuration
build-all:
    #!/usr/bin/env bash
    set -euo pipefail
    for c in {{ configs }}; do
        echo "==> build $c"
        just --justfile "{{ self }}" build "$c"
    done

# Configure (once) and build tests/ into build/tests-<config>, then run them
test config=default_config:
    #!/usr/bin/env bash
    set -euo pipefail
    dir="{{ build_root }}/tests-{{ config }}"
    if [ ! -f "$dir/build.ninja" ]; then
        read -r cc cxx < <(just --justfile "{{ self }}" flags "{{ config }}")
        env CC="$cc" CXX="$cxx" cmake -S "{{ root }}/tests" -B "$dir" -G Ninja \
            -DCMAKE_BUILD_TYPE=Debug -DCMAKE_EXPORT_COMPILE_COMMANDS=ON {{ siblings }}
    fi
    cmake --build "$dir" -j{{ jobs }}
    ctest --test-dir "$dir" --output-on-failure

# The host tests with every configuration
test-all:
    #!/usr/bin/env bash
    set -euo pipefail
    for c in {{ configs }}; do
        echo "==> test $c"
        just --justfile "{{ self }}" test "$c"
    done

# Remove build/<config>
clean config=default_config:
    rm -rf "{{ build_root }}/{{ config }}"

# Remove every build directory, including the 2023-era build/ left in the tree, and the cloned SDK tools (.kvasir_sdk/)
clean-all:
    rm -rf "{{ build_root }}" "{{ root }}/.kvasir_sdk"

# Clone the SDK's tools into .kvasir_sdk/ when there is no Kvasir_SDK to take them from
[private]
sdk-tools:
    @[ -f "{{ sdk_tools }}/tools/tidy.py" ] || git clone --quiet --depth 1 https://github.com/kvasir-io/Kvasir_SDK.git "{{ sdk_tools }}"

# --- clang-tidy ----------------------------------------------------------------

# Kvasir_SDK/tools/tidy.py with the SDK's .clang-tidy over build/clang: findings in this repository fail, the
# other libraries' count as foreign. `just tidy --changed`, `just tidy --fix`, `--audit <check>`, `--only '<glob>'`.
# clang-tidy over the clang host tree (exit 0 clean, 1 findings)
[positional-arguments]
tidy *args: sdk-tools (configure "clang")
    python3 -B "{{ sdk_tools }}/tools/tidy.py" --tree "{{ build_root }}/clang" --repo "{{ root }}" "$@"

# The configured clang tree `tidy` reads, if there is one (the workspace's `just tidy` collects them)
tidy-trees:
    @[ ! -f "{{ build_root }}/clang/compile_commands.json" ] || echo "{{ build_root }}/clang"

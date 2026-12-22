#!/bin/sh
# The RUSTC_WORKSPACE_WRAPPER of profile-guided builds (scripts/build.sh): rustc, with IROISE_PGO_RUSTFLAGS for the
# engine's own crates. Their build scripts, procedural macros and ua_stylesheet_compiler run on the build host and are left alone.
rustc="$1"
shift
case " $* " in
    *" --crate-name build_script_"* | *" --crate-type proc-macro "*) exec "$rustc" "$@" ;;
    # NB: A tool the build runs, linking libweb_rust with stubs for only the C++ it reaches: that relies on the linker
    #     discarding the rest, which the instrumentation prevents.
    *"/cargo/binaries/ua_stylesheet_compiler/"*) exec "$rustc" "$@" ;;
esac
# shellcheck disable=SC2086
exec "$rustc" "$@" $IROISE_PGO_RUSTFLAGS

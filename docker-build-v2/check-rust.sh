#!/bin/bash
# Check every Rust crate in the repo against the current native API headers.
#
# The container build compiles C++ only, so a change to the rts/NativeInterface
# headers can leave the Rust bindings uncompilable and still finish green. The
# crate list is discovered rather than hardcoded, so a new crate is covered the
# moment it is added.
#
# A check that passed is not repeated: its inputs' content (the crates, the headers they read, the
# toolchain) is remembered in ~/.cache/spring-rust-check, for every worktree. RUST_CHECK_FORCE=1
# checks anyway; SKIP_RUST_CHECK=1 makes build.sh leave the check out.
set -e -u -o pipefail

cd "$(dirname "$(readlink -f "$0")")/.."

# bindgen looks for libclang beside the `clang` on PATH; where that LLVM has no libclang (a newer
# clang installed without its library), use the newest LLVM on the host that has one.
if [[ -z "${LIBCLANG_PATH:-}" ]]; then
  for dir in $(ls -d /usr/lib/llvm-*/lib 2>/dev/null | sort -t- -k2 -n -r); do
    if compgen -G "$dir/libclang.so*" >/dev/null || compgen -G "$dir/libclang-*.so*" >/dev/null; then
      export LIBCLANG_PATH="$dir"
      break
    fi
  done
fi

WASM_TARGET=wasm32-unknown-unknown
HAS_WASM_TARGET=false
if rustup target list --installed 2>/dev/null | grep -qx "$WASM_TARGET"; then
  HAS_WASM_TARGET=true
fi

MANIFESTS="$(find rust test -name Cargo.toml -not -path '*/target/*' | sort)"

# Everything a crate's check reads: the crates' folders, the native API and generated SDK, and the
# engine headers those include (bindgen's `clang -MM` closure lies in rts/System and streflop).
inputs() {
  { git ls-files -z -c -o --exclude-standard -- rust rts/NativeInterface rts/wasm rts/System \
      rts/lib/streflop rts/Sim/Units/CommandAI/Command.h docker-build-v2/check-rust.sh \
      'test/*.rs' 'test/*.wit' 'test/*.toml' 'test/*.lock'
    while IFS= read -r manifest; do
      git ls-files -z -c -o --exclude-standard -- "$(dirname "$manifest")"
    done <<<"$MANIFESTS"
  } | sort -zu | while IFS= read -r -d '' file; do
    case "$file" in rts/System/*.cpp | rts/lib/*.cpp | rts/lib/*.c) continue ;; esac
    if [[ -f "$file" ]]; then printf '%s\0' "$file"; fi
  done | xargs -0 sha256sum
  rustc -vV
  echo "$HAS_WASM_TARGET ${LIBCLANG_PATH:-}"
}
PASSED_DIR="${XDG_CACHE_HOME:-$HOME/.cache}/spring-rust-check"
KEY="$(inputs | sha256sum | cut -d' ' -f1)"
if [[ -z "${RUST_CHECK_FORCE:-}" && -f "$PASSED_DIR/$KEY" ]]; then
  echo "Rust crates: unchanged since they last passed ($(date -r "$PASSED_DIR/$KEY" '+%F %H:%M'))"
  exit 0
fi

# One build folder for all of them: each standalone crate is a workspace of its own and would
# compile the SDK and its dependencies again. The crates' own rustflags are linker arguments,
# which a check has no use for and which would keep the folder's artifacts apart. It lies in the
# user's cache, one per checkout, where stale build output is cleaned up.
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}"
export CARGO_BUILD_BUILD_DIR="$CACHE/cargo-build/spring-rust-check/$(sha256sum <<<"$PWD" | cut -c1-16)"
export RUSTFLAGS=

# Crates in the rust/ workspace are checked together below; everything else is
# a standalone manifest that cargo only sees when named explicitly.
WORKSPACE_MEMBERS="$(cargo metadata --manifest-path rust/Cargo.toml --no-deps --format-version 1 \
  | grep -o '"manifest_path":"[^"]*"' | sed 's/.*:"//; s/"$//')"

# Some crates are wasm guests that do not build for the host. Rather than keep a
# second list in sync, fall back to the wasm target when the host check fails.
check_manifest() {
  local manifest="$1" log
  log="$(mktemp)"
  printf '  %-52s ' "$manifest"
  if cargo check --manifest-path "$manifest" --quiet >"$log" 2>&1; then
    echo "ok"
    rm -f "$log"
    return 0
  fi
  if $HAS_WASM_TARGET && cargo check --manifest-path "$manifest" --target "$WASM_TARGET" --quiet >"$log" 2>&1; then
    echo "ok ($WASM_TARGET)"
    rm -f "$log"
    return 0
  fi
  echo "FAILED"
  cat "$log"
  rm -f "$log"
  if ! $HAS_WASM_TARGET; then
    echo "Note: the $WASM_TARGET target is not installed, so wasm guest crates cannot be checked."
    echo "      Install it with: rustup target add $WASM_TARGET"
  fi
  return 1
}

echo "Checking Rust crates against the current native API headers..."
printf '  %-52s ' "rust/Cargo.toml (workspace)"
cargo check --manifest-path rust/Cargo.toml --workspace --quiet
echo "ok"

while IFS= read -r manifest; do
  manifest="${manifest#./}"
  if grep -qxF "$(readlink -f "$manifest")" <<<"$WORKSPACE_MEMBERS"; then
    continue
  fi
  check_manifest "$manifest"
done < <(grep -vxF rust/Cargo.toml <<<"$MANIFESTS")

# Remembered only when nothing changed under the check.
if [[ "$(inputs | sha256sum | cut -d' ' -f1)" == "$KEY" ]]; then
  mkdir -p "$PASSED_DIR"
  touch "$PASSED_DIR/$KEY"
  find "$PASSED_DIR" -type f -mtime +60 -delete
fi

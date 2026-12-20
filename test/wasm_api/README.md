/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

# Core Wasm fixtures

The active Wasm API is the Core transport. Reusable guests are under
`test/wasm_api/guests/`; generator and verification tools are under
`test/wasm_api/tools/`; checked-in manifests and host-only fixtures are under
`test/wasm_api/data/`.

The policy/runtime fixture is pinned to the Wasmtime release in
[`rts/wasm/wasmtime.version`](../../rts/wasm/wasmtime.version). The checked-in
`data/runtime_spike.wast` is a host-independent smoke test:

The engine CMake dependency downloads or consumes the checksum-pinned Wasmtime
42.0.1 C API SDK. The exact ASAN build is:

```text
./docker-build-v2/build.sh linux -DUSE_ASAN=ON
```

`data/host_scalar.wat` is the Core-Wasm import fixture. Unknown imports and
invalid module policy are rejected before instantiation; the runtime never
falls back to a command-line Wasm executable.

`runtime_spike.wast` remains a host-independent CLI smoke fixture:

```text
wasmtime --version                 # must report 42.0.1
wasmtime wast test/wasm_api/data/runtime_spike.wast
```

In-engine archive discovery uses optional `LuaRules/wasm/manifest.txt` from the
game VFS and `LuaGaia/wasm/manifest.txt` from the map VFS. Each manifest uses
the tested `module(name, path, environment, order[, interface-version])`
format; packages should write the explicit `1.0.0` interface version. Omitting
the fifth field is retained only for compatibility with early manifests and
means the current host interface.

The Core parity guest is generated from the canonical API test specification:

```bash
python3 test/wasm_api/guests/parity_guest/generate_probe.py
cargo build --manifest-path test/wasm_api/guests/parity_guest/Cargo.toml \
  --target wasm32-unknown-unknown --release --features core,core_rules_synced
python3 rts/wasm/verify_codegen.py
```

`core_benchmark_suite_guest` contains the transport and workload benchmark
guests used by `test/native_api_parity/run_benchmarks_core.py`. Fuel and epoch
interruption are diagnostic opt-in controls; throughput-first gameplay
measurements leave them disabled.

The repository-owned RmlUi menu smoke fixture is in
[`data/rml_menu_fixture`](data/rml_menu_fixture). It exercises the menu
environment's RmlUi import surface and provides shared RML/RCSS/SVG content
for Core-WASM and native menu modules. Its `transition/` subfixture also runs
two complete menu -> game -> menu cycles with an engine-generated map and no
map archive. The fixture README contains the reproducible commands and archive
layouts. [`data/menu_match_return`](data/menu_match_return) is a spring-sdk menu
that stays through two ordinary matches with that game and checks what it changed
while hidden: a data binding's template and its distance-field text choice.

The typed rules-param regression builds its own guest and runs all five scopes against the
headless engine. Rebuild the engine first after changing host bindings, then run:

```bash
python3 test/wasm_api/check_rules_params.py
```

It covers bool/float/string round trips (including empty and long UTF-8 strings), missing and
private values in synced code, size retries, and the allocation-free game float getter's
value/type errors. This synced fixture does not test UI visibility filtering.

The mixed weapon-target regression loads two rules-synced modules, one exporting the batched
`AllowWeaponTargets` and one only `AllowWeaponTarget`, and checks that every target of every
batch still reaches the second module:

```bash
python3 test/wasm_api/check_weapon_targets_mixed.py
```
Use `--spring /path/to/spring-headless` to select another engine build.

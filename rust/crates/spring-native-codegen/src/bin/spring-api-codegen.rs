//! Maintainer/CI entry point for normalized Spring API generation.

use anyhow::{Context, Result, anyhow};
use heck::ToSnakeCase;
use spring_native_codegen::{
    CodeGenerator, annotations, callins, extract_api_version,
    manifest::API_DEFINITIONS,
    model::{ApiModel, ValidationMode},
    render_core_native,
};
use std::{
    env, fs,
    path::{Path, PathBuf},
};

mod model {
    pub use spring_native_codegen::model::*;
}
#[path = "../callin_semantics.rs"]
mod callin_semantics;
#[path = "../render_core_wasm.rs"]
mod render_core_wasm;
#[path = "../render_core_wasm_borrowed_host.rs"]
mod render_core_wasm_borrowed_host;
#[path = "../render_core_wasm_callin_coverage.rs"]
mod render_core_wasm_callin_coverage;
#[path = "../render_core_wasm_callin_exec.rs"]
mod render_core_wasm_callin_exec;
#[path = "../render_core_wasm_callin_scratch.rs"]
mod render_core_wasm_callin_scratch;
#[path = "../render_core_wasm_callins.rs"]
mod render_core_wasm_callins;
#[path = "../render_core_wasm_dynamic_input_guest.rs"]
mod render_core_wasm_dynamic_input_guest;
#[path = "../render_core_wasm_dynamic_input_host.rs"]
mod render_core_wasm_dynamic_input_host;
#[path = "../render_core_wasm_dynamic_output_guest.rs"]
mod render_core_wasm_dynamic_output_guest;
#[path = "../render_core_wasm_dynamic_output_host.rs"]
mod render_core_wasm_dynamic_output_host;
#[path = "../render_core_wasm_guest.rs"]
mod render_core_wasm_guest;
#[path = "../render_core_wasm_host.rs"]
mod render_core_wasm_host;
#[path = "../render_core_wasm_option_host.rs"]
mod render_core_wasm_option_host;
#[path = "../render_core_wasm_owned_guest.rs"]
mod render_core_wasm_owned_guest;
#[path = "../render_core_wasm_registry.rs"]
mod render_core_wasm_registry;
#[path = "../render_core_wasm_variable_guest.rs"]
mod render_core_wasm_variable_guest;
#[path = "../render_core_wasm_variable_host.rs"]
mod render_core_wasm_variable_host;
#[path = "../render_core_wasm_variable_io_guest.rs"]
mod render_core_wasm_variable_io_guest;
#[path = "../render_core_wasm_variable_io_host.rs"]
mod render_core_wasm_variable_io_host;
#[path = "../render_core_wasm_variable_output_host.rs"]
mod render_core_wasm_variable_output_host;
#[path = "../render/core/shared/wire.rs"]
mod render_core_wasm_wire;
#[path = "../render_sdk_callins.rs"]
mod render_sdk_callins;
#[path = "../render_sdk_wasm.rs"]
mod render_sdk_wasm;

fn main() {
    if let Err(error) = run() {
        eprintln!("spring-api-codegen: {error:#}");
        std::process::exit(1);
    }
}

fn run() -> Result<()> {
    let arguments = Arguments::parse(env::args().skip(1))?;
    let root = arguments.root.canonicalize().with_context(|| {
        format!(
            "failed to resolve repository root {}",
            arguments.root.display()
        )
    })?;
    let api_dir = root.join("rts/NativeInterface/api");
    let include_dirs = vec![api_dir.clone(), root.join("rts")];
    let codegen = CodeGenerator::with_repository_root(&root)
        .context("initializing libclang and auditing Lua loaders")?;

    let mut modules = Vec::new();
    for definition in API_DEFINITIONS {
        if let Some(only) = &arguments.only
            && only != definition.module
        {
            continue;
        }
        let header = api_dir.join(definition.header);
        let module = codegen
            .semantic_module(
                &header,
                &include_dirs,
                definition.api_struct,
                definition.module,
            )
            .with_context(|| format!("semantic model for {}", definition.module))?;
        modules.push(module);
    }
    if modules.is_empty() {
        return Err(anyhow!("no API modules selected"));
    }

    let callin_path = api_dir.join("Callins.def");
    let callin_header = root.join("rts/NativeInterface/NativeInterfaceEventClient.h");
    callins::validate_names(&callin_path, &callin_header)?;
    let callin_model = callins::parse(&callin_path)?;
    callins::validate_synced_environments(&callin_model, &root.join("rts/Lua/LuaHandleSynced.h"))?;
    let version = extract_api_version(&api_dir.join("Common.h"))?;
    let mut model = ApiModel {
        model_version: 1,
        native_api_version: Some([version.0, version.1, version.2]),
        modules,
        callins: callin_model,
    };
    callin_semantics::normalize(&mut model)?;
    callins::validate_model(&model.callins, &model)?;

    let annotations_path = api_dir.join("WasmAnnotations.def");
    let annotations = annotations::parse(&annotations_path)?;
    annotations::apply(&mut model, &annotations)?;
    let validation = model.validate(ValidationMode::Report);
    if arguments.strict {
        model.validate(ValidationMode::Strict)?;
        let ledger_path = root.join("test/native_api_parity/parity_ledger.json");
        let ledger: serde_json::Value = serde_json::from_str(
            &fs::read_to_string(&ledger_path)
                .with_context(|| format!("read parity ledger {}", ledger_path.display()))?,
        )?;
        let parity_dir = root.join("test/native_api_parity");
        let spec: serde_json::Value =
            serde_json::from_str(&fs::read_to_string(parity_dir.join("api_tests.json"))?)?;
        let mut test_ids = std::collections::BTreeSet::new();
        for include in spec["includes"].as_array().into_iter().flatten() {
            let value: serde_json::Value = serde_json::from_str(&fs::read_to_string(
                parity_dir.join(include.as_str().context("parity include must be a path")?),
            )?)?;
            for test in value["tests"].as_array().into_iter().flatten() {
                test_ids.insert(
                    test["id"]
                        .as_str()
                        .context("parity test must have an id")?
                        .to_owned(),
                );
            }
        }
        let surface: serde_json::Value =
            serde_json::from_str(&fs::read_to_string(parity_dir.join("surface_tests.json"))?)?;
        for test in surface["tests"].as_array().into_iter().flatten() {
            test_ids.insert(
                test["id"]
                    .as_str()
                    .context("surface test must have an id")?
                    .to_owned(),
            );
        }
        for (identity, entry) in ledger["functions"]
            .as_object()
            .context("ledger functions must be an object")?
        {
            for test in entry["tests"].as_array().into_iter().flatten() {
                let test = test.as_str().context("ledger test must be an id")?;
                if !test_ids.contains(test) {
                    return Err(anyhow!("{identity}: stale parity test identity {test}"));
                }
            }
        }
        for module in &model.modules {
            for function in &module.functions {
                let identity = format!("{}.{}", module.name, function.name);
                let entry = &ledger["functions"][&identity];
                let level = entry["level"].as_str().unwrap_or("untested");
                if !entry["grandfathered"].as_bool().unwrap_or(false)
                    && level != "verified"
                    && level != "exempt"
                {
                    return Err(anyhow!(
                        "{identity}: new API has no verified parity evidence or reviewed exemption"
                    ));
                }
            }
        }

        if arguments.only.is_none() {
            let core_callin_errors = render_core_wasm_callin_coverage::coverage_errors(&model)?;
            if !core_callin_errors.is_empty() {
                return Err(anyhow!(
                    "Core Wasm callin coverage is incomplete:\n{}",
                    core_callin_errors.join("\n")
                ));
            }
            let core_callout_errors = render_core_wasm_registry::coverage_errors(&model);
            if !core_callout_errors.is_empty() {
                return Err(anyhow!(
                    "Core Wasm callout coverage is incomplete:\n{}",
                    core_callout_errors.join("\n")
                ));
            }
        }
    }

    fs::create_dir_all(&arguments.output)?;
    write(
        &arguments.output.join("model.json"),
        &model.to_pretty_json()?,
    )?;
    write(
        &arguments.output.join("WasmCalloutRegistry.h"),
        &render_core_native::render_registry(&model),
    )?;
    write(
        &arguments.output.join("NativeApiSlots.h"),
        &render_core_native::render_native_api_slots(&model),
    )?;
    write(
        &arguments.output.join("WasmCallinRegistry.h"),
        &render_core_native::render_callin_registry(&model),
    )?;
    write(
        &arguments.output.join("callins.json"),
        &(serde_json::to_string_pretty(&model.callins)? + "\n"),
    )?;

    write(
        &arguments.output.join("core-abi.json"),
        &render_core_wasm::render_json(&model)?,
    )?;
    write(
        &arguments.output.join("core-callin-plan.json"),
        &render_core_wasm_callins::render_json(&model)?,
    )?;
    write(
        &arguments
            .output
            .join("core-callin-executable-coverage.json"),
        &render_core_wasm_callin_coverage::render_json(&model)?,
    )?;
    write(
        &arguments.output.join("WasmCoreGeneratedCallinBindings.h"),
        &render_core_wasm_callin_exec::render_header(&model),
    )?;
    write(
        &arguments.output.join("WasmCoreGeneratedCallinBindings.cpp"),
        &render_core_wasm_callin_exec::render_cpp(&model),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedScratchCallinBindings.h"),
        &render_core_wasm_callin_scratch::render_header(&model),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedScratchCallinBindings.cpp"),
        &render_core_wasm_callin_scratch::render_cpp(&model),
    )?;
    write(
        &arguments.output.join("WasmCoreAbiInventory.h"),
        &render_core_wasm::render_inventory_header(&model),
    )?;
    write(
        &arguments.output.join("WasmCoreGeneratedRegistry.h"),
        &render_core_wasm_registry::render(&model),
    )?;
    write(
        &arguments.output.join("core-executable-coverage.json"),
        &render_core_wasm_registry::render_coverage_json(&model)?,
    )?;
    write(
        &arguments.output.join("WasmCoreGeneratedBindings.h"),
        &render_core_wasm_host::render_header(),
    )?;
    write(
        &arguments.output.join("WasmCoreGeneratedBindings.cpp"),
        &render_core_wasm_host::render_cpp(&model),
    )?;
    let fixed_host_dir = arguments.output.join("host/core/fixed");
    if fixed_host_dir.exists() {
        fs::remove_dir_all(&fixed_host_dir)
            .with_context(|| format!("removing {}", fixed_host_dir.display()))?;
    }
    fs::create_dir_all(&fixed_host_dir)?;
    for module in &model.modules {
        write(
            &fixed_host_dir.join(format!("{}.cpp", module.name.to_snake_case())),
            &render_core_wasm_host::render_module_cpp(&model, &module.name),
        )?;
    }
    write(
        &arguments.output.join("WasmCoreGeneratedOptionBindings.h"),
        &render_core_wasm_option_host::render_header(),
    )?;
    write(
        &arguments.output.join("WasmCoreGeneratedOptionBindings.cpp"),
        &render_core_wasm_option_host::render_cpp(&model),
    )?;
    write(
        &arguments.output.join("WasmCoreGeneratedBorrowedBindings.h"),
        &render_core_wasm_borrowed_host::render_header(),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedBorrowedBindings.cpp"),
        &render_core_wasm_borrowed_host::render_cpp(&model),
    )?;

    // Variable-input production lowering is layered: nested dynamic records are
    // the fallback, ordinary adaptation handles pointer tables/fixed records,
    // and borrowed bindings registered later shadow both whenever zero-copy is
    // safe. Outputs remain caller-owned.
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedDynamicInputBindings.h"),
        &render_core_wasm_dynamic_input_host::render_header(),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedDynamicInputBindings.cpp"),
        &render_core_wasm_dynamic_input_host::render_cpp(&model),
    )?;
    write(
        &arguments.output.join("WasmCoreGeneratedVariableBindings.h"),
        &render_core_wasm_variable_host::render_header(),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedVariableBindings.cpp"),
        &render_core_wasm_variable_host::render_cpp(&model),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedVariableOutputBindings.h"),
        &render_core_wasm_variable_output_host::render_header(),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedVariableOutputBindings.cpp"),
        &render_core_wasm_variable_output_host::render_cpp(&model),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedDynamicOutputBindings.h"),
        &render_core_wasm_dynamic_output_host::render_header(),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedDynamicOutputBindings.cpp"),
        &render_core_wasm_dynamic_output_host::render_cpp(&model),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedVariableIoBindings.h"),
        &render_core_wasm_variable_io_host::render_header(),
    )?;
    write(
        &arguments
            .output
            .join("WasmCoreGeneratedVariableIoBindings.cpp"),
        &render_core_wasm_variable_io_host::render_cpp(&model),
    )?;

    let sdk_dir = arguments.output.join("sdk");
    fs::create_dir_all(&sdk_dir)?;
    let owned_sdk = render_core_wasm_owned_guest::render(&model);
    let environment_sdk = render_core_wasm_owned_guest::render_environment_modules(&model);
    if arguments.strict {
        let owned_errors =
            render_core_wasm_owned_guest::coverage_errors(&model, &owned_sdk, &environment_sdk);
        if !owned_errors.is_empty() {
            return Err(anyhow!(
                "Core owned environment surface is incomplete:\n{}",
                owned_errors.join("\n")
            ));
        }
    }
    write(
        &sdk_dir.join("core_generated.rs"),
        &render_core_wasm_guest::render(&model),
    )?;
    write(
        &sdk_dir.join("core_borrowed.rs"),
        &render_core_wasm_borrowed_host::render_rust(&model),
    )?;
    write(
        &sdk_dir.join("core_variable.rs"),
        &render_core_wasm_variable_guest::render(&model),
    )?;
    write(
        &sdk_dir.join("core_variable_io.rs"),
        &render_core_wasm_variable_io_guest::render(),
    )?;
    write(
        &sdk_dir.join("core_dynamic_input.rs"),
        &render_core_wasm_dynamic_input_guest::render(&model),
    )?;
    write(
        &sdk_dir.join("core_dynamic_output.rs"),
        &render_core_wasm_dynamic_output_guest::render(&model),
    )?;
    write(
        &sdk_dir.join("core_owned.rs"),
        &render_core_wasm_owned_guest::render_owned_prelude(),
    )?;
    let owned_dir = sdk_dir.join("core_owned");
    fs::create_dir_all(&owned_dir)?;
    for (module_name, module_source) in render_core_wasm_owned_guest::render_owned_shards(&model) {
        write(&owned_dir.join(format!("{module_name}.rs")), &module_source)?;
    }
    write(
        &sdk_dir.join("core_owned_footer.rs"),
        &render_core_wasm_owned_guest::render_owned_footer(&model),
    )?;
    write(&sdk_dir.join("core_environments.rs"), &environment_sdk)?;
    let wasm_extra = render_sdk_wasm::render(&model, &owned_sdk)?;
    let scoped = spring_native_codegen::render_sdk::render(
        &codegen,
        &root,
        &model,
        &owned_sdk,
        &wasm_extra,
    )?;
    if arguments.strict && !scoped.missing.is_empty() {
        return Err(anyhow!(
            "Scoped SDK adapters are incomplete:\n{}",
            scoped.missing.join("\n")
        ));
    }
    write(&sdk_dir.join("scoped_types.rs"), &scoped.types)?;
    write(&sdk_dir.join("scoped_types_wasm.rs"), &scoped.wasm_types)?;
    write(&sdk_dir.join("scoped_api.rs"), &scoped.api)?;
    write(&sdk_dir.join("scoped_native.rs"), &scoped.native)?;
    write(&sdk_dir.join("scoped_coverage.json"), &scoped.coverage)?;
    write(&sdk_dir.join("scoped_wasm.rs"), &wasm_extra)?;
    let (scoped_callins, callin_coverage, callin_smoke) = render_sdk_callins::render(&model)?;
    write(&sdk_dir.join("scoped_callins.rs"), &scoped_callins)?;
    write(
        &sdk_dir.join("scoped_callin_coverage.json"),
        &callin_coverage,
    )?;
    write(
        &sdk_dir.join("scoped_callin_exports_test.rs"),
        &callin_smoke,
    )?;
    write(
        &sdk_dir.join("scoped_native_callins.rs"),
        &spring_native_codegen::render_sdk::render_native_callins(&codegen, &root, &model)?,
    )?;
    write(
        &sdk_dir.join("core_callins.rs"),
        &render_core_wasm_callin_exec::render_rust(&model),
    )?;
    write(
        &sdk_dir.join("core_callins_scratch.rs"),
        &render_core_wasm_callin_scratch::render_rust(&model),
    )?;

    let summary = model.summary();
    let core_summary = render_core_wasm::plan(&model);
    let mut report_value = serde_json::to_value(&summary)?;
    report_value["parity"] = render_core_wasm_registry::parity_summary(&model);
    let mut report = serde_json::to_string_pretty(&report_value)?;
    report.push('\n');
    report.push_str(&format!(
        "\n# core-wasm planning\nautomatic={} manual={} unsupported={}\n",
        core_summary.automatic_count, core_summary.manual_count, core_summary.unsupported_count,
    ));
    if let Err(error) = validation {
        report.push_str("\n# report-mode validation findings\n");
        report.push_str(&error.to_string());
        report.push('\n');
    }
    write(&arguments.output.join("generation-report.json"), &report)?;
    eprintln!(
        "generated {} modules / {} functions ({} unsupported); Core plan: {} automatic / {} manual / {} unsupported",
        summary.modules,
        summary.functions,
        summary.unsupported,
        core_summary.automatic_count,
        core_summary.manual_count,
        core_summary.unsupported_count,
    );
    Ok(())
}

fn write(path: &Path, content: &str) -> Result<()> {
    fs::write(path, content).with_context(|| format!("writing {}", path.display()))
}

struct Arguments {
    root: PathBuf,
    output: PathBuf,
    strict: bool,
    only: Option<String>,
}

impl Arguments {
    fn parse(values: impl Iterator<Item = String>) -> Result<Self> {
        let mut root = PathBuf::from(".");
        let mut output = PathBuf::from("rts/wasm/generated");
        let mut strict = false;
        let mut only = None;
        let values = values.collect::<Vec<_>>();
        let mut index = 0;
        while index < values.len() {
            match values[index].as_str() {
                "--root" => {
                    index += 1;
                    root = PathBuf::from(values.get(index).context("--root needs a path")?);
                }
                "--output" => {
                    index += 1;
                    output =
                        PathBuf::from(values.get(index).context("--output needs a path")?.clone());
                }
                "--only" => {
                    index += 1;
                    only = Some(values.get(index).context("--only needs a module")?.clone());
                }
                "--strict" => strict = true,
                "--help" | "-h" => {
                    println!(
                        "Usage: spring-api-codegen [--root PATH] [--output DIR] [--only MODULE] [--strict]"
                    );
                    std::process::exit(0);
                }
                value => return Err(anyhow!("unknown argument {value}")),
            }
            index += 1;
        }
        Ok(Self {
            root,
            output,
            strict,
            only,
        })
    }
}

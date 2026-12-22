//! Explicit semantic lowering exceptions.

use anyhow::{Context, Result, anyhow};
use std::{collections::BTreeSet, path::Path};

use crate::model::{ApiModel, Environment, LoweringStatus};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Manual,
    Exclude,
    SyncedOnly,
    UnsyncedOnly,
    /// Not in the menu or the intro, which run without a world.
    InGameOnly,
    /// Import the function under another Wasm name, given in place of the reason.
    ImportName,
    /// The call has effects beyond its result: a Wasm guest's retry with a larger output buffer
    /// gets the first run's outputs.
    RunsOnce,
}

impl Kind {
    /// Where a function is offered, how it is lowered or named, or how often it runs. A function
    /// may have one annotation of each sort.
    const fn sort(self) -> u8 {
        match self {
            Self::SyncedOnly | Self::UnsyncedOnly | Self::InGameOnly => 1,
            Self::RunsOnce => 2,
            Self::Manual | Self::Exclude | Self::ImportName => 0,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Annotation {
    pub kind: Kind,
    pub module: String,
    pub function: String,
    pub reason: String,
}

pub fn parse(path: &Path) -> Result<Vec<Annotation>> {
    let text = std::fs::read_to_string(path)
        .with_context(|| format!("failed to read annotations {}", path.display()))?;
    let mut result = Vec::new();
    for (line_number, line) in text.lines().enumerate() {
        let line = line.trim();
        if line.is_empty()
            || line.starts_with('#')
            || line.starts_with("/*")
            || line.starts_with('*')
        {
            continue;
        }
        let (kind, body) = line.split_once('(').ok_or_else(|| {
            anyhow!(
                "{}:{}: expected MANUAL(...), EXCLUDE(...), SYNCED_ONLY(...), UNSYNCED_ONLY(...), IN_GAME_ONLY(...), IMPORT_NAME(...) or RUNS_ONCE(...)",
                path.display(),
                line_number + 1
            )
        })?;
        let fields = body
            .strip_suffix(')')
            .ok_or_else(|| anyhow!("{}:{}: missing ')'", path.display(), line_number + 1))?
            .splitn(3, ',')
            .map(str::trim)
            .collect::<Vec<_>>();
        if fields.len() != 3 || fields.iter().any(|field| field.is_empty()) {
            return Err(anyhow!(
                "{}:{}: annotations require module, function and reason",
                path.display(),
                line_number + 1
            ));
        }
        let kind = match kind {
            "MANUAL" => Kind::Manual,
            "EXCLUDE" => Kind::Exclude,
            "SYNCED_ONLY" => Kind::SyncedOnly,
            "UNSYNCED_ONLY" => Kind::UnsyncedOnly,
            "IN_GAME_ONLY" => Kind::InGameOnly,
            "IMPORT_NAME" => Kind::ImportName,
            "RUNS_ONCE" => Kind::RunsOnce,
            _ => {
                return Err(anyhow!(
                    "{}:{}: unknown annotation {kind}",
                    path.display(),
                    line_number + 1
                ));
            }
        };
        result.push(Annotation {
            kind,
            module: fields[0].to_string(),
            function: fields[1].to_string(),
            reason: fields[2].to_string(),
        });
    }
    Ok(result)
}

/// Apply explicit exceptions and return the excluded function identities.
///
/// Annotation files are part of the generator's source of truth.  A typo in
/// either the module or function name must therefore fail generation instead
/// of silently leaving a declaration with the wrong lowering status.
pub fn apply(model: &mut ApiModel, annotations: &[Annotation]) -> Result<Vec<(String, String)>> {
    let mut excluded = Vec::new();
    let mut seen = BTreeSet::new();
    for annotation in annotations {
        let identity = (
            annotation.kind.sort(),
            annotation.module.as_str(),
            annotation.function.as_str(),
        );
        if !seen.insert(identity) {
            return Err(anyhow!(
                "duplicate Wasm annotation for {}::{}",
                annotation.module,
                annotation.function
            ));
        }
        let module = model
            .modules
            .iter_mut()
            .find(|module| module.name == annotation.module)
            .ok_or_else(|| {
                anyhow!(
                    "Wasm annotation references unknown module {}",
                    annotation.module
                )
            })?;
        let function = module
            .functions
            .iter_mut()
            .find(|function| function.name == annotation.function)
            .ok_or_else(|| {
                anyhow!(
                    "Wasm annotation references unknown function {}::{}",
                    annotation.module,
                    annotation.function
                )
            })?;
        match annotation.kind {
            Kind::Manual => {
                function.status = LoweringStatus::Manual;
                function.notes.push(annotation.reason.clone());
            }
            Kind::Exclude => {
                excluded.push((module.name.clone(), function.name.clone()));
            }
            Kind::SyncedOnly => {
                function
                    .environments
                    .retain(|environment| environment.is_synced());
                function.notes.push(annotation.reason.clone());
            }
            Kind::UnsyncedOnly => {
                function
                    .environments
                    .retain(|environment| !environment.is_synced());
                function.notes.push(annotation.reason.clone());
            }
            Kind::InGameOnly => {
                function.environments.retain(|environment| {
                    !matches!(environment, Environment::Menu | Environment::Intro)
                });
                function.notes.push(annotation.reason.clone());
            }
            Kind::ImportName => {
                let name = &annotation.reason;
                if !name
                    .chars()
                    .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '-')
                {
                    return Err(anyhow!(
                        "IMPORT_NAME for {}::{} must be kebab-case, got {name}",
                        annotation.module,
                        annotation.function
                    ));
                }
                function.import_name = Some(name.clone());
            }
            Kind::RunsOnce => {
                function.runs_once = true;
                function.notes.push(annotation.reason.clone());
            }
        }
    }
    for (module, function) in &excluded {
        if let Some(api) = model.modules.iter_mut().find(|api| api.name == *module) {
            api.functions
                .retain(|candidate| candidate.name != *function);
        }
    }
    for module in &model.modules {
        let mut imports = BTreeSet::new();
        for function in &module.functions {
            if !imports.insert(function.wasm_import_name()) {
                return Err(anyhow!(
                    "two {} functions share the Wasm import name {}",
                    module.name,
                    function.wasm_import_name()
                ));
            }
        }
    }
    Ok(excluded)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    #[test]
    fn parses_reasons_with_commas() {
        let mut path = std::env::temp_dir();
        path.push(format!("recoil-annotations-{}.def", std::process::id()));
        let mut file = std::fs::File::create(&path).unwrap();
        writeln!(file, "MANUAL(gfx, Submit, host callback, bounded re-entry)").unwrap();
        let annotations = parse(&path).unwrap();
        assert_eq!(annotations[0].reason, "host callback, bounded re-entry");
        let _ = std::fs::remove_file(path);
    }

    fn model_with_function() -> ApiModel {
        ApiModel {
            model_version: 1,
            native_api_version: None,
            modules: vec![crate::model::ApiModule {
                name: "synthetic".to_string(),
                interface_version: "1.0".to_string(),
                functions: vec![crate::model::FunctionModel {
                    name: "Call".to_string(),
                    query: "CallQuery".to_string(),
                    result: "CallResult".to_string(),
                    inputs: Vec::new(),
                    outputs: Vec::new(),
                    environments: std::collections::BTreeSet::from([
                        crate::model::Environment::RulesSynced,
                    ]),
                    mutating: false,
                    visibility_sensitive: false,
                    status: LoweringStatus::Automatic,
                    notes: Vec::new(),
                    import_name: None,
                    runs_once: false,
                }],
                records: Vec::new(),
                enums: Vec::new(),
            }],
            callins: Vec::new(),
        }
    }

    #[test]
    fn import_name_renames_the_import_and_rejects_clashes() {
        let mut model = model_with_function();
        let rename = |name: &str| Annotation {
            kind: Kind::ImportName,
            module: "synthetic".to_string(),
            function: "Call".to_string(),
            reason: name.to_string(),
        };
        apply(&mut model, &[rename("call-v2")]).unwrap();
        assert_eq!(model.modules[0].functions[0].wasm_import_name(), "call-v2");

        let mut model = model_with_function();
        let mut legacy = model.modules[0].functions[0].clone();
        legacy.name = "CallLegacy".to_string();
        model.modules[0].functions.push(legacy);
        let clash = Annotation {
            function: "CallLegacy".to_string(),
            ..rename("call")
        };
        let error = apply(&mut model, &[clash]).unwrap_err();
        assert!(error.to_string().contains("share the Wasm import name"));
        assert!(apply(&mut model_with_function(), &[rename("Call_2")]).is_err());
    }

    #[test]
    fn rejects_annotations_for_unknown_declarations() {
        let mut model = model_with_function();
        let annotations = vec![Annotation {
            kind: Kind::Manual,
            module: "missing".to_string(),
            function: "Call".to_string(),
            reason: "test".to_string(),
        }];
        let error = apply(&mut model, &annotations).unwrap_err();
        assert!(error.to_string().contains("unknown module"));

        let annotations = vec![Annotation {
            kind: Kind::Manual,
            module: "synthetic".to_string(),
            function: "Missing".to_string(),
            reason: "test".to_string(),
        }];
        let error = apply(&mut model, &annotations).unwrap_err();
        assert!(error.to_string().contains("unknown function"));
    }

    #[test]
    fn in_game_only_joins_manual_and_drops_the_menu_and_intro() {
        let mut model = model_with_function();
        model.modules[0].functions[0].environments = Environment::ALL.into_iter().collect();
        let annotation = |kind| Annotation {
            kind,
            module: "synthetic".to_string(),
            function: "Call".to_string(),
            reason: "test".to_string(),
        };
        apply(
            &mut model,
            &[annotation(Kind::Manual), annotation(Kind::InGameOnly)],
        )
        .unwrap();
        let function = &model.modules[0].functions[0];
        assert_eq!(function.status, LoweringStatus::Manual);
        assert!(!function.environments.contains(&Environment::Menu));
        assert!(!function.environments.contains(&Environment::Intro));
        assert_eq!(function.environments.len(), Environment::ALL.len() - 2);

        // two limits on one function would hide each other
        let limits = [annotation(Kind::UnsyncedOnly), annotation(Kind::InGameOnly)];
        assert!(apply(&mut model_with_function(), &limits).is_err());
    }

    #[test]
    fn runs_once_joins_the_other_sorts() {
        let annotation = |kind| Annotation {
            kind,
            module: "synthetic".to_string(),
            function: "Call".to_string(),
            reason: "test".to_string(),
        };
        let mut model = model_with_function();
        apply(
            &mut model,
            &[
                annotation(Kind::UnsyncedOnly),
                annotation(Kind::RunsOnce),
                annotation(Kind::Manual),
            ],
        )
        .unwrap();
        assert!(model.modules[0].functions[0].runs_once);
        assert!(!model_with_function().modules[0].functions[0].runs_once);
        let twice = [annotation(Kind::RunsOnce), annotation(Kind::RunsOnce)];
        assert!(apply(&mut model_with_function(), &twice).is_err());
    }

    #[test]
    fn rejects_duplicate_annotations() {
        let mut model = model_with_function();
        let annotations = vec![
            Annotation {
                kind: Kind::Manual,
                module: "synthetic".to_string(),
                function: "Call".to_string(),
                reason: "first".to_string(),
            },
            Annotation {
                kind: Kind::Exclude,
                module: "synthetic".to_string(),
                function: "Call".to_string(),
                reason: "second".to_string(),
            },
        ];
        let error = apply(&mut model, &annotations).unwrap_err();
        assert!(error.to_string().contains("duplicate"));
    }
}

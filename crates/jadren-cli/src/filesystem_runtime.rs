//! Reviewed private Windows retained-handle upload boundary.
//! Initial implementation is separate from platform/runtime acceptance evidence.

use jadren_jir::{Linkage, Module};

#[cfg(any(windows, target_os = "linux"))]
use std::path::Path;
#[cfg(windows)]
use std::{ffi::OsString, fs, path::PathBuf, process::Command};

const SYMBOLS: [&str; 11] = [
    "filesystem_root_open_exact",
    "filesystem_upload_begin_exact",
    "filesystem_upload_write_exact",
    "filesystem_upload_seal",
    "filesystem_upload_publish_exact",
    "filesystem_upload_abort",
    "filesystem_upload_close",
    "filesystem_root_close",
    "filesystem_read_open_exact",
    "filesystem_read_at_exact",
    "filesystem_read_close",
];

pub(crate) fn requires_runtime(module: &Module) -> bool {
    module.functions.iter().any(|function| {
        function.linkage == Linkage::Import && SYMBOLS.contains(&function.name.as_str())
    })
}

/// Other targets fail before code generation rather than receiving path fallback.
pub(crate) fn validate_target(module: &Module, target: &str) -> Result<(), String> {
    if target != "x86_64-pc-windows-msvc"
        && let Some(function) = module.functions.iter().find(|function| {
            function.linkage == Linkage::Import && SYMBOLS.contains(&function.name.as_str())
        })
    {
        return Err(format!(
            "`{}` is unsupported for native target `{target}`; the reviewed private filesystem profile requires x86_64-pc-windows-msvc and local fixed NTFS",
            function.name
        ));
    }
    Ok(())
}

#[cfg(windows)]
struct SdkProfile {
    includes: Vec<PathBuf>,
    kernel32: PathBuf,
}

#[cfg(windows)]
const HEADER_ENVIRONMENT: [&str; 7] = [
    "CPATH",
    "C_INCLUDE_PATH",
    "CPLUS_INCLUDE_PATH",
    "OBJC_INCLUDE_PATH",
    "OBJCPLUS_INCLUDE_PATH",
    "INCLUDE",
    "CCC_OVERRIDE_OPTIONS",
];

/// -nostdinc does not suppress Clang's environment include directories.
/// Sanitize only this child command; preserve the caller's global environment.
#[cfg(windows)]
fn compile_command(path: &Path) -> Command {
    let mut command = Command::new(path);
    for variable in HEADER_ENVIRONMENT {
        command.env_remove(variable);
    }
    command
}

#[cfg(windows)]
fn compile_runtime(path: &Path, arguments: &[OsString]) -> Result<(), String> {
    let output = compile_command(path)
        .args(arguments)
        .output()
        .map_err(|error| {
            format!(
                "failed to compile the private filesystem runtime with `{}`: {error}",
                path.display()
            )
        })?;
    if !output.status.success() {
        return Err(format!(
            "failed to compile the private filesystem runtime with `{}` ({}): {}{}",
            path.display(),
            output.status,
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        ));
    }
    Ok(())
}

#[cfg(windows)]
fn selected_path(variable: &str, default: &str) -> Result<PathBuf, String> {
    let path = std::env::var_os(variable)
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from(default));
    if !path.is_absolute() {
        return Err(format!(
            "filesystem SDK discovery requires an absolute `{variable}` path"
        ));
    }
    Ok(path)
}

/// Build-time inputs only; do not change the global INCLUDE/LIB/PATH environment.
#[cfg(windows)]
fn sdk_profile(sdk_root: &Path, msvc_include: &Path) -> Result<SdkProfile, String> {
    if !sdk_root.is_absolute() || !msvc_include.is_absolute() {
        return Err("filesystem SDK discovery requires absolute SDK/MSVC paths".to_owned());
    }
    let include = sdk_root.join("Include").join("10.0.26100.0");
    let msvc_version = msvc_include.parent().and_then(Path::file_name);
    if msvc_include.file_name() != Some(std::ffi::OsStr::new("include"))
        || msvc_version != Some(std::ffi::OsStr::new("14.44.35207"))
    {
        return Err("filesystem SDK discovery requires MSVC14.44.35207/include".to_owned());
    }
    let kernel32 = sdk_root
        .join("Lib")
        .join("10.0.26100.0")
        .join("um")
        .join("x64")
        .join("kernel32.lib");
    // Check the selected profile before creating a C/object output. Transitive
    // SDK declaration and layout checks are then enforced by the real compiler.
    for (path, label) in [
        (
            include.join("um").join("Windows.h"),
            "SDK26100 um/Windows.h",
        ),
        (
            include.join("um").join("winternl.h"),
            "SDK26100 um/winternl.h",
        ),
        (
            include.join("shared").join("ntstatus.h"),
            "SDK26100 shared/ntstatus.h",
        ),
        (
            include.join("ucrt").join("corecrt.h"),
            "SDK26100 ucrt/corecrt.h",
        ),
        (
            msvc_include.join("excpt.h"),
            "MSVC14.44.35207/include/excpt.h",
        ),
        (
            msvc_include.join("stdint.h"),
            "MSVC14.44.35207/include/stdint.h",
        ),
        (kernel32.clone(), "SDK26100 um/x64/kernel32.lib"),
    ] {
        if !path.is_file() {
            return Err(format!(
                "filesystem SDK discovery is missing {label}; configure JADREN_FILESYSTEM_SDK_ROOT and JADREN_FILESYSTEM_MSVC_INCLUDE for the reviewed build profile"
            ));
        }
    }
    Ok(SdkProfile {
        includes: ["ucrt", "shared", "um"]
            .into_iter()
            .map(|name| include.join(name))
            .chain(std::iter::once(msvc_include.to_owned()))
            .collect(),
        kernel32,
    })
}

/// Used only after verified imports select this separate private runtime.
#[cfg(windows)]
pub(crate) fn build(output: &Path) -> Result<Vec<PathBuf>, String> {
    let llvm_prefix = super::verify_llvm_toolchain()?;
    let profile = sdk_profile(
        &selected_path(
            "JADREN_FILESYSTEM_SDK_ROOT",
            "C:/Program Files (x86)/Windows Kits/10",
        )?,
        &selected_path(
            "JADREN_FILESYSTEM_MSVC_INCLUDE",
            "C:/Program Files/Microsoft Visual Studio/2022/Community/VC/Tools/MSVC/14.44.35207/include",
        )?,
    )?;
    let compiler_include = llvm_prefix
        .join("lib")
        .join("clang")
        .join("22")
        .join("include");
    if !compiler_include.join("stddef.h").is_file() {
        return Err("filesystem SDK discovery is missing LLVM22.1.8 builtin headers".to_owned());
    }
    let source = output.with_extension("filesystem-runtime.c");
    let object = output.with_extension("filesystem-runtime.obj");
    fs::write(&source, include_str!("filesystem_runtime.c"))
        .map_err(|error| format!("failed to write `{}`: {error}", source.display()))?;
    let mut arguments: Vec<OsString> = [
        "--no-default-config",
        "--target=x86_64-pc-windows-msvc",
        "-std=c11",
        "-O2",
        "-ffreestanding",
        "-nostdinc",
        "-fno-builtin",
        "-fno-stack-protector",
        "-Wall",
        "-Wextra",
        "-Werror",
    ]
    .into_iter()
    .map(OsString::from)
    .collect();
    for include in std::iter::once(compiler_include).chain(profile.includes) {
        arguments.push(OsString::from("-isystem"));
        arguments.push(include.into_os_string());
    }
    arguments.extend([
        OsString::from("-c"),
        source.into_os_string(),
        OsString::from("-o"),
        object.as_os_str().to_owned(),
    ]);
    compile_runtime(&llvm_prefix.join("bin").join("clang.exe"), &arguments)?;
    if !object.is_file() {
        return Err("filesystem native compiler succeeded without the runtime object".to_owned());
    }
    // Nt functions are GPA-only from the pinned system module: no ntdll.lib.
    Ok(vec![object, profile.kernel32])
}

#[cfg(target_os = "linux")]
pub(crate) fn build(_output: &Path) -> Result<Vec<std::path::PathBuf>, String> {
    Err(
        "the reviewed private filesystem runtime requires a Windows x64/local fixed NTFS host"
            .to_owned(),
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use jadren_jir::{Function, FunctionId, Type, TypeId};

    fn named_function(name: &str, linkage: Linkage) -> Module {
        Module {
            types: vec![Type::Unit],
            functions: vec![Function {
                id: FunctionId::new(0),
                name: name.to_owned(),
                linkage,
                parameters: vec![],
                result: TypeId::new(0),
                blocks: vec![],
                span: None,
            }],
        }
    }

    #[test]
    fn only_exact_filesystem_imports_select_sdk_runtime() {
        for name in SYMBOLS {
            assert!(requires_runtime(&named_function(name, Linkage::Import)));
            assert!(!requires_runtime(&named_function(name, Linkage::Internal)));
            assert!(!requires_runtime(&named_function(
                &format!("{name}_other"),
                Linkage::Import
            )));
        }
        for name in [
            "crypto_random_bytes_exact",
            "crypto_sha256_exact",
            "http_request_head_preflight_exact_prefix",
            "postgres_connect_exact",
            "file_append",
        ] {
            assert!(!requires_runtime(&named_function(name, Linkage::Import)));
        }
        assert!(!requires_runtime(&Module::default()));
    }

    #[test]
    fn each_filesystem_import_rejects_other_targets_before_emission() {
        for name in SYMBOLS {
            let module = named_function(name, Linkage::Import);
            assert!(validate_target(&module, "x86_64-pc-windows-msvc").is_ok());
            for target in [
                "x86_64-unknown-linux-gnu",
                "aarch64-unknown-linux-android24",
                "wasm32-unknown-unknown",
                "i686-pc-windows-msvc",
                "x86_64-pc-windows-gnu",
            ] {
                let error = validate_target(&module, target).expect_err("unreviewed target");
                assert!(error.contains(name) && error.contains(target), "{error}");
                assert!(validate_target(&Module::default(), target).is_ok());
                assert!(validate_target(&named_function(name, Linkage::Internal), target).is_ok());
            }
        }
    }

    #[cfg(windows)]
    #[test]
    fn sdk_profile_rejects_relative_or_other_version_inputs() {
        assert!(sdk_profile(Path::new("relative"), Path::new("include")).is_err());
        let error = sdk_profile(
            Path::new("C:/selected-sdk"),
            Path::new("C:/selected-msvc/14.43.0/include"),
        )
        .err()
        .expect("wrong header version");
        assert!(error.contains("14.44.35207"));
    }

    #[cfg(windows)]
    #[test]
    fn missing_sdk_has_discovery_diagnostic_before_compiler() {
        let missing =
            std::env::temp_dir().join(format!("jadren-fs-sdk-not-created-{}", std::process::id()));
        assert!(!missing.exists());
        let error = sdk_profile(&missing, &missing.join("14.44.35207/include"))
            .err()
            .expect("missing SDK header");
        assert!(error.contains("SDK26100 um/Windows.h"));
        assert!(error.contains("filesystem SDK discovery"));
    }

    #[cfg(windows)]
    #[test]
    fn selected_compile_command_removes_environment_header_overrides() {
        let command = compile_command(Path::new("C:/selected-llvm/bin/clang.exe"));
        let removed: Vec<_> = command
            .get_envs()
            .filter_map(|(name, value)| value.is_none().then_some(name))
            .collect();
        for variable in HEADER_ENVIRONMENT {
            assert!(removed.contains(&std::ffi::OsStr::new(variable)));
        }
        assert_eq!(command.get_program(), "C:/selected-llvm/bin/clang.exe");
    }
}

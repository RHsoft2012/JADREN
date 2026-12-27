//! Reviewed private Windows hash/password adapter; public runtime ABI is unchanged.
//! See JADREN_SERVER_PASSWORD_IMPLEMENTATION_DECISION.md for exact host contracts.

use jadren_jir::{Linkage, Module};

#[cfg(any(windows, target_os = "linux"))]
use std::path::Path;
#[cfg(windows)]
use std::{ffi::OsString, fs, path::PathBuf};

const SYMBOLS: [&str; 4] = [
    "crypto_sha256_exact",
    "crypto_hmac_sha256_exact",
    "crypto_password_pbkdf2_sha256_v1_exact",
    "crypto_equal_32_exact",
];

pub(crate) fn requires_runtime(module: &Module) -> bool {
    module.functions.iter().any(|function| {
        function.linkage == Linkage::Import && SYMBOLS.contains(&function.name.as_str())
    })
}

/// Reject other native targets before LLVM emission/link, without an OS fallback.
pub(crate) fn validate_target(module: &Module, target: &str) -> Result<(), String> {
    if target != "x86_64-pc-windows-msvc"
        && let Some(function) = module.functions.iter().find(|function| {
            function.linkage == Linkage::Import && SYMBOLS.contains(&function.name.as_str())
        })
    {
        return Err(format!(
            "`{}` is unsupported for native target `{target}`; the reviewed private hash/password profile is x86_64-pc-windows-msvc (Windows CNG)",
            function.name
        ));
    }
    Ok(())
}

/// Compile only for modules that explicitly import this separate preview package.
#[cfg(windows)]
pub(crate) fn build(output: &Path) -> Result<Vec<PathBuf>, String> {
    let llvm_prefix = super::verify_llvm_toolchain()?;
    let source = output.with_extension("password-runtime.c");
    let object = output.with_extension("password-runtime.obj");
    fs::write(&source, include_str!("password_runtime.c"))
        .map_err(|error| format!("failed to write `{}`: {error}", source.display()))?;
    super::run_native_tool(
        &llvm_prefix.join("bin").join("clang.exe"),
        &[
            OsString::from("--target=x86_64-pc-windows-msvc"),
            OsString::from("-std=c11"),
            OsString::from("-O2"),
            OsString::from("-ffreestanding"),
            OsString::from("-fno-stack-protector"),
            OsString::from("-Wall"),
            OsString::from("-Wextra"),
            OsString::from("-Werror"),
            OsString::from("-c"),
            source.as_os_str().to_owned(),
            OsString::from("-o"),
            object.as_os_str().to_owned(),
        ],
        "compile the reviewed private hash/password runtime",
    )?;

    // Resolve bcrypt from a checked absolute System32 path at each provider call.
    // A basename bcrypt import would bypass that reviewed provenance contract.
    let definition = output.with_extension("password-kernel32.def");
    let library = output.with_extension("password-kernel32.lib");
    fs::write(
        &definition,
        "LIBRARY kernel32.dll\nEXPORTS\nGetSystemDirectoryW\nLoadLibraryExW\nGetModuleFileNameW\nGetProcAddress\nFreeLibrary\n",
    )
    .map_err(|error| format!("failed to write `{}`: {error}", definition.display()))?;
    super::run_native_tool(
        &llvm_prefix.join("bin").join("llvm-dlltool.exe"),
        &[
            OsString::from("-m"),
            OsString::from("i386:x86-64"),
            OsString::from("-d"),
            definition.as_os_str().to_owned(),
            OsString::from("-l"),
            library.as_os_str().to_owned(),
            OsString::from("-D"),
            OsString::from("kernel32.dll"),
        ],
        "create the private hash/password System32 loader import library",
    )?;
    let artifacts = vec![object, library];
    for artifact in &artifacts {
        if !artifact.is_file() {
            return Err(format!(
                "hash/password native tool succeeded without `{}`",
                artifact.display()
            ));
        }
    }
    Ok(artifacts)
}

#[cfg(target_os = "linux")]
pub(crate) fn build(_output: &Path) -> Result<Vec<std::path::PathBuf>, String> {
    // A Linux provider has no accepted implementation decision or native proof.
    Err("the reviewed private hash/password runtime requires a Windows CNG host".to_owned())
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
    fn exact_imports_alone_require_the_separate_adapter() {
        for name in SYMBOLS {
            assert!(requires_runtime(&named_function(name, Linkage::Import)));
            assert!(!requires_runtime(&named_function(name, Linkage::Internal)));
            assert!(!requires_runtime(&named_function(
                &format!("{name}_other"),
                Linkage::Import
            )));
        }
        assert!(!requires_runtime(&named_function(
            "crypto_random_bytes_exact",
            Linkage::Import
        )));
        assert!(!requires_runtime(&Module::default()));
    }

    #[test]
    fn each_import_accepts_only_the_reviewed_cng_target() {
        for name in SYMBOLS {
            let module = named_function(name, Linkage::Import);
            assert!(validate_target(&module, "x86_64-pc-windows-msvc").is_ok());
            for target in [
                "x86_64-unknown-linux-gnu",
                "aarch64-unknown-linux-android24",
                "wasm32-unknown-unknown",
                "i686-pc-windows-msvc",
            ] {
                let error = validate_target(&module, target).expect_err("unreviewed target");
                assert!(error.contains(name) && error.contains(target), "{error}");
                assert!(validate_target(&Module::default(), target).is_ok());
                assert!(validate_target(&named_function(name, Linkage::Internal), target).is_ok());
            }
        }
    }
}

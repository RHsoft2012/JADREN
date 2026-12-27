//! Private, fixed-profile Dotaznik scrypt provider boundary.
//! OpenSSL is resolved only from an explicit administrator path at runtime.

use jadren_jir::{Linkage, Module};

#[cfg(any(windows, target_os = "linux"))]
use std::path::Path;
#[cfg(windows)]
use std::{ffi::OsString, fs, path::PathBuf};

const SYMBOL: &str = "crypto_password_scrypt_dotaznik_v1_exact";

pub(crate) fn requires_runtime(module: &Module) -> bool {
    module
        .functions
        .iter()
        .any(|function| function.linkage == Linkage::Import && function.name == SYMBOL)
}

pub(crate) fn validate_target(module: &Module, target: &str) -> Result<(), String> {
    if requires_runtime(module) && target != "x86_64-pc-windows-msvc" {
        return Err(format!(
            "`{SYMBOL}` is unsupported for native target `{target}`; the reviewed provider profile requires x86_64-pc-windows-msvc"
        ));
    }
    Ok(())
}

#[cfg(windows)]
pub(crate) fn build(output: &Path) -> Result<Vec<PathBuf>, String> {
    let llvm_prefix = super::verify_llvm_toolchain()?;
    let source = output.with_extension("scrypt-runtime.c");
    let object = output.with_extension("scrypt-runtime.obj");
    fs::write(&source, include_str!("scrypt_runtime.c"))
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
        "compile the private fixed-profile scrypt runtime",
    )?;

    let definition = output.with_extension("scrypt-kernel32.def");
    let library = output.with_extension("scrypt-kernel32.lib");
    fs::write(
        &definition,
        "LIBRARY kernel32.dll\nEXPORTS\nGetEnvironmentVariableW\nLoadLibraryExW\nFreeLibrary\nGetProcAddress\nOutputDebugStringA\n",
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
        "create the private scrypt loader import library",
    )?;

    let artifacts = vec![object, library];
    for artifact in &artifacts {
        if !artifact.is_file() {
            return Err(format!(
                "scrypt native tool succeeded without `{}`",
                artifact.display()
            ));
        }
    }
    Ok(artifacts)
}

#[cfg(target_os = "linux")]
pub(crate) fn build(_output: &Path) -> Result<Vec<std::path::PathBuf>, String> {
    Err("the reviewed private scrypt runtime requires a Windows x64 MSVC host".to_owned())
}

#[cfg(test)]
mod tests {
    use super::*;
    use jadren_jir::{Function, FunctionId, Type, TypeId};

    fn imported(name: &str, linkage: Linkage) -> Module {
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

    #[cfg(target_os = "linux")]
    #[test]
    fn linux_host_rejects_the_windows_provider() {
        let error = build(Path::new("unsupported")).unwrap_err();
        assert!(error.contains("requires a Windows x64 MSVC host"));
    }

    #[test]
    fn requires_only_the_dotaznik_scrypt_import() {
        assert!(requires_runtime(&imported(SYMBOL, Linkage::Import)));
        assert!(!requires_runtime(&imported(SYMBOL, Linkage::Internal)));
        assert!(!requires_runtime(&imported(
            "crypto_sha256_exact",
            Linkage::Import
        )));
    }

    #[test]
    fn rejects_unreviewed_native_targets() {
        let module = imported(SYMBOL, Linkage::Import);
        assert!(validate_target(&module, "x86_64-pc-windows-msvc").is_ok());
        assert!(validate_target(&module, "x86_64-unknown-linux-gnu").is_err());
        assert!(validate_target(&Module::default(), "x86_64-unknown-linux-gnu").is_ok());
    }
}

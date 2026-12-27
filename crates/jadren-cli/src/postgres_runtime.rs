//! Reviewed private Windows PostgreSQL adapter; libpq is an explicit dependency.
//! The standalone host/config/ownership contract is in the PostgreSQL decision.

use jadren_jir::{Linkage, Module};

#[cfg(any(windows, target_os = "linux"))]
use std::path::Path;
#[cfg(windows)]
use std::{ffi::OsString, fs, path::PathBuf};

const SYMBOLS: [&str; 6] = [
    "postgres_connect_start_exact",
    "postgres_connect_poll",
    "postgres_query_start_exact",
    "postgres_query_poll_exact",
    "postgres_transaction_start",
    "postgres_connection_close",
];

pub(crate) fn requires_runtime(module: &Module) -> bool {
    module.functions.iter().any(|function| {
        function.linkage == Linkage::Import && SYMBOLS.contains(&function.name.as_str())
    })
}

/// Fail before LLVM/link for profiles that have no accepted native provider.
pub(crate) fn validate_target(module: &Module, target: &str) -> Result<(), String> {
    if target != "x86_64-pc-windows-msvc"
        && let Some(function) = module.functions.iter().find(|function| {
            function.linkage == Linkage::Import && SYMBOLS.contains(&function.name.as_str())
        })
    {
        return Err(format!(
            "`{}` is unsupported for native target `{target}`; the reviewed private PostgreSQL profile requires a standalone x86_64-pc-windows-msvc host and explicit libpq 18.6 bundle",
            function.name
        ));
    }
    Ok(())
}

#[cfg(windows)]
pub(crate) fn build(output: &Path) -> Result<Vec<PathBuf>, String> {
    let llvm_prefix = super::verify_llvm_toolchain()?;
    let source = output.with_extension("postgres-runtime.c");
    let object = output.with_extension("postgres-runtime.obj");
    fs::write(&source, include_str!("postgres_runtime.c"))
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
        "compile the reviewed private PostgreSQL runtime",
    )?;

    // libpq/OpenSSL are loaded only by the accepted explicit-bundle loader.
    // Never add a basename libpq/OpenSSL import or implicitly package their DLLs.
    let definition = output.with_extension("postgres-kernel32.def");
    let library = output.with_extension("postgres-kernel32.lib");
    fs::write(
        &definition,
        concat!(
            "LIBRARY kernel32.dll\nEXPORTS\n",
            "GetModuleHandleW\nGetModuleFileNameW\nGetProcAddress\nLoadLibraryExW\n",
            "GetFileAttributesW\nGetLastError\n",
            "GetEnvironmentStringsW\nFreeEnvironmentStringsW\n",
            "GetTickCount64\n",
        ),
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
        "create the private PostgreSQL Windows loader/clock import library",
    )?;
    let artifacts = vec![object, library];
    for artifact in &artifacts {
        if !artifact.is_file() {
            return Err(format!(
                "PostgreSQL native tool succeeded without `{}`",
                artifact.display()
            ));
        }
    }
    Ok(artifacts)
}

#[cfg(target_os = "linux")]
pub(crate) fn build(_output: &Path) -> Result<Vec<std::path::PathBuf>, String> {
    Err(
        "the reviewed private PostgreSQL runtime requires a standalone Windows libpq host"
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
    fn only_exact_postgres_imports_require_the_explicit_adapter() {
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
            "tcp_connect",
        ] {
            assert!(!requires_runtime(&named_function(name, Linkage::Import)));
        }
        assert!(!requires_runtime(&Module::default()));
    }

    #[test]
    fn postgres_imports_reject_targets_without_a_reviewed_provider() {
        for name in SYMBOLS {
            let module = named_function(name, Linkage::Import);
            assert!(validate_target(&module, "x86_64-pc-windows-msvc").is_ok());
            for target in [
                "x86_64-unknown-linux-gnu",
                "aarch64-unknown-linux-android24",
                "wasm32-unknown-unknown",
                "i686-pc-windows-msvc",
            ] {
                let error = validate_target(&module, target).expect_err("unreviewed profile");
                assert!(error.contains(name) && error.contains(target), "{error}");
                assert!(validate_target(&Module::default(), target).is_ok());
                assert!(validate_target(&named_function(name, Linkage::Internal), target).is_ok());
            }
        }
    }
}

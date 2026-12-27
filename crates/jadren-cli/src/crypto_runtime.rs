//! Reviewed private native CSPRNG adapter. It never changes the public runtime ABI.
//! See JADREN_SERVER_CRYPTO_IMPLEMENTATION_DECISION.md for the host contract.

use jadren_jir::{Linkage, Module};

#[cfg(any(windows, target_os = "linux"))]
use std::{ffi::OsString, fs, path::Path, path::PathBuf};

const SYMBOL: &str = "crypto_random_bytes_exact";

pub(crate) fn requires_runtime(module: &Module) -> bool {
    module
        .functions
        .iter()
        .any(|function| function.linkage == Linkage::Import && function.name == SYMBOL)
}

/// Refuse unreviewed native profiles before LLVM emission or native linking.
pub(crate) fn validate_target(module: &Module, target: &str) -> Result<(), String> {
    if requires_runtime(module)
        && !matches!(
            target,
            "x86_64-pc-windows-msvc" | "x86_64-unknown-linux-gnu"
        )
    {
        return Err(format!(
            "`{SYMBOL}` is unsupported for native target `{target}`; reviewed profiles are x86_64-pc-windows-msvc and x86_64-unknown-linux-gnu"
        ));
    }
    Ok(())
}

/// Build a separate object only when a verified module imports the primitive.
#[cfg(any(windows, target_os = "linux"))]
pub(crate) fn build(output: &Path) -> Result<Vec<PathBuf>, String> {
    let llvm_prefix = super::verify_llvm_toolchain()?;
    let source = output.with_extension("crypto-runtime.c");
    fs::write(&source, include_str!("crypto_runtime.c"))
        .map_err(|error| format!("failed to write `{}`: {error}", source.display()))?;

    #[cfg(windows)]
    let (object, compiler, target) = (
        output.with_extension("crypto-runtime.obj"),
        llvm_prefix.join("bin").join("clang.exe"),
        "--target=x86_64-pc-windows-msvc",
    );
    #[cfg(target_os = "linux")]
    let (object, compiler, target) = (
        output.with_extension("crypto-runtime.o"),
        llvm_prefix.join("bin").join("clang"),
        "--target=x86_64-unknown-linux-gnu",
    );
    super::run_native_tool(
        &compiler,
        &[
            OsString::from(target),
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
        "compile the reviewed private CSPRNG runtime",
    )?;
    #[cfg(windows)]
    let mut artifacts = vec![object];
    #[cfg(target_os = "linux")]
    let artifacts = vec![object];

    #[cfg(windows)]
    {
        // The adapter resolves BCryptGenRandom from a checked absolute System32
        // module. Importing bcrypt.dll by basename would not prove its origin.
        let definition = output.with_extension("crypto-kernel32.def");
        let library = output.with_extension("crypto-kernel32.lib");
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
            "create the private CSPRNG System32 loader import library",
        )?;
        artifacts.push(library);
    }

    for artifact in &artifacts {
        if !artifact.is_file() {
            return Err(format!(
                "CSPRNG native tool succeeded without `{}`",
                artifact.display()
            ));
        }
    }
    Ok(artifacts)
}

#[cfg(test)]
mod tests {
    use super::*;
    use jadren_jir::{Function, FunctionId, Type, TypeId};

    fn imported(name: &str) -> Module {
        Module {
            types: vec![Type::Unit],
            functions: vec![Function {
                id: FunctionId::new(0),
                name: name.to_owned(),
                linkage: Linkage::Import,
                parameters: vec![],
                result: TypeId::new(0),
                blocks: vec![],
                span: None,
            }],
        }
    }

    #[test]
    fn only_exact_import_requires_private_adapter() {
        assert!(!requires_runtime(&imported(
            "crypto_random_bytes_exact_other"
        )));
        let mut module = imported(SYMBOL);
        assert!(requires_runtime(&module));
        module.functions[0].linkage = Linkage::Internal;
        assert!(!requires_runtime(&module));
    }

    #[test]
    fn rejects_unreviewed_native_profiles_only_when_imported() {
        let module = imported(SYMBOL);
        for target in ["x86_64-pc-windows-msvc", "x86_64-unknown-linux-gnu"] {
            assert!(validate_target(&module, target).is_ok());
        }
        for target in [
            "aarch64-unknown-linux-android24",
            "aarch64-linux-android24",
            "wasm32-unknown-unknown",
            "i686-pc-windows-msvc",
        ] {
            let error = validate_target(&module, target).expect_err("unreviewed target");
            assert!(error.contains(SYMBOL) && error.contains(target), "{error}");
            assert!(validate_target(&Module::default(), target).is_ok());
        }
    }
}

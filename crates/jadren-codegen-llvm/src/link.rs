use std::env;
use std::error::Error;
use std::fmt;
use std::path::{Path, PathBuf};
use std::process::Command;

/// PE subsystem selected for the freestanding Jadren executable.
#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum WindowsSubsystem {
    #[default]
    Console,
    Windows,
}

/// Deterministic lld-link inputs.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct WindowsLinkOptions {
    pub entry_symbol: String,
    pub subsystem: WindowsSubsystem,
    /// Optional CodeView program database emitted alongside a debug executable.
    ///
    /// This is deliberately opt-in: release links retain their reproducible
    /// artifact contract and do not carry developer-machine source metadata.
    pub debug_database: Option<PathBuf>,
}

/// Deterministic Clang/lld inputs for a Linux x86-64 executable.
#[derive(Clone, Debug, Eq, PartialEq)]
pub struct LinuxLinkOptions {
    pub disable_pie: bool,
    /// Additional system libraries required by a generated runtime (for example
    /// OpenSSL's `ssl`/`crypto` pair for the native TLS adapter).
    pub system_libraries: Vec<String>,
}

impl Default for LinuxLinkOptions {
    fn default() -> Self {
        Self {
            disable_pie: true,
            system_libraries: Vec::new(),
        }
    }
}

impl Default for WindowsLinkOptions {
    fn default() -> Self {
        Self {
            entry_symbol: "jadren_entry".to_owned(),
            subsystem: WindowsSubsystem::Console,
            debug_database: None,
        }
    }
}

/// Failure before a valid PE32+ executable exists.
#[derive(Clone, Debug, Eq, PartialEq)]
pub enum LinkError {
    InvalidEntrySymbol(String),
    MissingObject(String),
    NoObjects,
    NoExports,
    LinkerMissing(String),
    Launch(String),
    Failed { code: Option<i32>, output: String },
    MissingOutput(String),
}

impl fmt::Display for LinkError {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::InvalidEntrySymbol(symbol) => {
                write!(formatter, "invalid native entry symbol `{symbol}`")
            }
            Self::MissingObject(path) => write!(formatter, "object file does not exist: `{path}`"),
            Self::NoObjects => formatter.write_str("executable link requires at least one object"),
            Self::NoExports => {
                formatter.write_str("shared library link requires at least one export")
            }
            Self::LinkerMissing(path) => {
                write!(formatter, "pinned native linker is missing: `{path}`")
            }
            Self::Launch(message) => write!(formatter, "failed to launch native linker: {message}"),
            Self::Failed { code, output } => {
                write!(formatter, "native linker failed with {code:?}: {output}")
            }
            Self::MissingOutput(path) => {
                write!(formatter, "lld-link succeeded without output `{path}`")
            }
        }
    }
}

/// Archives AMD64 COFF objects into a deterministic MSVC-compatible static library.
pub fn create_windows_static_library(output: &Path, objects: &[PathBuf]) -> Result<(), LinkError> {
    validate_objects(objects)?;
    let librarian = pinned_tool("llvm-lib.exe")?;
    let mut command = Command::new(librarian);
    command.args(["/nologo", "/machine:x64"]);
    command.arg(format!("/out:{}", output.display()));
    command.args(objects);
    run_link_tool(command, output)
}

/// Links AMD64 COFF objects into a deterministic DLL with an explicit export allowlist.
pub fn link_windows_shared_library(
    output: &Path,
    objects: &[PathBuf],
    exports: &[String],
) -> Result<(), LinkError> {
    validate_objects(objects)?;
    if exports.is_empty() {
        return Err(LinkError::NoExports);
    }
    for export in exports {
        if !valid_symbol(export) {
            return Err(LinkError::InvalidEntrySymbol(export.clone()));
        }
    }
    let linker = pinned_tool("lld-link.exe")?;
    let mut command = Command::new(linker);
    command.args([
        "/nologo",
        "/dll",
        "/noentry",
        "/nodefaultlib",
        "/machine:x64",
        "/Brepro",
        "/manifest:no",
        "/noimplib",
        "/opt:ref,noicf",
    ]);
    command.arg(format!("/out:{}", output.display()));
    for export in exports {
        command.arg(format!("/export:{export}"));
    }
    command.args(objects);
    run_link_tool(command, output)
}

impl Error for LinkError {}

/// Links one or more AMD64 COFF objects into a freestanding deterministic PE32+ executable.
pub fn link_windows_executable(
    output: &Path,
    objects: &[PathBuf],
    options: &WindowsLinkOptions,
) -> Result<(), LinkError> {
    validate_objects(objects)?;
    if !valid_symbol(&options.entry_symbol) {
        return Err(LinkError::InvalidEntrySymbol(options.entry_symbol.clone()));
    }
    let linker = pinned_tool("lld-link.exe")?;
    let subsystem = match options.subsystem {
        WindowsSubsystem::Console => "console",
        WindowsSubsystem::Windows => "windows",
    };
    let mut command = Command::new(linker);
    command.args([
        "/nologo",
        "/nodefaultlib",
        "/machine:x64",
        "/Brepro",
        "/manifest:no",
        "/opt:ref,noicf",
    ]);
    command.arg(format!("/entry:{}", options.entry_symbol));
    command.arg(format!("/subsystem:{subsystem}"));
    command.arg(format!("/out:{}", output.display()));
    if let Some(database) = &options.debug_database {
        command.arg("/debug");
        command.arg(format!("/pdb:{}", database.display()));
    }
    command.args(objects);
    run_link_tool(command, output)?;
    if let Some(database) = &options.debug_database
        && !database.is_file()
    {
        return Err(LinkError::MissingOutput(database.display().to_string()));
    }
    Ok(())
}

/// Links x86-64 ELF objects into a Linux GNU executable through pinned Clang/lld.
pub fn link_linux_executable(
    output: &Path,
    objects: &[PathBuf],
    options: &LinuxLinkOptions,
) -> Result<(), LinkError> {
    validate_objects(objects)?;
    let linker = pinned_tool("clang")?;
    let mut command = Command::new(linker);
    command.args(["-fuse-ld=lld", "-Wl,--build-id=none", "-Wl,-z,noexecstack"]);
    if options.disable_pie {
        command.arg("-no-pie");
    }
    command.args(objects);
    for library in &options.system_libraries {
        command.arg(format!("-l{library}"));
    }
    command.arg("-o").arg(output);
    run_link_tool(command, output)
}

fn validate_objects(objects: &[PathBuf]) -> Result<(), LinkError> {
    if objects.is_empty() {
        return Err(LinkError::NoObjects);
    }
    for object in objects {
        if !object.is_file() {
            return Err(LinkError::MissingObject(object.display().to_string()));
        }
    }
    Ok(())
}

/// Locate the tools on the machine running Jadren. An explicit prefix is
/// authoritative, even if incomplete. Never mix tools from different installs.
#[cfg(windows)]
pub fn verify_windows_llvm_toolchain() -> Result<PathBuf, String> {
    use crate::LLVM_VERSION;

    let guidance = format!(
        "Install LLVM-{LLVM_VERSION}-win64.exe from https://github.com/llvm/llvm-project/releases/tag/llvmorg-{LLVM_VERSION}. Set $env:JADREN_LLVM_PREFIX to the installation directory containing bin. From the extracted ZIP root, run .\\bin\\jadren.exe doctor. The check command works without these tools."
    );
    let prefix = ["JADREN_LLVM_PREFIX", "LLVM_SYS_221_PREFIX"]
        .into_iter()
        .find_map(|key| env::var_os(key).filter(|path| !path.is_empty()))
        .map(PathBuf::from)
        .or_else(|| {
            env::var_os("ProgramFiles")
                .filter(|path| !path.is_empty())
                .map(|path| PathBuf::from(path).join("LLVM"))
        })
        .ok_or_else(|| {
            format!("LLVM {LLVM_VERSION} installation directory is unknown. {guidance}")
        })?;
    let bin = prefix.join("bin");
    // LLVM-C.dll is loaded beside jadren.exe. LLVM-C.lib is only needed to
    // build the compiler itself, not to compile a user's program.
    let missing: Vec<_> = ["clang.exe", "lld-link.exe", "llvm-dlltool.exe"]
        .into_iter()
        .filter(|name| !bin.join(name).is_file())
        .collect();
    if !missing.is_empty() {
        return Err(format!(
            "LLVM {LLVM_VERSION} is incomplete. Missing in `{}`: {}. {guidance}",
            bin.display(),
            missing.join(", ")
        ));
    }
    let clang = bin.join("clang.exe");
    let output = Command::new(&clang)
        .arg("--version")
        .output()
        .map_err(|error| {
            format!(
                "failed to execute `{}`: {error}. {guidance}",
                clang.display()
            )
        })?;
    let version = String::from_utf8_lossy(&output.stdout);
    if !output.status.success()
        || version
            .strip_prefix("clang version ")
            .and_then(|v| v.split_whitespace().next())
            != Some(LLVM_VERSION)
    {
        return Err(format!(
            "expected LLVM {LLVM_VERSION} at `{}`, got `{}`. {guidance}",
            prefix.display(),
            version.lines().next().unwrap_or("no version output")
        ));
    }
    Ok(prefix)
}

#[cfg(windows)]
fn pinned_tool(name: &str) -> Result<PathBuf, LinkError> {
    let prefix = verify_windows_llvm_toolchain().map_err(LinkError::Launch)?;
    let tool = prefix.join("bin").join(name);
    if !tool.is_file() {
        return Err(LinkError::LinkerMissing(tool.display().to_string()));
    }
    Ok(tool)
}

#[cfg(not(windows))]
fn pinned_tool(name: &str) -> Result<PathBuf, LinkError> {
    for variable in ["JADREN_LLVM_PREFIX", "LLVM_SYS_221_PREFIX"] {
        if let Some(prefix) = env::var_os(variable) {
            let tool = PathBuf::from(prefix).join("bin").join(name);
            if tool.is_file() {
                return Ok(tool);
            }
        }
    }
    let tool = Path::new(env!("JADREN_LLVM_BIN")).join(name);
    if tool.is_file() {
        Ok(tool)
    } else {
        Err(LinkError::LinkerMissing(tool.display().to_string()))
    }
}

fn run_link_tool(mut command: Command, output: &Path) -> Result<(), LinkError> {
    let result = command
        .output()
        .map_err(|error| LinkError::Launch(error.to_string()))?;
    if !result.status.success() {
        let mut output = String::from_utf8_lossy(&result.stdout).into_owned();
        output.push_str(&String::from_utf8_lossy(&result.stderr));
        return Err(LinkError::Failed {
            code: result.status.code(),
            output,
        });
    }
    if !output.is_file() {
        return Err(LinkError::MissingOutput(output.display().to_string()));
    }
    Ok(())
}

fn valid_symbol(symbol: &str) -> bool {
    let mut characters = symbol.chars();
    let Some(first) = characters.next() else {
        return false;
    };
    (first == '_' || first.is_ascii_alphabetic())
        && characters.all(|character| {
            character == '_'
                || character == '.'
                || character == '$'
                || character == '@'
                || character == '?'
                || character.is_ascii_alphanumeric()
        })
}

#[cfg(all(test, windows))]
mod tests {
    use std::fs;
    use std::path::Path;
    use std::process::Command;

    use inkwell::context::Context;
    use jadren_jir::{
        Block, BlockId, Constant, Function, FunctionId, Instruction, InstructionKind, Linkage,
        Module, Terminator, Type, TypeId, TypedValue, ValueId,
    };

    use super::{
        WindowsLinkOptions, create_windows_static_library, link_windows_executable,
        link_windows_shared_library,
    };
    use crate::{ObjectOptions, TypeLoweringConfig, lower_to_object, write_object};

    #[test]
    fn links_reproducible_pe_and_runs_freestanding_entry() {
        let context = Context::create();
        let object = lower_to_object(
            &context,
            &entry_module(),
            "entry_object",
            &TypeLoweringConfig::default(),
            &ObjectOptions::default(),
        )
        .expect("entry COFF object");
        let directory = std::env::temp_dir().join(format!("jadren-link-{}", std::process::id()));
        fs::create_dir_all(&directory).expect("create link test directory");
        let object_path = directory.join("entry.obj");
        let first_path = directory.join("first.exe");
        let second_path = directory.join("second.exe");
        write_object(&object_path, &object).expect("write entry object");
        let objects = [object_path];
        link_windows_executable(&first_path, &objects, &WindowsLinkOptions::default())
            .expect("link first executable");
        link_windows_executable(&second_path, &objects, &WindowsLinkOptions::default())
            .expect("link second executable");

        let first = fs::read(&first_path).expect("read first PE");
        let second = fs::read(&second_path).expect("read second PE");
        assert_eq!(first, second, "PE output must be reproducible");
        assert_eq!(&first[..2], b"MZ");
        let status = Command::new(&first_path)
            .status()
            .expect("run freestanding PE");
        assert_eq!(status.code(), Some(42));
        verify_pe(&first_path);

        let _ = fs::remove_dir_all(directory);
    }

    #[test]
    fn links_reproducible_static_and_shared_libraries_with_explicit_export() {
        let context = Context::create();
        let object = lower_to_object(
            &context,
            &entry_module(),
            "library_object",
            &TypeLoweringConfig::default(),
            &ObjectOptions::default(),
        )
        .expect("library COFF object");
        let directory = std::env::temp_dir().join(format!("jadren-library-{}", std::process::id()));
        fs::create_dir_all(&directory).expect("create library test directory");
        let object_path = directory.join("library.obj");
        let static_first = directory.join("first.lib");
        let static_second = directory.join("second.lib");
        let shared = directory.join("library.dll");
        write_object(&object_path, &object).expect("write library object");
        let objects = [object_path];

        create_windows_static_library(&static_first, &objects).expect("first static library");
        create_windows_static_library(&static_second, &objects).expect("second static library");
        assert_eq!(
            fs::read(&static_first).expect("read first static library"),
            fs::read(&static_second).expect("read second static library")
        );
        assert_eq!(
            &fs::read(&static_first).expect("read static archive")[..8],
            b"!<arch>\n"
        );

        let exports = ["jadren_entry".to_owned()];
        link_windows_shared_library(&shared, &objects, &exports).expect("first DLL");
        let first_dll = fs::read(&shared).expect("read first DLL");
        link_windows_shared_library(&shared, &objects, &exports).expect("second DLL");
        assert_eq!(first_dll, fs::read(&shared).expect("read second DLL"));
        verify_static_symbol(&static_first);
        verify_dll_export(&shared);

        let _ = fs::remove_dir_all(directory);
    }

    fn verify_pe(path: &Path) {
        let output = Command::new(Path::new(env!("JADREN_LLVM_BIN")).join("llvm-readobj.exe"))
            .args(["--file-headers", "--symbols"])
            .arg(path)
            .output()
            .expect("llvm-readobj should inspect PE");
        assert!(
            output.status.success(),
            "{}",
            String::from_utf8_lossy(&output.stderr)
        );
        let inspection = String::from_utf8_lossy(&output.stdout);
        assert!(inspection.contains("Format: COFF-x86-64"), "{inspection}");
        assert!(
            inspection.contains("Subsystem: IMAGE_SUBSYSTEM_WINDOWS_CUI"),
            "{inspection}"
        );
        assert!(
            inspection.contains("AddressOfEntryPoint: 0x"),
            "{inspection}"
        );
    }

    fn verify_static_symbol(path: &Path) {
        let output = Command::new(Path::new(env!("JADREN_LLVM_BIN")).join("llvm-nm.exe"))
            .arg(path)
            .output()
            .expect("llvm-nm should inspect static library");
        assert!(output.status.success());
        let inspection = String::from_utf8_lossy(&output.stdout);
        assert!(inspection.contains("jadren_entry"), "{inspection}");
    }

    fn verify_dll_export(path: &Path) {
        let output = Command::new(Path::new(env!("JADREN_LLVM_BIN")).join("llvm-readobj.exe"))
            .arg("--coff-exports")
            .arg(path)
            .output()
            .expect("llvm-readobj should inspect DLL exports");
        assert!(
            output.status.success(),
            "{}",
            String::from_utf8_lossy(&output.stderr)
        );
        let inspection = String::from_utf8_lossy(&output.stdout);
        assert!(inspection.contains("Name: jadren_entry"), "{inspection}");
    }

    fn entry_module() -> Module {
        Module {
            types: vec![Type::Integer {
                signed: true,
                bits: 32,
            }],
            functions: vec![Function {
                id: FunctionId::new(0),
                name: "jadren_entry".to_owned(),
                linkage: Linkage::Export,
                parameters: Vec::new(),
                result: TypeId::new(0),
                blocks: vec![Block {
                    id: BlockId::new(0),
                    parameters: Vec::new(),
                    instructions: vec![Instruction {
                        result: Some(TypedValue {
                            value: ValueId::new(0),
                            ty: TypeId::new(0),
                        }),
                        kind: InstructionKind::Constant(Constant::Integer { value: 42 }),
                        span: None,
                    }],
                    terminator: Terminator::Return {
                        value: Some(ValueId::new(0)),
                    },
                    span: None,
                }],
                span: None,
            }],
        }
    }
}

#[cfg(all(test, target_os = "linux"))]
mod linux_tests {
    use std::fs;
    use std::process::Command;

    use inkwell::context::Context;
    use jadren_jir::{
        Block, BlockId, Constant, Function, FunctionId, Instruction, InstructionKind, Linkage,
        Module, Terminator, Type, TypeId, TypedValue, ValueId,
    };

    use super::{LinuxLinkOptions, link_linux_executable};
    use crate::{ObjectOptions, TypeLoweringConfig, lower_to_object, write_object};

    #[test]
    fn links_linux_console_entry_and_runs() {
        let context = Context::create();
        let object = lower_to_object(
            &context,
            &main_module(),
            "linux_entry_object",
            &TypeLoweringConfig::x86_64_linux_gnu(),
            &ObjectOptions::default(),
        )
        .expect("entry ELF object");
        let directory =
            std::env::temp_dir().join(format!("jadren-linux-link-{}", std::process::id()));
        fs::create_dir_all(&directory).expect("create link test directory");
        let object_path = directory.join("entry.o");
        let executable_path = directory.join("entry");
        write_object(&object_path, &object).expect("write entry object");
        link_linux_executable(
            &executable_path,
            std::slice::from_ref(&object_path),
            &LinuxLinkOptions::default(),
        )
        .expect("link Linux executable");
        let status = Command::new(&executable_path)
            .status()
            .expect("run Linux executable");
        assert_eq!(status.code(), Some(42));
        assert_eq!(
            fs::read(&executable_path).expect("read executable")[0..4],
            *b"\x7FELF"
        );
        let _ = fs::remove_dir_all(directory);
    }

    fn main_module() -> Module {
        Module {
            types: vec![Type::Integer {
                signed: true,
                bits: 32,
            }],
            functions: vec![Function {
                id: FunctionId::new(0),
                name: "main".to_owned(),
                linkage: Linkage::Export,
                parameters: Vec::new(),
                result: TypeId::new(0),
                blocks: vec![Block {
                    id: BlockId::new(0),
                    parameters: Vec::new(),
                    instructions: vec![Instruction {
                        result: Some(TypedValue {
                            value: ValueId::new(0),
                            ty: TypeId::new(0),
                        }),
                        kind: InstructionKind::Constant(Constant::Integer { value: 42 }),
                        span: None,
                    }],
                    terminator: Terminator::Return {
                        value: Some(ValueId::new(0)),
                    },
                    span: None,
                }],
                span: None,
            }],
        }
    }
}

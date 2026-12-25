//! The typed form of `wine-tests.toml`: the Wine test executables, their
//! units, and how each unit's test functions become selectable.
//!
//! [`Config::builtin`] reads the copy compiled into the binary.

use std::{collections::BTreeSet, str::FromStr};

use compatdb_core::{Dxgi, OpenGl, Wined3d};
use toml_edit::{ArrayOfTables, DocumentMut, Item, Table, Value};

/// The `wine-tests.toml` next to `Cargo.toml`.
const WINE_TESTS: &str = include_str!("../wine-tests.toml");

/// Every test executable, in file order.
pub struct Config {
    pub exes: Vec<Exe>,
}

/// One test executable, `<name>_test.exe`.
pub struct Exe {
    pub name: String,
    /// The directory of its sources and its `Makefile.in`, relative to the
    /// Wine source root.
    pub dir: String,
    /// The PE directories the bundle builds it for; the two x86 ones unless
    /// the TOML names others.
    pub pe_dirs: Vec<PeDir>,
    /// What the `compatdb:` block of its test process must say before its
    /// results count.
    pub expect: Expect,
    pub units: Vec<Unit>,
    /// `START_TEST` names of its sources that are no unit, so they are
    /// never planned or run; only the check that every `START_TEST` has a
    /// unit reads them.
    pub unlisted: Vec<String>,
    /// Whether its tests change state of the prefix that later tests read,
    /// so that each of its test processes runs in a prefix of its own.
    pub fresh_prefix: bool,
    /// Whether its tests take their virtual test devices to be the only
    /// game controllers, so that they do not run while macOS lists one
    /// ([`crate::controllers`]).
    pub no_game_controller: bool,
    /// Which test program it is.
    pub program: Program,
}

/// Which test program an executable is, and so where the runner finds it
/// and how it lists, selects and reads its test functions.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Program {
    /// A Wine test of the bundle, `lib/wine/tests/<leg>/<name>_test.exe`,
    /// built with `include/wine/test.h` ([`crate::output`]); every exe of
    /// `wine-tests.toml`.
    Wine,
    /// vkd3d-proton's d3d12 test program, `<leg>/vkd3d-proton_test.exe` of
    /// the dist `bin/build-vkd3d-proton-tests.sh` stages
    /// ([`crate::vkd3d_output`]). Opt-in: `all` leaves it out.
    Vkd3dProton,
    /// Mullion's own tests, which its `tests/run.py` runs from the tree
    /// `bin/build-mullion-tests.sh` builds ([`crate::mullion_output`]). It
    /// runs on the dxmt-mullion tree only, where `all` takes it.
    Mullion,
}

/// The name of the mullion suite, [`Program::Mullion`].
pub const MULLION: &str = "mullion";

/// The mullion suite: Mullion's tests that run in Wine, without those of the
/// D3D10, D3D11 and DXGI the bundle leaves out
/// ([`crate::mullion_output::Listed::in_suite`]), a key each, in the
/// units `native` and `native_metal3`, the GPU families its `run.py` runs
/// them as ([`crate::mullion_output::FAMILIES`]). Its programs are ARM64,
/// so its leg is `aarch64`. `run.py` puts Microsoft's shader compilers into
/// the prefix and sets a registry value, so each of its runs starts in a
/// fresh prefix, and so does the next test of another suite.
fn mullion() -> Exe {
    let unit = |name: &str| Unit {
        name: name.to_owned(),
        file: String::from("tests/meson.build"),
        needs_activation: Vec::new(),
        selection: Selection::Wrapped(Wrapping {
            dispatch: Vec::new(),
            setup: Vec::new(),
            tests: Vec::new(),
            excluded: Vec::new(),
        }),
    };
    Exe {
        name: String::from(MULLION),
        dir: String::from("tests"),
        pe_dirs: vec![PeDir::Aarch64],
        expect: Expect {
            dxgi: Some(Dxgi::DxmtMullion),
            opengl: None,
            wined3d: None,
        },
        units: crate::mullion_output::FAMILIES
            .iter()
            .map(|family| unit(&crate::mullion_output::unit_of(family)))
            .collect(),
        unlisted: Vec::new(),
        fresh_prefix: true,
        no_game_controller: false,
        program: Program::Mullion,
    }
}

/// The name of the vkd3d-proton suite, [`Program::Vkd3dProton`].
pub const VKD3D_PROTON: &str = "vkd3d-proton";

/// Why no suite runs D3D12 on i386, as the error for `--leg i386` gives it:
/// the vkd3d-proton suite has no i386 program, `d3d12` no i386 leg, and
/// the keys of a dispatch with [`Dispatch::d3d12`] none either.
pub const NO_32BIT_D3D12: &str = "D3D12 is 64-bit only in the bundle: no tree has an i386 \
     d3d12.dll, and the bundle's smoke test checks that a 32-bit process cannot load one";

/// The vkd3d-proton suite: the one unit `d3d12`, the `START_TEST` name of
/// vkd3d-proton's `tests/d3d12.c`, whose test functions its `--list-tests`
/// names. It runs on the default tree, whose D3D12 is vkd3d-proton, unless
/// `--dxgi` names another, and on the `x86_64` leg only ([`NO_32BIT_D3D12`]).
fn vkd3d_proton() -> Exe {
    Exe {
        name: String::from(VKD3D_PROTON),
        dir: String::from("tests"),
        pe_dirs: vec![PeDir::X86_64],
        expect: Expect {
            dxgi: Some(Dxgi::DxmtVkd3d),
            opengl: None,
            wined3d: None,
        },
        units: vec![Unit {
            name: String::from("d3d12"),
            file: String::from("tests/d3d12.c"),
            needs_activation: Vec::new(),
            selection: Selection::Wrapped(Wrapping {
                dispatch: Vec::new(),
                setup: Vec::new(),
                tests: Vec::new(),
                excluded: Vec::new(),
            }),
        }],
        unlisted: Vec::new(),
        fresh_prefix: false,
        no_game_controller: false,
        program: Program::Vkd3dProton,
    }
}

/// The name of Wine's D3D12 tests, `d3d12_test.exe`.
pub const D3D12: &str = "d3d12";

impl Exe {
    /// Whether its tests need a D3D12, which not every DXGI-family tree
    /// has on every leg ([`crate::runner::tree_legs`]): those of `d3d12`
    /// and of the vkd3d-proton suite. The other suites of the family need
    /// a DXGI and D3D11 only.
    #[must_use]
    pub fn needs_d3d12(&self) -> bool {
        self.name == D3D12 || self.program == Program::Vkd3dProton
    }

    /// Whether any of its tests runs on D3D12: the suites that need it, the
    /// mullion suite, and `dxgi`, whose tests run on D3D10 and on D3D12.
    #[must_use]
    pub fn has_d3d12(&self) -> bool {
        self.needs_d3d12()
            || self.program == Program::Mullion
            || self.units.iter().any(Unit::has_d3d12)
    }
}

/// The implementations an executable's tests must run on, as the
/// `compatdb:` block of the test process reports them; `None` checks
/// nothing.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Expect {
    /// The DXGI-family tree.
    pub dxgi: Option<Dxgi>,
    /// The OpenGL the Mac driver gives the process.
    pub opengl: Option<OpenGl>,
    /// The renderer of wined3d. A process whose `wined3d` line says
    /// `unset` gets wined3d's default, [`Wined3d::Gl`]: the runner's
    /// prefix is fresh and its environment has no `WINE_D3D_CONFIG`.
    pub wined3d: Option<Wined3d>,
}

/// A PE directory of the bundle's tests, `lib/wine/tests/<pe-dir>`.
///
/// A run of the tests of one directory is a leg; the baselines order the
/// legs as the variants are declared.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Debug)]
pub enum PeDir {
    I386,
    X86_64,
    /// Native ARM64 code, for the tests whose drivers have to load into the
    /// native 64-bit `winedevice.exe`.
    Aarch64,
}

impl PeDir {
    /// The directory name, as `WINE_TEST_PE_DIRS` in
    /// `bin/lib/wine-tests.sh` spells it.
    #[must_use]
    pub const fn as_str(&self) -> &'static str {
        match self {
            Self::I386 => "i386-windows",
            Self::X86_64 => "x86_64-windows",
            Self::Aarch64 => "aarch64-windows",
        }
    }

    /// The directory [`Self::as_str`] spells `name`, if any.
    #[must_use]
    pub fn parse(name: &str) -> Option<Self> {
        match name {
            "i386-windows" => Some(Self::I386),
            "x86_64-windows" => Some(Self::X86_64),
            "aarch64-windows" => Some(Self::Aarch64),
            _ => None,
        }
    }
}

/// One unit: a `START_TEST(name)` entry, the argument that selects it on
/// the test's command line.
pub struct Unit {
    pub name: String,
    /// The source file, relative to the Wine source root. Defaults to
    /// `<dir>/<name>.c`.
    pub file: String,
    /// Its keys that test what they are for only while their process is the
    /// active application, `*` for a whole unit: they wait for the
    /// activation while another run has it ([`crate::activation::Claim`]).
    pub needs_activation: Vec<String>,
    pub selection: Selection,
}

/// How a unit's test functions are selected.
pub enum Selection {
    /// The unit runs as a whole: its `START_TEST` body mixes setup and tests,
    /// so it gets no generated block.
    Whole,
    /// Each test function the body runs is a key of its own.
    Wrapped(Wrapping),
}

/// How the calls of a wrapped unit's `START_TEST` body are classified.
pub struct Wrapping {
    /// Helpers that take a test function as an argument and run or queue it.
    pub dispatch: Vec<Dispatch>,
    /// Local functions and function-like macros the body calls that stay
    /// unwrapped: setup, child process entry points, the call that runs
    /// queued tests, and the file's check macros.
    pub setup: Vec<String>,
    /// Test functions the body calls directly whose names neither start
    /// with `test_` nor end with `_test`, or that a `return;` follows.
    pub tests: Vec<String>,
    /// Keys that never run.
    pub excluded: Vec<Excluded>,
}

/// A key the runner never plans, runs or records, on any leg.
pub struct Excluded {
    pub key: String,
    /// Why not, for the error an `--only` with the key gets.
    pub reason: String,
}

/// A dispatch helper: a local function one of whose arguments is the test
/// function, which names the key.
pub struct Dispatch {
    pub name: String,
    /// The number of arguments the helper takes.
    pub args: usize,
    /// The 1-based position of the test function among the arguments.
    pub key: usize,
    /// Put before the test function's name to form the key, for a test
    /// function the unit runs through two helpers: a C name and `:`, or
    /// empty.
    pub prefix: String,
    /// Whether the helper runs its test function on D3D12, so that its
    /// keys do not run on i386 ([`NO_32BIT_D3D12`]); `d3d12 = true` in the
    /// TOML, which takes it only with a `prefix`, the start of those keys.
    pub d3d12: bool,
}

impl Unit {
    /// Whether `key` is one of the unit's keys that run on D3D12: those of
    /// a dispatch helper with [`Dispatch::d3d12`].
    #[must_use]
    pub fn runs_on_d3d12(&self, key: &str) -> bool {
        match &self.selection {
            Selection::Whole => false,
            Selection::Wrapped(wrapping) => wrapping
                .dispatch
                .iter()
                .any(|dispatch| dispatch.d3d12 && key.starts_with(&dispatch.prefix)),
        }
    }
}

impl Unit {
    /// Why `key` never runs, if it is one of [`Wrapping::excluded`].
    #[must_use]
    pub fn excluded(&self, key: &str) -> Option<&str> {
        match &self.selection {
            Selection::Whole => None,
            Selection::Wrapped(wrapping) => wrapping
                .excluded
                .iter()
                .find(|excluded| excluded.key == key)
                .map(|excluded| excluded.reason.as_str()),
        }
    }

    /// Whether any key of the unit runs on D3D12 ([`Self::runs_on_d3d12`]).
    #[must_use]
    pub fn has_d3d12(&self) -> bool {
        match &self.selection {
            Selection::Whole => false,
            Selection::Wrapped(wrapping) => wrapping.dispatch.iter().any(|dispatch| dispatch.d3d12),
        }
    }
}

impl Config {
    /// The configuration compiled into the binary: the exes of
    /// `wine-tests.toml`, then the vkd3d-proton and mullion suites.
    ///
    /// # Errors
    ///
    /// Returns a message when the compiled-in file does not parse; a unit
    /// test keeps that from shipping.
    pub fn builtin() -> Result<Self, String> {
        let mut config = Self::parse(WINE_TESTS)?;
        config.exes.push(vkd3d_proton());
        config.exes.push(mullion());
        Ok(config)
    }

    /// Parse a `wine-tests.toml` text.
    ///
    /// # Errors
    ///
    /// Returns a message naming the entry for a TOML syntax error, an unknown
    /// or missing key, a value of the wrong type, an `expect` value compatdb
    /// does not know, a name that is not a C
    /// identifier, an unknown PE directory, a duplicate executable, unit,
    /// helper, name or excluded key, a key position outside the helper's
    /// arguments, a name in two of `dispatch`, `setup` and `tests`, an
    /// `excluded` entry without a reason, a whole unit with any of the four,
    /// or an `unlisted` name that is also a unit.
    pub fn parse(text: &str) -> Result<Self, String> {
        let doc: DocumentMut = text.parse().map_err(|e| format!("wine-tests.toml: {e}"))?;
        check_keys(doc.as_table(), "the top level", &["exe"])?;
        let exes = match doc.get("exe") {
            Some(item) => tables(item, "exe")?
                .iter()
                .map(parse_exe)
                .collect::<Result<Vec<_>, _>>()?,
            None => Vec::new(),
        };
        unique(exes.iter().map(|exe| exe.name.as_str()), "executable")?;
        Ok(Self { exes })
    }
}

fn parse_exe(table: &Table) -> Result<Exe, String> {
    let name = string(table, "name", "an exe")?;
    if !name
        .chars()
        .all(|c| c.is_ascii_alphanumeric() || matches!(c, '_' | '-'))
    {
        return Err(format!(
            "exe {name:?}: a name holds only letters, digits, `_` and `-`"
        ));
    }
    let context = format!("exe {name}");
    check_keys(
        table,
        &context,
        &[
            "name",
            "dir",
            "pe_dirs",
            "expect",
            "unit",
            "unlisted",
            "fresh_prefix",
            "no_game_controller",
        ],
    )?;
    let dir = string(table, "dir", &context)?;
    let expect = match table.get("expect") {
        Some(item) => parse_expect(item, &context)?,
        None => Expect {
            dxgi: None,
            opengl: None,
            wined3d: None,
        },
    };
    let pe_dirs = match table.get("pe_dirs") {
        Some(item) => {
            let names = names(item, "pe_dirs", &context, |_| true)?;
            unique(
                names.iter().map(String::as_str),
                &format!("pe_dirs of {context}"),
            )?;
            if names.is_empty() {
                return Err(format!("{context}: `pe_dirs` is empty"));
            }
            names
                .iter()
                .map(|dir| {
                    PeDir::parse(dir).ok_or_else(|| {
                        format!(
                            "{context}: `pe_dirs` holds {dir:?}, not i386-windows, \
                             x86_64-windows or aarch64-windows"
                        )
                    })
                })
                .collect::<Result<Vec<_>, _>>()?
        }
        None => vec![PeDir::I386, PeDir::X86_64],
    };
    let units = tables(required(table, "unit", &context)?, &context)?
        .iter()
        .map(|unit| parse_unit(unit, &name, &dir))
        .collect::<Result<Vec<_>, _>>()?;
    unique(
        units.iter().map(|unit| unit.name.as_str()),
        &format!("unit of exe {name}"),
    )?;
    let unlisted = match table.get("unlisted") {
        Some(item) => names(item, "unlisted", &context, is_ident)?,
        None => Vec::new(),
    };
    unique(
        unlisted.iter().map(String::as_str),
        &format!("unlisted of {context}"),
    )?;
    if let Some(both) = unlisted
        .iter()
        .find(|name| units.iter().any(|unit| &unit.name == *name))
    {
        return Err(format!("{context}: {both} is both a unit and unlisted"));
    }
    let fresh_prefix = flag(table, "fresh_prefix", &context)?;
    let no_game_controller = flag(table, "no_game_controller", &context)?;
    Ok(Exe {
        name,
        dir,
        pe_dirs,
        expect,
        units,
        unlisted,
        fresh_prefix,
        no_game_controller,
        program: Program::Wine,
    })
}

/// The boolean `key` of `table`, false without it.
fn flag(table: &Table, key: &str, context: &str) -> Result<bool, String> {
    table.get(key).map_or(Ok(false), |item| {
        item.as_bool()
            .ok_or_else(|| format!("{context}: `{key}` must be true or false"))
    })
}

/// The `expect` table of an exe: `dxgi`, `opengl` and `wined3d`, each a
/// value in compatdb's spelling.
fn parse_expect(item: &Item, context: &str) -> Result<Expect, String> {
    let table = item
        .as_table_like()
        .ok_or_else(|| format!("{context}: `expect` must be a table"))?;
    if let Some((key, _)) = table
        .iter()
        .find(|(key, _)| !["dxgi", "opengl", "wined3d"].contains(key))
    {
        return Err(format!("{context}: unknown key `expect.{key}`"));
    }
    Ok(Expect {
        dxgi: expect_value(table, "dxgi", context)?,
        opengl: expect_value(table, "opengl", context)?,
        wined3d: expect_value(table, "wined3d", context)?,
    })
}

/// The value of `expect.<key>`, parsed as compatdb parses it.
fn expect_value<T: FromStr<Err: std::fmt::Display>>(
    table: &dyn toml_edit::TableLike,
    key: &str,
    context: &str,
) -> Result<Option<T>, String> {
    table.get(key).map_or(Ok(None), |item| {
        let text = item
            .as_str()
            .ok_or_else(|| format!("{context}: `expect.{key}` must be a string"))?;
        text.parse()
            .map(Some)
            .map_err(|e| format!("{context}: `expect.{key}`: {e}"))
    })
}

/// The strings of the array `item`, each passing `valid`.
fn names(
    item: &Item,
    key: &str,
    context: &str,
    valid: impl Fn(&str) -> bool,
) -> Result<Vec<String>, String> {
    item.as_array()
        .ok_or_else(|| format!("{context}: `{key}` must be an array of names"))?
        .iter()
        .map(|value| {
            value
                .as_str()
                .filter(|name| valid(name))
                .map(str::to_owned)
                .ok_or_else(|| format!("{context}: `{key}` holds a value that is not a valid name"))
        })
        .collect()
}

fn parse_unit(table: &Table, exe: &str, dir: &str) -> Result<Unit, String> {
    let name = ident(table, "name", &format!("a unit of exe {exe}"))?;
    let context = format!("unit {exe}/{name}");
    check_keys(
        table,
        &context,
        &[
            "name",
            "file",
            "needs_activation",
            "whole",
            "dispatch",
            "setup",
            "tests",
            "excluded",
        ],
    )?;
    let file = match table.get("file") {
        Some(_) => string(table, "file", &context)?,
        None => format!("{dir}/{name}.c"),
    };
    let whole = flag(table, "whole", &context)?;
    let selection = if whole {
        if ["dispatch", "setup", "tests", "excluded"]
            .iter()
            .any(|key| table.contains_key(key))
        {
            return Err(format!(
                "{context}: a whole unit takes no `dispatch`, `setup`, `tests` or `excluded`"
            ));
        }
        Selection::Whole
    } else {
        Selection::Wrapped(parse_wrapping(table, &context)?)
    };
    let needs_activation = match table.get("needs_activation") {
        Some(item) => names(item, "needs_activation", &context, |key| {
            whole == (key == "*") && !key.is_empty()
        })?,
        None => Vec::new(),
    };
    unique(
        needs_activation.iter().map(String::as_str),
        &format!("needs_activation of {context}"),
    )?;
    Ok(Unit {
        name,
        file,
        needs_activation,
        selection,
    })
}

fn parse_wrapping(table: &Table, context: &str) -> Result<Wrapping, String> {
    let dispatch = match table.get("dispatch") {
        Some(item) => item
            .as_array()
            .ok_or_else(|| format!("{context}: `dispatch` must be an array of inline tables"))?
            .iter()
            .map(|value| parse_dispatch(value, context))
            .collect::<Result<Vec<_>, _>>()?,
        None => Vec::new(),
    };
    let list = |key: &str| {
        table.get(key).map_or_else(
            || Ok(Vec::new()),
            |item| names(item, key, context, is_ident),
        )
    };
    let setup = list("setup")?;
    let tests = list("tests")?;
    unique(
        dispatch.iter().map(|helper| helper.name.as_str()),
        &format!("dispatch helper of {context}"),
    )?;
    unique(
        setup.iter().map(String::as_str),
        &format!("setup of {context}"),
    )?;
    unique(
        tests.iter().map(String::as_str),
        &format!("tests of {context}"),
    )?;
    if let Some(both) = dispatch.iter().find(|helper| setup.contains(&helper.name)) {
        return Err(format!(
            "{context}: {} is both setup and a dispatch helper",
            both.name
        ));
    }
    if let Some(both) = tests
        .iter()
        .find(|name| setup.contains(name) || dispatch.iter().any(|h| &h.name == *name))
    {
        return Err(format!(
            "{context}: {both} is in `tests` and also setup or a dispatch helper"
        ));
    }
    let excluded = match table.get("excluded") {
        Some(item) => item
            .as_array()
            .ok_or_else(|| format!("{context}: `excluded` must be an array of inline tables"))?
            .iter()
            .map(|value| parse_excluded(value, context))
            .collect::<Result<Vec<_>, _>>()?,
        None => Vec::new(),
    };
    unique(
        excluded.iter().map(|excluded| excluded.key.as_str()),
        &format!("excluded key of {context}"),
    )?;
    Ok(Wrapping {
        dispatch,
        setup,
        tests,
        excluded,
    })
}

fn parse_excluded(value: &Value, context: &str) -> Result<Excluded, String> {
    let table = value
        .as_inline_table()
        .ok_or_else(|| format!("{context}: an `excluded` entry must be an inline table"))?;
    if let Some((key, _)) = table
        .iter()
        .find(|(key, _)| !["key", "reason"].contains(key))
    {
        return Err(format!("{context}: unknown excluded key `{key}`"));
    }
    let text = |key: &str| {
        table
            .get(key)
            .and_then(Value::as_str)
            .filter(|text| !text.is_empty())
            .map(str::to_owned)
            .ok_or_else(|| {
                format!("{context}: an `excluded` entry needs a `{key}` that is a non-empty string")
            })
    };
    Ok(Excluded {
        key: text("key")?,
        reason: text("reason")?,
    })
}

fn parse_dispatch(value: &Value, context: &str) -> Result<Dispatch, String> {
    let table = value
        .as_inline_table()
        .ok_or_else(|| format!("{context}: a `dispatch` entry must be an inline table"))?;
    if let Some((key, _)) = table
        .iter()
        .find(|(key, _)| !["name", "args", "key", "prefix", "d3d12"].contains(key))
    {
        return Err(format!("{context}: unknown dispatch key `{key}`"));
    }
    let name = table
        .get("name")
        .and_then(Value::as_str)
        .filter(|name| is_ident(name))
        .ok_or_else(|| format!("{context}: a dispatch entry needs a `name` that is a C name"))?
        .to_owned();
    let count = |key: &str| -> Result<usize, String> {
        table.get(key).map_or(Ok(1), |value| {
            value
                .as_integer()
                .and_then(|n| usize::try_from(n).ok())
                .filter(|&n| n >= 1)
                .ok_or_else(|| format!("{context}: `{key}` of {name} must be a positive integer"))
        })
    };
    let args = count("args")?;
    let key = count("key")?;
    if key > args {
        return Err(format!(
            "{context}: `key` of {name} is {key}, past its {args} arguments"
        ));
    }
    let prefix = match table.get("prefix") {
        Some(value) => value
            .as_str()
            .filter(|prefix| prefix.strip_suffix(':').is_some_and(is_ident))
            .ok_or_else(|| {
                format!("{context}: `prefix` of {name} must be a C name followed by `:`")
            })?
            .to_owned(),
        None => String::new(),
    };
    let d3d12 = match table.get("d3d12") {
        Some(value) => value
            .as_bool()
            .ok_or_else(|| format!("{context}: `d3d12` of {name} must be a boolean"))?,
        None => false,
    };
    if d3d12 && prefix.is_empty() {
        return Err(format!(
            "{context}: `d3d12` of {name} needs a `prefix`, which starts the keys it marks"
        ));
    }
    Ok(Dispatch {
        name,
        args,
        key,
        prefix,
        d3d12,
    })
}

/// Whether `name` is a C identifier.
#[must_use]
pub fn is_ident(name: &str) -> bool {
    let mut chars = name.chars();
    chars
        .next()
        .is_some_and(|first| first.is_ascii_alphabetic() || first == '_')
        && chars.all(|c| c.is_ascii_alphanumeric() || c == '_')
}

fn check_keys(table: &Table, context: &str, known: &[&str]) -> Result<(), String> {
    match table.iter().find(|(key, _)| !known.contains(key)) {
        Some((key, _)) => Err(format!("{context}: unknown key `{key}`")),
        None => Ok(()),
    }
}

fn required<'t>(table: &'t Table, key: &str, context: &str) -> Result<&'t Item, String> {
    table
        .get(key)
        .ok_or_else(|| format!("{context}: missing `{key}`"))
}

fn tables<'t>(item: &'t Item, context: &str) -> Result<&'t ArrayOfTables, String> {
    item.as_array_of_tables()
        .ok_or_else(|| format!("{context}: expected an array of tables ([[...]])"))
}

fn string(table: &Table, key: &str, context: &str) -> Result<String, String> {
    required(table, key, context)?
        .as_str()
        .filter(|value| !value.is_empty())
        .map(str::to_owned)
        .ok_or_else(|| format!("{context}: `{key}` must be a non-empty string"))
}

fn ident(table: &Table, key: &str, context: &str) -> Result<String, String> {
    let value = string(table, key, context)?;
    if is_ident(&value) {
        Ok(value)
    } else {
        Err(format!("{context}: `{key}` {value:?} is not a C name"))
    }
}

fn unique<'n>(names: impl Iterator<Item = &'n str>, what: &str) -> Result<(), String> {
    let mut seen = BTreeSet::new();
    for name in names {
        if !seen.insert(name) {
            return Err(format!("duplicate {what} {name}"));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests;

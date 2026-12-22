//! Where the runner finds the bundle and keeps its state.
//!
//! The paths follow `bin/lib/profile.sh`: the root is `WINE_BUILD_ROOT`
//! when it is set, else the directory that holds this repository's
//! checkout; the bundle is `<root>/dist/wine` and the state directory
//! `<root>/build/conformance`, beside the build trees.
//!
//! The state directory is a tree much as `claim_tree` in `profile.sh` makes
//! them: it is used only when it is missing, empty or carries the marker
//! file `.wine-build-tree` naming it `conformance`, and then marked. A
//! directory counts as empty when it holds nothing but `.DS_Store` files and
//! subdirectories that count as empty, so empty subdirectories do too; a
//! symbolic link counts as content. `claim_tree` looks at the top level
//! only. The directories inside the state directory that a run empties (the
//! prefix, the working directory, a recorded executable's raw logs) carry
//! markers of their own, which stay while they are emptied, and one without
//! its marker, or a symbolic link in place of one, is never used or
//! deleted. A delete never follows a symbolic link. The run logs under
//! `runs/` are never deleted.

use std::{
    ffi::OsStr,
    fmt::Write as _,
    fs::{self, File},
    io::{self, Read as _},
    path::{Path, PathBuf},
    thread,
    time::{Duration, SystemTime, UNIX_EPOCH},
};

use compatdb_core::Dxgi;

use crate::{
    model::PeDir,
    mullion_output::{self, Listed},
    outcome::Key,
};

/// The file that marks a tree, as `TREE_MARKER` in `profile.sh`.
pub const TREE_MARKER: &str = ".wine-build-tree";

/// The file macOS writes into a directory that a Finder window shows, at
/// any time, also while the runner fills or empties it.
const DS_STORE: &str = ".DS_Store";

/// The most passes [`fresh_dir`] makes over a tree's entries before it
/// gives up.
const EMPTY_PASSES: u32 = 5;

/// The pause before each pass of [`fresh_dir`] after the first.
const EMPTY_PAUSE: Duration = Duration::from_millis(100);

/// The tree name of the state directory.
pub const STATE_TREE: &str = "conformance";

/// The tree names of the directories in the state directory a run
/// replaces.
pub const PREFIX_TREE: &str = "conformance-prefix";
pub const WORK_TREE: &str = "conformance-work";
pub const BASELINE_RAW_TREE: &str = "conformance-baseline-raw";

/// The root of the build trees: `wine_build_root` when it is set and not
/// empty, else the parent of the checkout that holds `manifest_dir`, the
/// crate's directory.
#[must_use]
pub fn root(wine_build_root: Option<&OsStr>, manifest_dir: &Path) -> PathBuf {
    match wine_build_root {
        Some(root) if !root.is_empty() => PathBuf::from(root),
        _ => {
            let checkout = manifest_dir.parent().unwrap_or(manifest_dir);
            checkout.parent().unwrap_or(checkout).to_path_buf()
        }
    }
}

/// The default bundle under `root`.
#[must_use]
pub fn default_bundle(root: &Path) -> PathBuf {
    root.join("dist").join("wine")
}

/// The default state directory under `root`.
#[must_use]
pub fn default_state(root: &Path) -> PathBuf {
    root.join("build").join(STATE_TREE)
}

/// The directory of the state directories `perf` keeps for its two engines,
/// by default, under `root`.
#[must_use]
pub fn default_perf_state(root: &Path) -> PathBuf {
    root.join("build").join("perf")
}

/// The tree name of the deqp-vk suite's state directory.
pub const DEQP_STATE_TREE: &str = "deqp-vk";

/// The tree name of the deqp-vk suite's working directory, which each
/// invocation makes fresh.
pub const DEQP_WORK_TREE: &str = "deqp-vk-work";

/// The default state directory of the deqp-vk suite under `root`.
#[must_use]
pub fn default_deqp_state(root: &Path) -> PathBuf {
    root.join("build").join(DEQP_STATE_TREE)
}

/// The default `deqp-vk` dist under `root`, where `bin/build-vk-gl-cts.sh`
/// stages it.
#[must_use]
pub fn default_deqp(root: &Path) -> PathBuf {
    root.join("build").join("vk-gl-cts").join("dist")
}

/// The default validation layers under `root`, where
/// `bin/build-vulkan-validation-layers.sh` stages them.
#[must_use]
pub fn default_validation_layers(root: &Path) -> PathBuf {
    root.join("build")
        .join("vulkan-validation-layers")
        .join("dist")
}

/// The default dist of vkd3d-proton's test program under `root`, where
/// `bin/build-vkd3d-proton-tests.sh` stages it.
#[must_use]
pub fn default_vkd3d_proton_tests(root: &Path) -> PathBuf {
    root.join("build").join("vkd3d-proton-tests").join("dist")
}

/// The header component that names the commit of vkd3d-proton's test
/// program, in the baselines of the vkd3d-proton suite.
pub const VKD3D_PROTON_TESTS_COMPONENT: &str = "vkd3d-proton-tests";

/// A dist of vkd3d-proton's test program, as
/// `bin/build-vkd3d-proton-tests.sh` stages it.
pub struct Vkd3dProtonTests {
    pub dir: PathBuf,
    /// The vkd3d-proton commit the program was built from, of `COMMIT`.
    pub commit: String,
}

impl Vkd3dProtonTests {
    /// The dist in `dir`, made absolute.
    ///
    /// # Errors
    ///
    /// Returns a message when `COMMIT`, which the build script writes last,
    /// is missing or empty.
    pub fn open(dir: &Path) -> Result<Self, String> {
        let dir = std::path::absolute(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        let path = dir.join("COMMIT");
        let commit = fs::read_to_string(&path).map_err(|e| {
            format!(
                "{}: {e}; bin/build-vkd3d-proton-tests.sh stages vkd3d-proton's tests",
                path.display()
            )
        })?;
        let commit = commit.trim().to_owned();
        if commit.is_empty() {
            return Err(format!("{} is empty", path.display()));
        }
        Ok(Self { dir, commit })
    }

    /// `<leg>/vkd3d-proton_test.exe`.
    #[must_use]
    pub fn test_exe(&self, leg: PeDir) -> PathBuf {
        self.dir.join(leg.as_str()).join("vkd3d-proton_test.exe")
    }
}

/// The default tree of Mullion's tests under `root`, where
/// `bin/build-mullion-tests.sh` builds it.
#[must_use]
pub fn default_mullion_tests(root: &Path) -> PathBuf {
    root.join("build").join("mullion-tests")
}

/// The default cache of Microsoft's shader compilers under `root`: in the
/// cache directory of the build scripts (`CACHE_DIR` of
/// `bin/bundle-wine.sh`), which the bundle never takes files from.
#[must_use]
pub fn default_mullion_compilers(root: &Path) -> PathBuf {
    root.join("cache").join("mullion-compilers")
}

/// The header component that names the Mullion commit of the mullion
/// suite's tests, in its baseline.
pub const MULLION_TESTS_COMPONENT: &str = "mullion-tests";

/// The header component of the bundle's Mullion, which the mullion suite's
/// tests must be built from.
pub const MULLION_COMPONENT: &str = "mullion";

/// A tree of Mullion's tests, as `bin/build-mullion-tests.sh` builds it.
pub struct MullionTests {
    pub dir: PathBuf,
    /// The Mullion commit the tests were built from, of `COMMIT`.
    pub commit: String,
    /// The tests the tree declares, of `TESTS`.
    pub tests: Vec<Listed>,
}

impl MullionTests {
    /// The tree in `dir`, made absolute.
    ///
    /// # Errors
    ///
    /// Returns a message when `COMMIT`, which the build script writes last,
    /// is missing or empty, when `TESTS` does not parse
    /// ([`crate::mullion_output::parse_list`]), and when `run.py`,
    /// `compilers.py` or the meson tree is missing.
    pub fn open(dir: &Path) -> Result<Self, String> {
        let dir = std::path::absolute(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        let read = |name: &str| {
            let path = dir.join(name);
            fs::read_to_string(&path).map_err(|e| {
                format!(
                    "{}: {e}; bin/build-mullion-tests.sh builds Mullion's tests",
                    path.display()
                )
            })
        };
        let commit = read("COMMIT")?.trim().to_owned();
        if commit.is_empty() {
            return Err(format!("{} is empty", dir.join("COMMIT").display()));
        }
        let tests = mullion_output::parse_list(&read("TESTS")?)
            .map_err(|e| format!("{}: {e}", dir.join("TESTS").display()))?;
        let tree = Self { dir, commit, tests };
        for path in [
            tree.run_py(),
            tree.compilers_py(),
            tree.build().join("meson-info").join("intro-tests.json"),
        ] {
            if !path.is_file() {
                return Err(format!(
                    "{} is missing; bin/build-mullion-tests.sh builds Mullion's tests",
                    path.display()
                ));
            }
        }
        Ok(tree)
    }

    /// The meson tree, `arm64x`.
    #[must_use]
    pub fn build(&self) -> PathBuf {
        self.dir.join("arm64x")
    }

    /// The directory run.py writes the log of each result into,
    /// `arm64x/meson-logs/tests`.
    #[must_use]
    pub fn logs(&self) -> PathBuf {
        self.build().join("meson-logs").join("tests")
    }

    /// Mullion's runner of its tests, `src/tests/run.py`.
    #[must_use]
    pub fn run_py(&self) -> PathBuf {
        self.dir.join("src").join("tests").join("run.py")
    }

    /// Mullion's fetcher of Microsoft's shader compilers,
    /// `src/tests/compilers.py`.
    #[must_use]
    pub fn compilers_py(&self) -> PathBuf {
        self.dir.join("src").join("tests").join("compilers.py")
    }

    /// `KEY`, what the tree was built from, whose digest identifies the
    /// tests in the resume state.
    #[must_use]
    pub fn key_file(&self) -> PathBuf {
        self.dir.join("KEY")
    }

    /// The tests that run in Wine, in the order of `TESTS`.
    pub fn in_wine(&self) -> impl Iterator<Item = &Listed> {
        self.tests.iter().filter(|test| test.in_suite())
    }
}

/// A bundle with its graphics tests.
pub struct Bundle {
    pub dir: PathBuf,
    /// `wine.app`, the signed application `bin`, `lib` and `share` link
    /// into ([`crate::seal`]).
    pub app: PathBuf,
    /// `bin/wine`.
    pub wine: PathBuf,
    /// `bin/wineserver`.
    pub wineserver: PathBuf,
    /// `lib/wine/tests`.
    pub tests: PathBuf,
}

impl Bundle {
    /// The bundle in `dir`, made absolute.
    ///
    /// # Errors
    ///
    /// Returns a message when `bin/wine`, `bin/wineserver`,
    /// `lib/wine/tests/VERSION` or `lib/wine/tests/COMPONENTS` is missing:
    /// the tests come with a full bundle only.
    pub fn open(dir: &Path) -> Result<Self, String> {
        let dir = std::path::absolute(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        let bundle = Self {
            app: dir.join("wine.app"),
            wine: dir.join("bin").join("wine"),
            wineserver: dir.join("bin").join("wineserver"),
            tests: dir.join("lib").join("wine").join("tests"),
            dir,
        };
        for path in [
            &bundle.wine,
            &bundle.wineserver,
            &bundle.tests.join("VERSION"),
            &bundle.tests.join("COMPONENTS"),
        ] {
            if !path.is_file() {
                return Err(format!(
                    "{} is no bundle with graphics tests: {} is missing (a full bundle of \
                     bin/bundle-wine.sh has them)",
                    bundle.dir.display(),
                    path.display()
                ));
            }
        }
        Ok(bundle)
    }

    /// `lib/wine/tests/<leg>/<exe>_test.exe`.
    #[must_use]
    pub fn test_exe(&self, leg: PeDir, exe: &str) -> PathBuf {
        self.tests
            .join(leg.as_str())
            .join(format!("{exe}_test.exe"))
    }
}

/// Copy the test executable `from` to `to`, unless `to` is a file already.
///
/// A test process runs from such a copy in the working directory
/// ([`State::test_copy`]), never from the tree it comes from, the bundle or
/// vkd3d-proton's dist: mtld3d writes its shader cache and its logs beside
/// the executable, which inside `wine.app` breaks the bundle's signature.
/// On APFS `fs::copy` clones the file, so the copy takes no space and next
/// to no time.
///
/// # Errors
///
/// Returns the I/O error of making `to`'s directory or of the copy.
pub fn place_test_copy(from: &Path, to: &Path) -> io::Result<()> {
    if to.is_file() {
        return Ok(());
    }
    if let Some(dir) = to.parent() {
        fs::create_dir_all(dir)?;
    }
    fs::copy(from, to).map(|_| ())
}

/// The claimed state directory, locked for the invocation.
pub struct State {
    pub dir: PathBuf,
    /// The exclusive lock on `.lock`, held until the state is dropped.
    lock: File,
}

impl Drop for State {
    /// Unlock before the file closes. A `flock` belongs to the open file,
    /// which closing ends only with its last descriptor, and a child that
    /// another thread spawns holds a copy until its exec closes it.
    fn drop(&mut self) {
        let _ = self.lock.unlock();
    }
}

impl State {
    /// Claim `dir` as the state directory ([`claim_dir`]) and lock it.
    ///
    /// # Errors
    ///
    /// Returns a message when the directory is not the runner's, cannot be
    /// made, or another invocation holds its lock.
    pub fn claim(dir: &Path) -> Result<Self, String> {
        Self::claim_tree(dir, STATE_TREE)
    }

    /// [`Self::claim`] for the state directory of another suite, the tree
    /// `name`.
    ///
    /// # Errors
    ///
    /// As [`Self::claim`].
    pub fn claim_tree(dir: &Path, name: &str) -> Result<Self, String> {
        let dir = std::path::absolute(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
        claim_dir(&dir, name)?;
        let path = dir.join(".lock");
        let lock = File::create(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        match lock.try_lock() {
            Ok(()) => {}
            Err(fs::TryLockError::WouldBlock) => {
                return Err(format!(
                    "another conformance run uses {} (it holds {})",
                    dir.display(),
                    path.display()
                ));
            }
            Err(fs::TryLockError::Error(e)) => {
                return Err(format!("{}: cannot lock: {e}", path.display()));
            }
        }
        Ok(Self { dir, lock })
    }

    /// The Wine prefix of the run, made fresh by each invocation.
    #[must_use]
    pub fn prefix(&self) -> PathBuf {
        self.dir.join("prefix")
    }

    /// The working directory of every Wine process and the shader cache of
    /// vkd3d-proton and DXMT, made fresh by each invocation.
    #[must_use]
    pub fn work(&self) -> PathBuf {
        self.dir.join("work")
    }

    /// The copy of the test executable `source` of the suite `exe` on `leg`
    /// that the test processes run, `work/tests/<exe>/<leg>/` with the file
    /// name of `source` ([`place_test_copy`]).
    ///
    /// The name stays, since compatdb's log names the process by it. Each
    /// suite's copy has a directory of its own, as each program has in the
    /// tree it comes from: Wine loads a DLL beside the executable as a
    /// native one, and mtld3d's shader cache and logs go there.
    #[must_use]
    pub fn test_copy(&self, exe: &str, leg: PeDir, source: &Path) -> PathBuf {
        let dir = self.work().join("tests").join(exe).join(leg.as_str());
        source.file_name().map_or_else(
            || dir.join(format!("{exe}_test.exe")),
            |name| dir.join(name),
        )
    }

    /// The raw logs of every run, `runs/<run id>`.
    #[must_use]
    pub fn runs(&self) -> PathBuf {
        self.dir.join("runs")
    }

    /// The resume files.
    #[must_use]
    pub fn resume(&self) -> PathBuf {
        self.dir.join("resume")
    }

    /// The raw logs of the run `exe`'s baseline was recorded from.
    #[must_use]
    pub fn baseline_raw(&self, exe: &str) -> PathBuf {
        self.baseline_raw_on(exe, None)
    }

    /// [`Self::baseline_raw`] of the baseline on the DXGI-family tree
    /// `dxgi`: `baseline-raw/<impl>/<exe>` for a tree whose baselines have a
    /// directory of their own ([`crate::baseline::dxgi_dir`]), so its record
    /// keeps the default's raw logs.
    #[must_use]
    pub fn baseline_raw_on(&self, exe: &str, dxgi: Option<Dxgi>) -> PathBuf {
        crate::baseline::dxgi_dir(&self.dir.join("baseline-raw"), dxgi).join(exe)
    }
}

/// The tree name in the marker of `dir`, if it has one.
fn marker(dir: &Path) -> Option<String> {
    let mut text = String::new();
    File::open(dir.join(TREE_MARKER))
        .and_then(|mut file| file.read_to_string(&mut text))
        .ok()?;
    Some(text.trim_end().to_owned())
}

/// Whether `dir` exists and holds anything but `.DS_Store` files, also in
/// its subdirectories: a subdirectory that is empty or holds only those
/// counts as empty, a symbolic link of any name as content.
///
/// A Finder window writes those into a tree whose delete stopped part way
/// too, which then holds nothing else.
fn is_non_empty(dir: &Path) -> io::Result<bool> {
    let entries = match fs::read_dir(dir) {
        Ok(entries) => entries,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(false),
        Err(e) => return Err(e),
    };
    for entry in entries {
        let entry = entry?;
        let kind = entry.file_type()?;
        let holds = if kind.is_dir() {
            is_non_empty(&entry.path())?
        } else {
            !kind.is_file() || entry.file_name() != DS_STORE
        };
        if holds {
            return Ok(true);
        }
    }
    Ok(false)
}

/// Make `dir` the tree `name` and mark it, as `claim_tree` in `profile.sh`
/// does without its wipe.
///
/// # Errors
///
/// Returns a message when `dir` carries the marker of another tree, is not
/// empty without a marker, or cannot be made or marked.
pub fn claim_dir(dir: &Path, name: &str) -> Result<(), String> {
    let at = |e: io::Error| format!("{}: {e}", dir.display());
    match marker(dir) {
        Some(found) if found == name => {}
        Some(found) => {
            return Err(format!(
                "{} is the tree '{found}', not '{name}'",
                dir.display()
            ));
        }
        None if is_non_empty(dir).map_err(at)? => {
            return Err(format!(
                "{} is not empty and has no {TREE_MARKER}, so the runner did not make it; remove \
                 it or name another directory",
                dir.display()
            ));
        }
        None => {}
    }
    fs::create_dir_all(dir).map_err(at)?;
    fs::write(dir.join(TREE_MARKER), format!("{name}\n")).map_err(at)
}

/// [`claim_dir`] for a tree inside the state directory, which must not be a
/// symbolic link: the marker and the run's files would go into the link's
/// target.
///
/// # Errors
///
/// As [`claim_dir`], and for a symbolic link.
pub fn claim_inner(dir: &Path, name: &str) -> Result<(), String> {
    if fs::symlink_metadata(dir).is_ok_and(|meta| meta.file_type().is_symlink()) {
        return Err(format!(
            "{} is a symbolic link; the runner makes it as a directory of its own",
            dir.display()
        ));
    }
    claim_dir(dir, name)
}

/// Make `dir`, a tree inside the state directory, the tree `name`, empty
/// but for its marker: a directory that carries the marker of `name` is
/// emptied, a missing or empty one is made.
///
/// The marker stays while the tree is emptied, so a delete that fails or is
/// interrupted leaves a tree the next invocation takes as its own. A
/// `.DS_Store` that a Finder window writes meanwhile is deleted in a later
/// pass.
///
/// # Errors
///
/// As [`claim_inner`], and when the old tree cannot be deleted.
pub fn fresh_dir(dir: &Path, name: &str) -> Result<(), String> {
    claim_inner(dir, name)?;
    empty_tree(dir, remove_entry).map_err(|e| format!("{}: cannot delete: {e}", dir.display()))
}

/// Delete everything in `dir` but its marker, each entry with `remove`.
///
/// A `.DS_Store` that a Finder window writes into a directory `remove` is
/// emptying makes it fail with "Directory not empty". So `dir` is listed
/// again after each pass, and what is left, the latecomer included, goes in
/// the next pass, after [`EMPTY_PAUSE`], for at most [`EMPTY_PASSES`]
/// passes. Only that error is tried again; an entry that is gone before
/// `remove` reaches it is no error.
///
/// # Errors
///
/// Returns the error of listing `dir`, any other error of `remove` at once,
/// and "directory not empty" when entries are left after the last pass,
/// each with the entry it is about.
fn empty_tree(dir: &Path, mut remove: impl FnMut(&Path) -> io::Result<()>) -> io::Result<()> {
    let at =
        |path: &Path, e: io::Error| io::Error::new(e.kind(), format!("{}: {e}", path.display()));
    let mut pass = 0;
    loop {
        let mut left = Vec::new();
        for entry in fs::read_dir(dir)? {
            let entry = entry?;
            if entry.file_name() != TREE_MARKER {
                left.push(entry.path());
            }
        }
        let Some(first) = left.first() else {
            return Ok(());
        };
        if pass == EMPTY_PASSES {
            return Err(at(first, io::ErrorKind::DirectoryNotEmpty.into()));
        }
        if pass > 0 {
            thread::sleep(EMPTY_PAUSE);
        }
        pass += 1;
        for path in &left {
            match remove(path) {
                Err(e)
                    if !matches!(
                        e.kind(),
                        io::ErrorKind::NotFound | io::ErrorKind::DirectoryNotEmpty
                    ) =>
                {
                    return Err(at(path, e));
                }
                _ => {}
            }
        }
    }
}

/// Remove `path`: a directory with everything in it, anything else, a
/// symbolic link included, by itself.
fn remove_entry(path: &Path) -> io::Result<()> {
    if fs::symlink_metadata(path)?.is_dir() {
        fs::remove_dir_all(path)
    } else {
        fs::remove_file(path)
    }
}

/// The id of a run started at `time`: its UTC time as
/// `YYYYMMDD-HHMMSS`, which sorts as the runs started.
#[must_use]
pub fn run_id(time: SystemTime) -> String {
    let seconds = time
        .duration_since(UNIX_EPOCH)
        .map_or(0, |since| since.as_secs());
    let days = i64::try_from(seconds / 86_400).unwrap_or(0);
    let of_day = seconds % 86_400;
    let (year, month, day) = civil_from_days(days);
    let mut id = String::new();
    let _ = write!(
        id,
        "{year:04}{month:02}{day:02}-{:02}{:02}{:02}",
        of_day / 3600,
        of_day / 60 % 60,
        of_day % 60
    );
    id
}

/// Whether `text` has the shape of a [`run_id`]: eight digits, `-` and six
/// digits, so it names a directory in `runs/` and nothing else.
#[must_use]
pub fn is_run_id(text: &str) -> bool {
    text.len() == 15
        && text.bytes().enumerate().all(|(index, b)| {
            if index == 8 {
                b == b'-'
            } else {
                b.is_ascii_digit()
            }
        })
}

/// The proleptic Gregorian date of `days` since 1970-01-01, after Howard
/// Hinnant's `civil_from_days`.
const fn civil_from_days(days: i64) -> (i64, i64, i64) {
    let z = days + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z.rem_euclid(146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = yoe + era * 400 + if month <= 2 { 1 } else { 0 };
    (year, month, day)
}

/// The file name of a test's raw log in its unit's directory: `<key>.log`,
/// or `whole.log` for a whole unit, which is the only test of its
/// directory.
#[must_use]
pub fn log_file(key: &Key) -> String {
    match key {
        Key::Whole => String::from("whole.log"),
        Key::Function(key) => format!("{key}.log"),
    }
}

/// The digest of a file's content for a resume identity.
///
/// FNV-1a over its bytes and its length, as `fnv1a64:<hex>:<length>`. Not
/// a security hash: it only tells a rebuilt test executable from the one a
/// resume file was written for.
///
/// # Errors
///
/// Returns the I/O error of reading the file.
pub fn file_digest(path: &Path) -> io::Result<String> {
    let mut file = File::open(path)?;
    let mut hash: u64 = 0xcbf2_9ce4_8422_2325;
    let mut length: u64 = 0;
    let mut buffer = vec![0u8; 1 << 16];
    loop {
        let read = file.read(&mut buffer)?;
        if read == 0 {
            break;
        }
        for &byte in &buffer[..read] {
            hash = (hash ^ u64::from(byte)).wrapping_mul(0x0100_0000_01b3);
        }
        length += u64::try_from(read).unwrap_or(u64::MAX);
    }
    Ok(format!("fnv1a64:{hash:016x}:{length}"))
}

#[cfg(test)]
mod tests;

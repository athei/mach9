//! The wineserver session a launch runs in: reuse the one that is up, or boot a
//! fresh one.
//!
//! A session keeps the retina mode it booted with. winemac reads `RetinaMode`
//! once per process, and the desktop process (`explorer.exe /desktop`), which
//! owns the Win32 display state every other process reads, starts with the
//! session; it also records the display mode retina is judged against in a
//! volatile key at that moment. A `reg add` into a running session changes
//! the registry and nothing else: a game launched with retina on into a
//! session booted with it off gets the desktop in points, a short mode list,
//! and every frame upscaled. So a launch that wants the other mode stops the
//! running session, and everything in it, and boots a new one.
//!
//! The system DPI is kept the same way: every process reads it once at start,
//! and the desktop process gives each monitor the DPI it started with, which
//! is what a per-monitor-aware program reads. A launch that wants another DPI
//! restarts the session too.
//!
//! So is the desktop's `emulate_modeset`, the value the launch's rules give
//! `explorer.exe`
//! ([`Rule::emulate_modeset`](compatdb_core::Rule::emulate_modeset)). The
//! session's display mode list is the one the process that refreshed it
//! last built, the desktop when it starts and on each change of the Mac's
//! display mode: Wine's virtual modes with the value on, the display's own
//! with it off. A game whose launch sets it off in a session whose desktop
//! has it on lists sizes the display lacks and fails to set them. A launch
//! whose desktop gets another value restarts the session. A Steam game runs
//! in Steam's session, so the first launch decides, and a later one with
//! another value restarts it, Steam included. The rules of a
//! `WINE_COMPATDB_FILE` are not looked at.
//!
//! The live registry cannot say which mode a session booted with, so the
//! launcher writes it down: before every boot it stamps `prefix-session` in
//! the support directory with the mode, the DPI, the desktop's
//! `emulate_modeset` and the time. A running wineserver that started at or
//! after that time booted from the `user.reg`
//! the launcher wrote with the stamp. One that started before it, or a
//! missing stamp, means a session nobody vouches for, and it is restarted
//! like a mismatched one.

use std::{
    ffi::CStr,
    fmt, fs, io,
    os::{
        fd::AsRawFd,
        unix::fs::{DirBuilderExt, MetadataExt, OpenOptionsExt},
    },
    path::{Path, PathBuf},
    process::Command,
    thread,
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};

use compatdb_core::{Table, VersionInfo};
use gamelauncher_core::{bundle, fsutil::write_atomic};
use log::{info, warn};

use crate::on_off;

/// How long a stopped session may take to release its lock after
/// `wineserver -k` returns. The command itself already waits about ten
/// seconds for an orderly exit before it sends `SIGKILL`.
const EXIT_WAIT: Duration = Duration::from_secs(15);

/// The session a launch goes into.
pub enum Session {
    /// No wineserver is up; the lock is held so none can come up until the
    /// registry is written. Dropping it lets the game's session boot.
    Fresh(#[expect(dead_code, reason = "only held, for its drop")] ServerLock),
    /// A wineserver booted with the wanted [`Desktop`] is up.
    Running,
}

/// What a session's desktop starts with and keeps for the session's life.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Desktop {
    /// The Mac driver's retina mode.
    pub retina: bool,
    /// The system DPI.
    pub dpi: u32,
    /// The `emulate_modeset` compatdb's rules give `explorer.exe`; `None`
    /// when they leave it to the registry.
    pub emulate_modeset: Option<bool>,
}

impl fmt::Display for Desktop {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            f,
            "retina mode {} at {} DPI, emulate_modeset {}",
            on_off(self.retina),
            self.dpi,
            self.emulate_modeset.map_or("default", on_off)
        )
    }
}

/// The `emulate_modeset` the launch's `table` and the built-in rules give the
/// desktop's `explorer.exe`, `None` when they leave it to the registry.
pub fn desktop_emulate_modeset(table: &Table) -> Option<bool> {
    table
        .preview("explorer.exe", &VersionInfo::default())
        .emulate_modeset()
}

/// Reuse the running session when it booted with `desktop`, otherwise stop
/// it with `wineserver`; either way, when a fresh session is next, stamp it.
pub fn prepare(
    prefix: &Path,
    support: &Path,
    wineserver: &Path,
    desktop: Desktop,
) -> io::Result<Session> {
    let base = server_base_dir();
    let stamp_path = bundle::session_stamp_path(support);
    let pid = server_pid(&base, prefix)?;
    let server = pid.map_or(Server::Down, |pid| {
        process_start(pid).map_or(Server::Unknown, Server::StartedAt)
    });
    let stamp = fs::read_to_string(&stamp_path)
        .ok()
        .and_then(|text| Stamp::parse(&text));

    match decide(server, stamp.as_ref(), desktop) {
        Decision::Reuse => {
            info!("reusing the running wine session, booted with {desktop}");
            return Ok(Session::Running);
        }
        Decision::Restart(reason) => {
            let pid = pid.unwrap_or_default();
            warn!(
                "stopping the running wine session (wineserver PID {pid}): {reason}; this launch \
                 wants {desktop}"
            );
            stop_server(wineserver)?;
        }
        Decision::Boot => {}
    }

    let lock = wait_for_lock(&base, prefix)?;
    let stamp = Stamp {
        retina: desktop.retina,
        dpi: desktop.dpi,
        emulate_modeset: desktop.emulate_modeset,
        booted_after: now_secs(),
    };
    // Written while the lock is held: a session that boots from here on
    // started after this time and loads the user.reg written under this lock.
    write_atomic(&stamp_path, &stamp.format())?;
    info!("booting a fresh wine session with {desktop}");
    Ok(Session::Fresh(lock))
}

/// What to do with the prefix's wineserver.
#[derive(Debug, PartialEq, Eq)]
enum Decision {
    /// None is up.
    Boot,
    /// One is up and booted with the wanted [`Desktop`].
    Reuse,
    /// One is up that booted with another [`Desktop`], or an unknown one.
    Restart(&'static str),
}

/// The prefix's wineserver as the lock and the process table show it.
#[derive(Clone, Copy)]
enum Server {
    Down,
    /// Up, started at this many seconds since the Unix epoch.
    StartedAt(u64),
    /// Up, but its start time cannot be read or the lock holder is no
    /// wineserver.
    Unknown,
}

fn decide(server: Server, stamp: Option<&Stamp>, desktop: Desktop) -> Decision {
    let started = match server {
        Server::Down => return Decision::Boot,
        Server::Unknown => return Decision::Restart("its start time cannot be read"),
        Server::StartedAt(started) => started,
    };
    let Some(stamp) = stamp else {
        return Decision::Restart("no session stamp records how it booted");
    };
    if started < stamp.booted_after {
        return Decision::Restart("it started before the last stamped boot, outside the launcher");
    }
    if stamp.retina != desktop.retina {
        return Decision::Restart("it booted with the other retina mode");
    }
    if stamp.dpi != desktop.dpi {
        return Decision::Restart("it booted with another DPI");
    }
    if stamp.emulate_modeset != desktop.emulate_modeset {
        return Decision::Restart("its desktop has another emulate_modeset");
    }
    Decision::Reuse
}

/// The [`Desktop`] a session booted with, and the time before which it
/// cannot have started. A stamp written before the DPI or the desktop's
/// `emulate_modeset` was recorded parses as none, so the session it
/// describes is restarted once.
#[derive(Debug, PartialEq, Eq)]
struct Stamp {
    retina: bool,
    dpi: u32,
    emulate_modeset: Option<bool>,
    /// Seconds since the Unix epoch, rounded down.
    booted_after: u64,
}

impl Stamp {
    fn parse(text: &str) -> Option<Self> {
        let mut retina = None;
        let mut dpi = None;
        let mut emulate_modeset = None;
        let mut booted_after = None;
        for line in text.lines() {
            match line.split_once('=') {
                Some(("retina", "Y")) => retina = Some(true),
                Some(("retina", "N")) => retina = Some(false),
                Some(("dpi", value)) => dpi = value.parse().ok(),
                Some(("emulate_modeset", "Y")) => emulate_modeset = Some(Some(true)),
                Some(("emulate_modeset", "N")) => emulate_modeset = Some(Some(false)),
                Some(("emulate_modeset", "default")) => emulate_modeset = Some(None),
                Some(("booted_after", secs)) => booted_after = secs.parse().ok(),
                _ => {}
            }
        }
        Some(Self {
            retina: retina?,
            dpi: dpi?,
            emulate_modeset: emulate_modeset?,
            booted_after: booted_after?,
        })
    }

    fn format(&self) -> String {
        format!(
            "retina={}\ndpi={}\nemulate_modeset={}\nbooted_after={}\n",
            if self.retina { "Y" } else { "N" },
            self.dpi,
            match self.emulate_modeset {
                Some(true) => "Y",
                Some(false) => "N",
                None => "default",
            },
            self.booted_after
        )
    }
}

/// Seconds since the Unix epoch, rounded down.
pub fn now_secs() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map_or(0, |d| d.as_secs())
}

/// `wineserver -k` for the prefix in `WINEPREFIX`: an orderly shutdown that
/// ends every process and saves the registry, `SIGKILL` if that stalls. It
/// returns once the server has exited.
pub fn stop_server(wineserver: &Path) -> io::Result<()> {
    let status = Command::new(wineserver).arg("-k").status()?;
    if !status.success() {
        // It exits non-zero when the server was already gone; the lock wait
        // below is what decides.
        info!("{} -k exited with {status}", wineserver.display());
    }
    Ok(())
}

fn wait_for_lock(base: &Path, prefix: &Path) -> io::Result<ServerLock> {
    let deadline = Instant::now() + EXIT_WAIT;
    loop {
        if let Some(lock) = ServerLock::acquire(base, prefix)? {
            return Ok(lock);
        }
        if Instant::now() >= deadline {
            return Err(io::Error::other(format!(
                "the running wine session did not exit within {} seconds",
                EXIT_WAIT.as_secs()
            )));
        }
        thread::sleep(Duration::from_millis(100));
    }
}

/// The wineserver lock for a prefix, held for as long as the value lives.
///
/// A wineserver takes a write lock on byte 0 of `<server dir>/lock` when it
/// starts and keeps it until it exits (`server/request.c`, `acquire_lock`),
/// so holding that lock means no server is up and none can come up: one that
/// tries exits with status 2 and its client retries with a short back-off.
/// The directory is `/tmp/.wine-<uid>/server-<dev>-<inode>` from the prefix's
/// device and inode, created here the way wine creates it when missing.
pub struct ServerLock {
    /// Open for the lock's sake only: the lock ends when it is dropped.
    _file: fs::File,
}

impl ServerLock {
    /// `Ok(None)` when a wineserver holds the lock.
    fn acquire(base: &Path, prefix: &Path) -> io::Result<Option<Self>> {
        let file = open_lock_file(base, prefix)?;
        Ok(try_write_lock(&file)?.then_some(Self { _file: file }))
    }
}

fn open_lock_file(base: &Path, prefix: &Path) -> io::Result<fs::File> {
    let dir = server_dir(base, prefix)?;
    fs::DirBuilder::new()
        .recursive(true)
        .mode(0o700)
        .create(&dir)?;
    fs::OpenOptions::new()
        .write(true)
        .create(true)
        .truncate(false)
        .mode(0o600)
        .open(dir.join("lock"))
}

fn server_base_dir() -> PathBuf {
    // SAFETY: getuid cannot fail.
    let uid = unsafe { libc::getuid() };
    PathBuf::from(format!("/tmp/.wine-{uid}"))
}

fn server_dir(base: &Path, prefix: &Path) -> io::Result<PathBuf> {
    let meta = fs::metadata(prefix)?;
    Ok(base.join(format!("server-{:x}-{:x}", meta.dev(), meta.ino())))
}

/// The lock's byte range, byte 0, as wine takes it.
const fn lock_range(l_type: libc::c_short) -> libc::flock {
    libc::flock {
        l_start: 0,
        l_len: 1,
        l_pid: 0,
        l_type,
        // SEEK_SET: the range starts at the file's beginning.
        l_whence: 0,
    }
}

/// Try to take wine's lock without waiting. `Ok(true)` when it was free; the
/// lock goes away with `file`.
fn try_write_lock(file: &fs::File) -> io::Result<bool> {
    let mut fl = lock_range(libc::F_WRLCK);
    // SAFETY: fcntl with F_SETLK reads the flock struct and nothing else.
    let rc = unsafe { libc::fcntl(file.as_raw_fd(), libc::F_SETLK, &raw mut fl) };
    if rc == 0 {
        return Ok(true);
    }
    let e = io::Error::last_os_error();
    match e.raw_os_error() {
        Some(libc::EAGAIN | libc::EACCES) => Ok(false),
        _ => Err(e),
    }
}

/// The PID of the wineserver holding the prefix's lock, `None` when none
/// does. This is how `wineserver -k` finds the server it stops.
fn server_pid(base: &Path, prefix: &Path) -> io::Result<Option<i32>> {
    let file = open_lock_file(base, prefix)?;
    let mut fl = lock_range(libc::F_WRLCK);
    // SAFETY: fcntl with F_GETLK reads and fills the flock struct and nothing
    // else.
    let rc = unsafe { libc::fcntl(file.as_raw_fd(), libc::F_GETLK, &raw mut fl) };
    if rc == -1 {
        return Err(io::Error::last_os_error());
    }
    Ok((fl.l_type != libc::F_UNLCK && fl.l_pid > 0).then_some(fl.l_pid))
}

/// When the process started, in seconds since the Unix epoch, if it is a
/// wineserver. `None` when it cannot be read or is some other program, which
/// the caller treats as a session of unknown origin.
fn process_start(pid: i32) -> Option<u64> {
    let mut info = std::mem::MaybeUninit::<libc::proc_bsdinfo>::zeroed();
    let size = i32::try_from(size_of::<libc::proc_bsdinfo>()).ok()?;
    // SAFETY: proc_pidinfo writes at most `size` bytes into the buffer, which
    // is a proc_bsdinfo of exactly that size.
    let written = unsafe {
        libc::proc_pidinfo(
            pid,
            libc::PROC_PIDTBSDINFO,
            0,
            info.as_mut_ptr().cast(),
            size,
        )
    };
    if written != size {
        return None;
    }
    // SAFETY: proc_pidinfo filled the whole struct, and zeroed plain C data
    // is a valid proc_bsdinfo anyway.
    let info = unsafe { info.assume_init() };
    // SAFETY: pbi_comm is a C char array inside the struct; reinterpreting it
    // as bytes of the same length reads nothing outside it.
    let comm: &[u8; libc::MAXCOMLEN] = unsafe { &*(&raw const info.pbi_comm).cast() };
    let name = CStr::from_bytes_until_nul(comm).map_or(&comm[..], CStr::to_bytes);
    (name == b"wineserver").then_some(info.pbi_start_tvsec)
}

#[cfg(test)]
mod tests;

//! The macOS XPC services that ended Wine processes leave behind.
//!
//! Frameworks start helpers for a process, such as Metal's
//! `MTLCompilerService` or `com.apple.ColorSyncXPCAgent`, in a launchd domain
//! of that process. launchd should stop them when the process ends. After a
//! game it often does not: it goes on counting the ended process as a user of
//! the domain. The helpers are idle, but they belong to the app's coalition,
//! the group launchd puts everything into that was started under the app.
//! While one of them runs, Launch Services keeps the app listed as
//! `exited-with-subordinates`, and the Dock shows it as running in the
//! background, with a menu that lacks the items of the Dock tile plug-in. A
//! helper left by any earlier start is enough for that.
//!
//! So the launcher ends them, with `SIGKILL` since they ignore `SIGTERM`: the
//! log pump after the game and its session ([`end_after_game`]), and every
//! start for what a crash, a killed pump or an older version left
//! ([`end_at_start`]). A process is ended only when all of this holds:
//!
//! - launchd names this app's bundle identifier for its coalition. That is so
//!   for what a start through Launch Services started. A start from a
//!   terminal runs in the terminal's coalition, which is left alone, as is
//!   that of any other app.
//! - It is a service from the system volume: a child of launchd, of this
//!   user, whose executable is in an `.xpc` bundle under `/System`.
//! - The process it was started for has ended. That process is in the same
//!   coalition, so this holds once the coalition has no member but such
//!   services. A single live Wine process, a second game or the wineserver
//!   included, protects every helper of its coalition.
//! - macOS names no other process as responsible for it, as it does while the
//!   process that is lives.
//!
//! The processes are listed twice, because a list is no atomic picture: a
//! process started while it is made can be missing from it. A helper is ended
//! only when both lists allow it. The signal goes to an audit token, which
//! holds the pid's version, so the kernel refuses it once the pid belongs to
//! another process.
//!
//! Part of this has no public interface: two flavors of `proc_pidinfo`, and
//! two functions that are looked up at run time, so that a macOS without them
//! still starts the launcher. When any of it fails, nothing is ended and the
//! log says why.

use std::{
    collections::{BTreeMap, HashMap},
    ffi::{CStr, c_char, c_int, c_void},
    fmt, io,
    io::Write as _,
    mem::{self, MaybeUninit},
    os::unix::ffi::OsStrExt as _,
    path::{Component, Path},
    thread,
    time::{Duration, Instant},
};

use log::{info, warn};

/// How long the pump waits for the session to end after the game: the
/// wineserver and Wine's system processes stay for some seconds. A session
/// that takes longer is one another game uses, whose own pump waits for it
/// when that game ends, or one that hangs.
const SESSION_WAIT: Duration = Duration::from_mins(1);

/// How long the pump goes on once it has got SIGTERM, from Force Quit, a
/// logout or a shutdown.
const SIGTERM_WAIT: Duration = Duration::from_secs(5);

/// The pause between two sweeps of the pump.
const SWEEP_INTERVAL: Duration = Duration::from_millis(500);

/// A process as a sweep sees it.
#[derive(Clone, Debug, PartialEq, Eq)]
struct Process {
    pid: libc::pid_t,
    /// The resource coalition it is in.
    coalition: u64,
    /// Set for a system XPC service of this user. `None` for every other
    /// process, and when it could not be told.
    helper: Option<Helper>,
}

/// What a sweep knows about a system XPC service.
#[derive(Clone, Debug, PartialEq, Eq)]
struct Helper {
    /// The kernel's version of the pid, another one for each process that
    /// gets it, and for each exec.
    version: i32,
    /// The process macOS holds responsible for it: itself once the process
    /// that was has ended.
    responsible: libc::pid_t,
    /// The file name of its executable.
    name: String,
}

impl fmt::Display for Process {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let name = self.helper.as_ref().map_or("?", |helper| &helper.name);
        write!(f, "{name} (PID {})", self.pid)
    }
}

/// How the process that sweeps counts in its own coalition.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Sweeper {
    /// It is a launcher that starts, a live process that can have helpers of
    /// its own: its coalition is left out.
    Launcher,
    /// It is the log pump, which starts no helpers: it is not counted.
    Pump,
}

/// What [`choose`] found.
#[derive(Debug, Default, PartialEq, Eq)]
struct Choice {
    /// The helpers whose process has ended.
    leftovers: Vec<Process>,
    /// For the pump: whether there is a live process to wait for, in its own
    /// coalition or in one of the app that holds helpers and has no launcher
    /// or log pump of its own. That is an earlier start whose session this
    /// game went on to use.
    busy: bool,
}

/// The helpers of `processes` that may be ended, by the rules in the module
/// comment. `own` is the pid of the process that sweeps. `system` is asked
/// only about the coalitions that matter. An error when a pump's own
/// coalition is not the app's: it runs only in a start through Launch
/// Services, so launchd's answers are then not what this module expects.
fn choose(
    processes: &[Process],
    own: libc::pid_t,
    sweeper: Sweeper,
    system: &mut impl System,
) -> io::Result<Choice> {
    let mut coalitions: BTreeMap<u64, Vec<&Process>> = BTreeMap::new();
    for process in processes {
        coalitions
            .entry(process.coalition)
            .or_default()
            .push(process);
    }
    let mut choice = Choice::default();
    let mut own_is_app = false;
    for (coalition, mut members) in coalitions {
        let all = members.len();
        members.retain(|process| process.pid != own);
        let is_own = members.len() != all;
        let abandoned = |process: &&Process| {
            process
                .helper
                .as_ref()
                .is_some_and(|helper| helper.responsible == process.pid)
        };
        let all_left = members.iter().all(abandoned);
        // Launchd is asked last, since that is the slow part.
        let matters = match sweeper {
            Sweeper::Launcher => !is_own && all_left,
            Sweeper::Pump => is_own || members.iter().any(|process| process.helper.is_some()),
        };
        if !matters || !system.is_app(coalition) {
            continue;
        }
        own_is_app |= is_own;
        if all_left {
            choice.leftovers.extend(members.into_iter().cloned());
        } else if is_own || !members.iter().any(|p| system.runs_launcher(p.pid)) {
            choice.busy = true;
        }
    }
    if sweeper == Sweeper::Pump && !own_is_app {
        return Err(io::Error::other(
            "launchd does not name this app for the log pump's coalition",
        ));
    }
    Ok(choice)
}

/// What a sweep needs from macOS.
trait System {
    /// Every process that runs.
    fn processes(&mut self) -> io::Result<Vec<Process>>;
    /// Whether launchd names the app's bundle identifier for `coalition`.
    fn is_app(&mut self, coalition: u64) -> bool;
    /// Whether `pid` runs this executable: a launcher, or a log pump.
    fn runs_launcher(&mut self, pid: libc::pid_t) -> bool;
    /// `SIGKILL` the helper. `false` when it has ended by itself.
    fn kill(&mut self, helper: &Process) -> io::Result<bool>;
}

/// What a sweep did.
#[derive(Debug, Default, PartialEq, Eq)]
struct Sweep {
    ended: Vec<Process>,
    /// See [`Choice::busy`].
    busy: bool,
}

/// End the helpers that two looks at the processes both allow to end.
fn sweep(system: &mut impl System, own: libc::pid_t, sweeper: Sweeper) -> io::Result<Sweep> {
    let mut look = || {
        let processes = system.processes()?;
        choose(&processes, own, sweeper, system)
    };
    let first = look()?;
    if first.leftovers.is_empty() {
        return Ok(Sweep {
            ended: Vec::new(),
            busy: first.busy,
        });
    }
    let second = look()?;
    let mut ended = Vec::new();
    for helper in second.leftovers {
        if first.leftovers.contains(&helper) && system.kill(&helper)? {
            ended.push(helper);
        }
    }
    Ok(Sweep {
        ended,
        busy: second.busy,
    })
}

/// Sweep as the log pump until nothing of the app is left but the pump, and
/// tell `report` about the helpers ended. It gives up after
/// [`SESSION_WAIT`], or [`SIGTERM_WAIT`] after `got_sigterm` first says yes;
/// the last sweep comes at the end of that time. `Ok(false)` when there was
/// still a live process to wait for.
fn sweep_until_quiet(
    system: &mut impl System,
    own: libc::pid_t,
    got_sigterm: impl Fn() -> bool,
    clock: &mut impl Clock,
    mut report: impl FnMut(&[Process]),
) -> io::Result<bool> {
    let mut deadline = clock.now() + SESSION_WAIT;
    let mut hurried = false;
    loop {
        let swept = sweep(system, own, Sweeper::Pump)?;
        if !swept.ended.is_empty() {
            report(&swept.ended);
        } else if !swept.busy {
            return Ok(true);
        }
        if !hurried && got_sigterm() {
            hurried = true;
            deadline = deadline.min(clock.now() + SIGTERM_WAIT);
        }
        if clock.now() >= deadline {
            return Ok(!swept.busy);
        }
        clock.sleep(SWEEP_INTERVAL);
    }
}

/// The time as [`sweep_until_quiet`] reads and spends it.
trait Clock {
    fn now(&self) -> Instant;
    fn sleep(&mut self, time: Duration);
}

/// The Mac's own clock.
struct RealClock;

impl Clock for RealClock {
    fn now(&self) -> Instant {
        Instant::now()
    }

    fn sleep(&mut self, time: Duration) {
        thread::sleep(time);
    }
}

/// For the log pump, once the game has exited: end the helpers it left, and
/// those of earlier starts, as soon as the session has ended. Returns when
/// that is done or its time is up, and the pump has to exit then, since it
/// keeps the app listed as running itself. `got_sigterm` tells whether the
/// pump has got SIGTERM. Reports to stderr, which is the log.
pub fn end_after_game(bundle_id: &str, got_sigterm: impl Fn() -> bool) {
    let result = Mac::new(bundle_id).and_then(|mut mac| {
        sweep_until_quiet(&mut mac, own_pid(), got_sigterm, &mut RealClock, |ended| {
            log_line(&format!(
                "ended macOS helpers the game left: {}",
                list(ended)
            ));
        })
    });
    match result {
        Ok(true) => {}
        Ok(false) => log_line(
            "macOS helpers of the game may be left: gave up waiting for processes of the app \
             that still run",
        ),
        Err(e) => log_line(&format!("macOS helpers of the game may be left: {e}")),
    }
}

/// For a launcher that starts: one sweep for the helpers of earlier starts.
/// Every failure is logged and the launch goes on.
pub fn end_at_start(bundle_id: &str) {
    let swept =
        Mac::new(bundle_id).and_then(|mut mac| sweep(&mut mac, own_pid(), Sweeper::Launcher));
    match swept {
        Ok(Sweep { ended, .. }) if ended.is_empty() => {}
        Ok(Sweep { ended, .. }) => {
            info!(
                "ended macOS helpers an earlier start left: {}",
                list(&ended)
            );
        }
        Err(e) => warn!("macOS helpers of earlier starts may be left: {e}"),
    }
}

/// The helpers for a line of the log.
fn list(helpers: &[Process]) -> String {
    let names: Vec<String> = helpers.iter().map(ToString::to_string).collect();
    names.join(", ")
}

/// Write one line to the pump's log. At the end of the file, wherever that
/// is by now: the next launch can have truncated it, and a write at the old
/// position would leave a hole. The pump is the only process with this open
/// file, so the flag changes nothing for others.
pub fn log_line(line: &str) {
    // SAFETY: fcntl on a standard descriptor, reading and setting its flags.
    unsafe {
        let flags = libc::fcntl(libc::STDERR_FILENO, libc::F_GETFL);
        if flags >= 0 {
            libc::fcntl(libc::STDERR_FILENO, libc::F_SETFL, flags | libc::O_APPEND);
        }
    }
    // Nobody is left to tell when the log takes no more.
    writeln!(io::stderr(), "gamelauncher: {line}").ok();
}

fn own_pid() -> libc::pid_t {
    // SAFETY: getpid cannot fail.
    unsafe { libc::getpid() }
}

/// `proc_pidinfo` flavor for [`UniqueInfo`], absent from the SDK's
/// `sys/proc_info.h`, as is the next one.
const PROC_PIDUNIQIDENTIFIERINFO: c_int = 17;

/// `proc_pidinfo` flavor for [`CoalitionInfo`].
const PROC_PIDCOALITIONINFO: c_int = 20;

/// The kernel's `proc_uniqidentifierinfo`.
#[repr(C)]
struct UniqueInfo {
    uuid: [u8; 16],
    unique_id: u64,
    parent_unique_id: u64,
    /// The pid's version, as an audit token holds it.
    version: i32,
    original_parent_version: i32,
    reserved: [u64; 2],
}

/// The kernel's `proc_pidcoalitioninfo`.
#[repr(C)]
struct CoalitionInfo {
    /// By type: the resource coalition, then the jetsam coalition.
    ids: [u64; 2],
    reserved: [u64; 3],
}

/// `audit_token_t`.
#[repr(C)]
struct AuditToken {
    values: [u32; 8],
}

impl AuditToken {
    /// A token with what `proc_signal_with_audittoken` looks at, the pid
    /// and its version.
    const fn new(pid: libc::pid_t, version: i32) -> Self {
        let mut values = [0; 8];
        values[5] = pid.cast_unsigned();
        values[7] = version.cast_unsigned();
        Self { values }
    }
}

unsafe extern "C" {
    /// `libproc.h`: 0, or the error number.
    fn proc_signal_with_audittoken(token: *mut AuditToken, signal: c_int) -> c_int;

    // `xpc/xpc.h`.
    static _xpc_type_dictionary: u8;
    fn xpc_get_type(object: *mut c_void) -> *const u8;
    fn xpc_dictionary_get_string(object: *mut c_void, key: *const c_char) -> *const c_char;
    fn xpc_release(object: *mut c_void);
}

/// `pid_t responsibility_get_pid_responsible_for_pid(pid_t)`.
type ResponsibleFor = unsafe extern "C" fn(libc::pid_t) -> libc::pid_t;

/// `xpc_object_t xpc_coalition_copy_info(uint64_t)`: launchd's dictionary
/// about a coalition, null for one it does not know.
type CoalitionCopyInfo = unsafe extern "C" fn(u64) -> *mut c_void;

/// The running system.
struct Mac<'a> {
    bundle_id: &'a str,
    /// What launchd said about each coalition asked about. An id is not used
    /// again until the Mac restarts.
    asked: HashMap<u64, bool>,
    /// The path of this executable, `None` when it cannot be read, which then
    /// matches no process.
    executable: Option<Vec<u8>>,
    uid: libc::uid_t,
    responsible_for: ResponsibleFor,
    coalition_copy_info: CoalitionCopyInfo,
}

impl<'a> Mac<'a> {
    fn new(bundle_id: &'a str) -> io::Result<Self> {
        let responsible_for = symbol(c"responsibility_get_pid_responsible_for_pid")?;
        let coalition_copy_info = symbol(c"xpc_coalition_copy_info")?;
        Ok(Self {
            bundle_id,
            asked: HashMap::new(),
            executable: pid_path(own_pid()),
            // SAFETY: getuid cannot fail.
            uid: unsafe { libc::getuid() },
            // SAFETY: the function of that name, with the signature the type
            // documents.
            responsible_for: unsafe {
                mem::transmute::<*mut c_void, ResponsibleFor>(responsible_for)
            },
            // SAFETY: as above.
            coalition_copy_info: unsafe {
                mem::transmute::<*mut c_void, CoalitionCopyInfo>(coalition_copy_info)
            },
        })
    }

    /// The helper `pid` is, or `None` for any other process and for one that
    /// cannot be read, which then counts as live and protects its coalition.
    fn helper(&self, pid: libc::pid_t) -> Option<Helper> {
        let info: libc::proc_bsdinfo = pid_info(pid, libc::PROC_PIDTBSDINFO).ok()??;
        if info.pbi_uid != self.uid || info.pbi_ppid != 1 {
            return None;
        }
        let version = pid_version(pid)?;
        let name = system_service_name(Path::new(std::ffi::OsStr::from_bytes(&pid_path(pid)?)))?;
        // SAFETY: takes a pid and touches no memory of this process.
        let responsible = unsafe { (self.responsible_for)(pid) };
        // Read again, so all of the above is about one process.
        (pid_version(pid)? == version).then_some(Helper {
            version,
            responsible,
            name,
        })
    }

    /// The bundle identifier launchd has for a coalition, compared with the
    /// app's.
    fn ask_launchd(&self, coalition: u64) -> bool {
        // SAFETY: the object returned is this function's to release, and is
        // used only when it is a dictionary; the string lives as long as the
        // dictionary and is only compared before the release.
        unsafe {
            let info = (self.coalition_copy_info)(coalition);
            if info.is_null() {
                return false;
            }
            let is_dictionary = xpc_get_type(info) == &raw const _xpc_type_dictionary;
            let id = if is_dictionary {
                xpc_dictionary_get_string(info, c"bundle_identifier".as_ptr())
            } else {
                std::ptr::null()
            };
            let same = !id.is_null() && CStr::from_ptr(id).to_bytes() == self.bundle_id.as_bytes();
            xpc_release(info);
            same
        }
    }
}

impl System for Mac<'_> {
    fn processes(&mut self) -> io::Result<Vec<Process>> {
        let mut processes = Vec::new();
        for pid in all_pids()? {
            // An error other than an ended process ends the sweep: a process
            // left out here could be the live one that protects a helper.
            let Some(info) = pid_info::<CoalitionInfo>(pid, PROC_PIDCOALITIONINFO)? else {
                continue;
            };
            processes.push(Process {
                pid,
                coalition: info.ids[0],
                helper: self.helper(pid),
            });
        }
        Ok(processes)
    }

    fn is_app(&mut self, coalition: u64) -> bool {
        if let Some(&known) = self.asked.get(&coalition) {
            return known;
        }
        let is_app = self.ask_launchd(coalition);
        self.asked.insert(coalition, is_app);
        is_app
    }

    fn runs_launcher(&mut self, pid: libc::pid_t) -> bool {
        self.executable.is_some() && pid_path(pid) == self.executable
    }

    fn kill(&mut self, process: &Process) -> io::Result<bool> {
        let Some(helper) = &process.helper else {
            return Ok(false);
        };
        let mut token = AuditToken::new(process.pid, helper.version);
        // SAFETY: reads the token, which lives on this stack.
        match unsafe { proc_signal_with_audittoken(&raw mut token, libc::SIGKILL) } {
            0 => Ok(true),
            libc::ESRCH => Ok(false),
            e => Err(io::Error::other(format!(
                "cannot end {process}: {}",
                io::Error::from_raw_os_error(e)
            ))),
        }
    }
}

/// Look a function up that no SDK declares.
fn symbol(name: &CStr) -> io::Result<*mut c_void> {
    // SAFETY: a search for a NUL-terminated name in what is loaded already.
    let address = unsafe { libc::dlsym(libc::RTLD_DEFAULT, name.as_ptr()) };
    if address.is_null() {
        return Err(io::Error::other(format!(
            "this macOS has no {}",
            name.to_string_lossy()
        )));
    }
    Ok(address)
}

/// The pids of all processes.
fn all_pids() -> io::Result<Vec<libc::pid_t>> {
    // SAFETY: with no buffer it only returns how many there are.
    let count = unsafe { libc::proc_listallpids(std::ptr::null_mut(), 0) };
    let mut room = usize::try_from(count)
        .ok()
        .filter(|&count| count > 0)
        .ok_or_else(|| last_error("cannot count the processes"))?;
    loop {
        // Processes started since the count need room too. A list that fills
        // the buffer may be cut off, and is made again with more.
        room = room.saturating_mul(2);
        let mut pids: Vec<libc::pid_t> = vec![0; room];
        let size = c_int::try_from(mem::size_of_val(pids.as_slice())).map_err(io::Error::other)?;
        // SAFETY: fills at most `size` bytes of `pids`, which has that many.
        let count = unsafe { libc::proc_listallpids(pids.as_mut_ptr().cast(), size) };
        match usize::try_from(count) {
            Ok(count) if count > 0 && count < room => {
                pids.truncate(count);
                return Ok(pids);
            }
            Ok(count) if count > 0 => {}
            _ => return Err(last_error("cannot list the processes")),
        }
    }
}

/// `proc_pidinfo` for a flavor that fills one `T`, which has to be plain C
/// data. `Ok(None)` when the process has ended.
fn pid_info<T>(pid: libc::pid_t, flavor: c_int) -> io::Result<Option<T>> {
    let mut info = MaybeUninit::<T>::zeroed();
    let size = c_int::try_from(size_of::<T>()).map_err(io::Error::other)?;
    // SAFETY: writes at most `size` bytes into the buffer, which is a `T` of
    // that size.
    let written = unsafe { libc::proc_pidinfo(pid, flavor, 0, info.as_mut_ptr().cast(), size) };
    if written == size {
        // SAFETY: filled whole, and any bytes are a valid value of the plain
        // C data `T` is.
        return Ok(Some(unsafe { info.assume_init() }));
    }
    if written <= 0 && io::Error::last_os_error().raw_os_error() == Some(libc::ESRCH) {
        return Ok(None);
    }
    Err(last_error(&format!(
        "proc_pidinfo flavor {flavor} of PID {pid} gave {written} of {size} bytes"
    )))
}

fn pid_version(pid: libc::pid_t) -> Option<i32> {
    pid_info::<UniqueInfo>(pid, PROC_PIDUNIQIDENTIFIERINFO)
        .ok()?
        .map(|info| info.version)
}

/// The path of the executable `pid` runs.
fn pid_path(pid: libc::pid_t) -> Option<Vec<u8>> {
    let size = u32::try_from(libc::PROC_PIDPATHINFO_MAXSIZE).ok()?;
    let mut path = vec![0; usize::try_from(size).ok()?];
    // SAFETY: writes at most `size` bytes into `path`, which has that many.
    let length = unsafe { libc::proc_pidpath(pid, path.as_mut_ptr().cast(), size) };
    let length = usize::try_from(length).ok().filter(|&length| length > 0)?;
    path.truncate(length);
    Some(path)
}

/// The file name of `executable` when it is the program of an XPC service
/// that macOS brings, such as
/// `/System/Library/<framework>/XPCServices/<name>.xpc/Contents/MacOS/<name>`.
/// `/System` is protected, except for the volumes mounted below it, the
/// user's data among them.
fn system_service_name(executable: &Path) -> Option<String> {
    let system = executable.strip_prefix("/System").ok()?;
    if system.components().next() == Some(Component::Normal("Volumes".as_ref())) {
        return None;
    }
    let contents = executable
        .parent()
        .filter(|dir| dir.ends_with("Contents/MacOS"))?
        .parent()?;
    let service = contents.parent()?;
    if service.extension()? != "xpc" {
        return None;
    }
    Some(executable.file_name()?.to_string_lossy().into_owned())
}

/// `what` failed, with the last error of the system.
fn last_error(what: &str) -> io::Error {
    let e = io::Error::last_os_error();
    io::Error::new(e.kind(), format!("{what}: {e}"))
}

#[cfg(test)]
mod tests;

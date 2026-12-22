//! Runs one Wine process tree under a watchdog and collects its output.
//!
//! [`run_tree`] starts the process in a process group of its own, with
//! stdout and stderr on two pipes. Every process of the tree inherits
//! both, so the test's stdout holds the lines of `include/wine/test.h` of
//! the test process and its children in the order they were written,
//! which the output parser reads ([`Finished::stdout`]); Wine's debug
//! channels, `compatdb:` and the Vulkan loader write to stderr, and a line
//! a thread writes there cannot split a check line the test writes to
//! stdout in several writes. [`Finished::output`] merges the two by lines
//! for the raw log. The watching loop reads both pipes itself, with
//! `poll`, between its looks at the root process, the time since the last
//! output on either pipe and the total time, and the interrupt flag; no
//! thread stands between the pipes and the output.
//!
//! Wine starts helper processes (`explorer.exe /desktop`, a wineserver)
//! that inherit the pipes and put themselves in process groups of their
//! own, so the end of a pipe may never come. Once the root has exited its
//! group is killed, and then everything the root and the group wrote is in
//! the pipes: they are read until both are empty or ended, without waiting
//! for a quiet gap. Their ends are then awaited for [`DRAIN_QUIET`] while
//! members of the group die, and [`DRAIN_CAP`] bounds a holder that keeps
//! writing. A pipe still open after that is handed to a thread that reads
//! and discards until its end, so a helper's later writes go on succeeding
//! as they do when a game runs, instead of failing on a closed pipe; the
//! thread ends with the last holder, at the latest when the session ends.
//!
//! [`run_step`] runs a step of the session (boot, `reg add`, `wineserver`)
//! with its output in a log file, which no helper can hold open.
//!
//! Limits:
//!
//! - A process of a test that left the process group (`setsid`, `setpgid`)
//!   survives the group kill and runs on into later keys; only a stall or
//!   a key that was not reached restarts the session, which ends it.
//! - Output of a helper outside the group that keeps writing resets the
//!   idle limit, so a hang under such a helper is caught by the total
//!   limit only.
//! - In [`Finished::output`], lines of stdout and stderr that were
//!   complete in the same look at the pipes are in the order stdout,
//!   stderr, whatever order they were written in.

use std::{
    collections::BTreeMap,
    ffi::OsString,
    fmt::{self, Write as _},
    fs::{self, File},
    io::{self, PipeReader, PipeWriter, Read as _},
    os::{
        fd::{AsFd as _, FromRawFd as _, OwnedFd},
        unix::process::{CommandExt as _, ExitStatusExt as _},
    },
    path::{Path, PathBuf},
    process::{Child, Command, ExitStatus, Stdio},
    sync::atomic::{AtomicBool, Ordering},
    thread,
    time::{Duration, Instant, SystemTime},
};

use nix::{
    libc::{self, c_int},
    poll::{PollFd, PollFlags, PollTimeout, poll},
    sys::signal::{Signal, killpg},
    unistd::Pid,
};

use crate::{output::Ending, procs};

unsafe extern "C" {
    /// `pipe2(2)`, in macOS since 27.0; neither std nor libc binds it there.
    fn pipe2(fds: *mut c_int, flags: c_int) -> c_int;
}

/// A pipe whose ends are close-on-exec from its creation, so that no child
/// another thread starts holds it open. [`io::pipe`] sets the flag in a
/// second call on macOS.
fn pipe() -> io::Result<(PipeReader, PipeWriter)> {
    let mut fds = [0; 2];
    // SAFETY: `fds` has room for the two descriptors pipe2 writes.
    if unsafe { pipe2(fds.as_mut_ptr(), libc::O_CLOEXEC) } != 0 {
        return Err(io::Error::last_os_error());
    }
    // SAFETY: pipe2 succeeded, so both are open and nothing else owns them.
    let [reader, writer] = fds.map(|fd| unsafe { OwnedFd::from_raw_fd(fd) });
    Ok((reader.into(), writer.into()))
}

/// How often the loops look at the root process and the flag.
const POLL: Duration = Duration::from_millis(50);

/// How often the watching loop looks at the files of the directory a tree
/// writes its output into ([`run_tree`]'s `written`).
const SCAN: Duration = Duration::from_millis(250);

/// Once the pipes are empty after the root exited, how long their ends
/// are awaited from members of the killed group that are still dying.
pub const DRAIN_QUIET: Duration = Duration::from_millis(200);

/// After the root exited, the pipes are read for at most this long.
pub const DRAIN_CAP: Duration = Duration::from_secs(2);

/// How long the samples of a stalled test may take together.
const SAMPLE_BUDGET: Duration = Duration::from_secs(60);

/// How long `sample` watches a process.
const SAMPLE_SECONDS: &str = "2";

/// The size of one read from a pipe.
const CHUNK: usize = 1 << 16;

/// The index of the stdout pipe in [`Capture::streams`].
const STDOUT: usize = 0;

/// The watchdog's limits for one process tree.
#[derive(Clone, Copy)]
pub struct Limits {
    /// No output for this long is a stall.
    pub idle: Duration,
    /// Running for longer than this is a stall.
    pub total: Duration,
}

/// What to run: the program, its arguments, its whole environment and its
/// working directory.
pub struct Spec<'a> {
    pub program: &'a Path,
    pub args: &'a [OsString],
    pub env: &'a [(OsString, OsString)],
    pub cwd: &'a Path,
}

impl Spec<'_> {
    /// The command, in a process group of its own, with no input.
    fn command(&self) -> Command {
        let mut command = Command::new(self.program);
        command
            .args(self.args)
            .env_clear()
            .envs(self.env.iter().cloned())
            .current_dir(self.cwd)
            .stdin(Stdio::null())
            .process_group(0);
        command
    }
}

/// How a stalled tree is sampled before it is killed.
pub struct Sampler {
    /// The `sample` tool; nothing is sampled when it does not exist.
    pub tool: PathBuf,
    /// Where the samples go.
    pub dir: PathBuf,
    /// The samples are `<stem>.sample.txt` and
    /// `<stem>.wineserver-sample.txt`.
    pub stem: String,
    /// The wineserver executable and the prefix whose server to sample as
    /// well.
    pub wineserver: Option<(PathBuf, PathBuf)>,
}

/// The files a tree writes its output into besides its pipes, as a test
/// runner that writes each test's output into a log of its own does.
pub struct Written<'a> {
    /// The directory of the files. A change to any file in it counts as
    /// output.
    pub dir: &'a Path,
    /// How long the tree may write a file: from the first look that finds
    /// it changed since the tree started to a look that finds it changed
    /// again; `None` for a file without a limit.
    pub longest: &'a dyn Fn(&Path) -> Option<Duration>,
}

/// Which limit a stall hit.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Stall {
    Idle,
    Total,
    /// A file of [`Written`] was the one written past its limit.
    File,
}

/// A process tree that ran to its end or was killed for a stall.
pub struct Finished {
    /// stdout and stderr merged by lines, for the raw log: each line in the
    /// order it was complete, so a line of one never splits a line of the
    /// other.
    pub output: Vec<u8>,
    /// stdout alone, as the tree wrote it.
    pub stdout: Vec<u8>,
    pub ending: Ending,
    /// The limit the tree hit, for [`Ending::Stalled`].
    pub stall: Option<Stall>,
    /// From the start to the end of the root process.
    pub elapsed: Duration,
    /// Whether both pipes reached their end; `false` when a process
    /// outside the group still held one after the drain.
    pub pipe_closed: bool,
    /// The samples taken before a stall's kill.
    pub samples: Vec<PathBuf>,
    /// The file of [`Written`] written past its limit, for [`Stall::File`].
    pub over: Option<PathBuf>,
}

impl Finished {
    /// The lines that say how the tree ended, for the end of its raw log.
    #[must_use]
    pub fn trailer(&self, limits: &Limits) -> String {
        let seconds = self.elapsed.as_secs_f64();
        let mut text = match (self.ending, self.stall) {
            (Ending::Exited(code), _) => {
                format!("[conformance] exited with code {code} after {seconds:.1} s\n")
            }
            (Ending::Signaled(signal), _) => {
                format!("[conformance] killed by signal {signal} after {seconds:.1} s\n")
            }
            (Ending::Stalled, Some(Stall::Total)) => format!(
                "[conformance] stall: still running after {} s; the process group was killed\n",
                limits.total.as_secs()
            ),
            (Ending::Stalled, Some(Stall::File)) => format!(
                "[conformance] stall: {} was written past its limit; the process group was \
                 killed after {seconds:.1} s\n",
                self.over
                    .as_deref()
                    .map_or_else(|| String::from("a file"), |over| over.display().to_string())
            ),
            (Ending::Stalled, _) => format!(
                "[conformance] stall: no output for {} s; the process group was killed after \
                 {seconds:.1} s\n",
                limits.idle.as_secs()
            ),
        };
        if !self.samples.is_empty() {
            let samples: Vec<String> = self
                .samples
                .iter()
                .map(|path| path.display().to_string())
                .collect();
            let _ = writeln!(text, "[conformance] samples: {}", samples.join(", "));
        }
        if !self.pipe_closed {
            text.push_str(
                "[conformance] a process outside the test's process group still held an output \
                 pipe after the test ended; what it wrote later is not in this log\n",
            );
        }
        text
    }
}

/// Why [`run_tree`] or [`run_step`] gave no result.
#[derive(Debug)]
pub enum Error {
    /// The program could not be started.
    Spawn(io::Error),
    /// The root process could not be waited for, or a pipe not read; the
    /// process group was killed.
    Wait(io::Error),
    /// A step ran past its limit and was killed.
    TimedOut(Duration),
    /// The interrupt flag was set; the process group was killed.
    Interrupted,
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Spawn(e) => write!(f, "cannot be started: {e}"),
            Self::Wait(e) => write!(f, "cannot be waited for: {e}"),
            Self::TimedOut(limit) => {
                write!(
                    f,
                    "was still running after {} s and was killed",
                    limit.as_secs()
                )
            }
            Self::Interrupted => f.write_str("was interrupted"),
        }
    }
}

/// What one look at the pipes found.
enum Read {
    /// Bytes from at least one pipe, taken into the capture.
    Data,
    /// Nothing within the wait: the open pipes are empty, or one of them
    /// ended.
    Empty,
    /// The end of both pipes: every write end of each is closed.
    End,
}

/// One pipe of [`Capture`].
struct Stream {
    /// The read end; `None` once the pipe ended.
    reader: Option<PipeReader>,
    /// What came after its last newline, not yet in [`Capture::merged`].
    partial: Vec<u8>,
    /// The number of the read that started `partial`.
    since: u64,
}

/// The stdout and stderr pipes of a tree and what was read from them.
///
/// Each complete line of either pipe goes into `merged` once its newline
/// arrives, so a line written in several writes stays whole even when the
/// other pipe completed lines in between: those come before it. Lines of
/// the two pipes that arrive in the same look keep the order stdout,
/// stderr; within one pipe the order is the order of the writes.
struct Capture {
    /// stdout at [`STDOUT`], then stderr.
    streams: [Stream; 2],
    /// The reads so far, which number them for [`Stream::since`].
    reads: u64,
    merged: Vec<u8>,
    stdout: Vec<u8>,
}

impl Capture {
    fn new(stdout: PipeReader, stderr: PipeReader) -> Self {
        let stream = |reader| Stream {
            reader: Some(reader),
            partial: Vec::new(),
            since: 0,
        };
        Self {
            streams: [stream(stdout), stream(stderr)],
            reads: 0,
            merged: Vec::new(),
            stdout: Vec::new(),
        }
    }

    /// Wait up to `wait` for an open pipe to be readable, then read once
    /// from each that is.
    fn read(&mut self, wait: Duration, buffer: &mut [u8]) -> io::Result<Read> {
        let ready: Vec<usize> = {
            let (indices, mut fds): (Vec<usize>, Vec<PollFd<'_>>) = self
                .streams
                .iter()
                .enumerate()
                .filter_map(|(index, stream)| {
                    let reader = stream.reader.as_ref()?;
                    Some((index, PollFd::new(reader.as_fd(), PollFlags::POLLIN)))
                })
                .unzip();
            if fds.is_empty() {
                return Ok(Read::End);
            }
            match poll(
                &mut fds,
                PollTimeout::try_from(wait).unwrap_or(PollTimeout::MAX),
            ) {
                Ok(0) | Err(nix::errno::Errno::EINTR) => return Ok(Read::Empty),
                Ok(_) => {}
                Err(e) => return Err(io::Error::from(e)),
            }
            indices
                .into_iter()
                .zip(&fds)
                .filter(|(_, fd)| fd.revents().is_some_and(|events| !events.is_empty()))
                .map(|(index, _)| index)
                .collect()
        };
        let mut data = false;
        for index in ready {
            let Some(reader) = self.streams[index].reader.as_mut() else {
                continue;
            };
            match reader.read(buffer) {
                Ok(0) => self.streams[index].reader = None,
                Ok(read) => {
                    self.take(index, &buffer[..read]);
                    data = true;
                }
                Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
                Err(e) => return Err(e),
            }
        }
        Ok(if data {
            Read::Data
        } else if self.is_ended() {
            Read::End
        } else {
            Read::Empty
        })
    }

    /// Whether both pipes ended.
    fn is_ended(&self) -> bool {
        self.streams.iter().all(|stream| stream.reader.is_none())
    }

    /// Take `bytes` read from the pipe at `index`: into `stdout` for
    /// stdout, and the lines they complete into `merged`.
    fn take(&mut self, index: usize, bytes: &[u8]) {
        if index == STDOUT {
            self.stdout.extend_from_slice(bytes);
        }
        let read = self.reads;
        self.reads += 1;
        let stream = &mut self.streams[index];
        let lines = bytes
            .iter()
            .rposition(|&b| b == b'\n')
            .map_or(0, |at| at + 1);
        let (complete, rest) = bytes.split_at(lines);
        if !complete.is_empty() {
            self.merged.append(&mut stream.partial);
            self.merged.extend_from_slice(complete);
        }
        if stream.partial.is_empty() && !rest.is_empty() {
            stream.since = read;
        }
        stream.partial.extend_from_slice(rest);
    }

    /// The merged lines with the unfinished lines at their end, in the
    /// order they started, each but the last followed by a newline; stdout;
    /// and the pipes that did not end.
    fn finish(self) -> (Vec<u8>, Vec<u8>, Vec<PipeReader>) {
        let Self {
            streams,
            mut merged,
            stdout,
            ..
        } = self;
        let mut partials: Vec<(u64, Vec<u8>)> = Vec::new();
        let mut open = Vec::new();
        for stream in streams {
            if !stream.partial.is_empty() {
                partials.push((stream.since, stream.partial));
            }
            open.extend(stream.reader);
        }
        partials.sort_by_key(|(since, _)| *since);
        for (index, (_, partial)) in partials.iter().enumerate() {
            if index > 0 {
                merged.push(b'\n');
            }
            merged.extend_from_slice(partial);
        }
        (merged, stdout, open)
    }
}

/// Run `spec` as a process tree under the watchdog `limits`.
///
/// A tree that prints nothing for `limits.idle`, or runs longer than
/// `limits.total`, is sampled with `sampler` and its group killed; it
/// ends as [`Ending::Stalled`]. For a tree that writes the output of its
/// tests into files and prints little itself, a change to a file of
/// `written` counts as output, and one file written past its limit is a
/// stall too. The group is killed after the root exits too, for the
/// processes it left behind, and on every error after the spawn. The flag
/// `stop` is read every 50 ms, also while the tree is sampled; once it is
/// set the group is killed and the result is [`Error::Interrupted`].
///
/// # Errors
///
/// Returns [`Error::Spawn`], [`Error::Wait`] or [`Error::Interrupted`].
pub fn run_tree(
    spec: &Spec<'_>,
    limits: &Limits,
    sampler: Option<&Sampler>,
    written: Option<&Written<'_>>,
    stop: &AtomicBool,
) -> Result<Finished, Error> {
    let (out_reader, out_writer) = pipe().map_err(Error::Spawn)?;
    let (error_reader, error_writer) = pipe().map_err(Error::Spawn)?;
    let mut command = spec.command();
    command.stdout(out_writer).stderr(error_writer);
    let spawned = command.spawn();
    // The command holds the write ends until it is dropped, and a pipe
    // ends only once every write end is closed.
    drop(command);
    let mut child = spawned.map_err(Error::Spawn)?;
    let mut capture = Capture::new(out_reader, error_reader);
    let result = watch(&mut child, &mut capture, limits, sampler, written, stop);
    kill_group(&child);
    let (status, stall, elapsed, taken, over) = match result {
        Ok(watched) => watched,
        Err(e) => {
            let _ = child.wait();
            return Err(e);
        }
    };
    let ending = if let Some(status) = status {
        ending(status)
    } else {
        child.wait().map_err(Error::Wait)?;
        Ending::Stalled
    };
    let closed = drain(&mut capture);
    let (output, stdout, open) = capture.finish();
    if !closed {
        for reader in open {
            discard_until_end(reader);
        }
    }
    Ok(Finished {
        output,
        stdout,
        ending,
        stall,
        elapsed,
        pipe_closed: closed,
        samples: taken,
        over,
    })
}

/// What [`watch`] saw: the root's exit status (none for a stall), the
/// stall, the run time, the samples and the file written past its limit.
type Watched = (
    Option<ExitStatus>,
    Option<Stall>,
    Duration,
    Vec<PathBuf>,
    Option<PathBuf>,
);

/// Read the pipes into `capture` until the root exits or the watchdog
/// fires, and sample a stalled tree. The caller kills the group.
///
/// A change to a file of `written` resets the idle limit as output does,
/// and a file written past its limit ([`Written::longest`]) is a stall;
/// the files are looked at every [`SCAN`].
fn watch(
    child: &mut Child,
    capture: &mut Capture,
    limits: &Limits,
    sampler: Option<&Sampler>,
    written: Option<&Written<'_>>,
    stop: &AtomicBool,
) -> Result<Watched, Error> {
    let start = Instant::now();
    let mut last_output = start;
    let mut scanned = start;
    let mut files = written.map(|written| Files::new(written, start));
    let mut over = None;
    let mut ended = false;
    let mut buffer = vec![0u8; CHUNK];
    let (status, stall) = loop {
        if stop.load(Ordering::SeqCst) {
            return Err(Error::Interrupted);
        }
        if let Some(status) = child.try_wait().map_err(Error::Wait)? {
            break (Some(status), None);
        }
        let now = Instant::now();
        if let Some(files) = &mut files
            && now.duration_since(scanned) >= SCAN
        {
            scanned = now;
            let seen = files.look(now);
            if seen.changed {
                last_output = now;
            }
            if seen.over.is_some() {
                over = seen.over;
                break (None, Some(Stall::File));
            }
        }
        if now.duration_since(last_output) >= limits.idle {
            break (None, Some(Stall::Idle));
        }
        if now.duration_since(start) >= limits.total {
            break (None, Some(Stall::Total));
        }
        if ended {
            thread::sleep(POLL);
            continue;
        }
        match capture.read(POLL, &mut buffer).map_err(Error::Wait)? {
            Read::Data => last_output = Instant::now(),
            Read::Empty => {}
            Read::End => ended = true,
        }
    };
    let elapsed = start.elapsed();
    let taken = match (stall, sampler) {
        (Some(_), Some(sampler)) => sample(child.id(), sampler, stop),
        _ => Vec::new(),
    };
    if stop.load(Ordering::SeqCst) {
        return Err(Error::Interrupted);
    }
    Ok((status, stall, elapsed, taken, over))
}

/// The files of a [`Written`] as [`watch`] saw them.
struct Files<'w, 'a> {
    written: &'w Written<'a>,
    /// When the tree started: a file changed before is not its.
    since: SystemTime,
    /// When a file last changed; `None` for a directory without files or
    /// one that cannot be read.
    changed: Option<SystemTime>,
    /// Each file with a limit that changed since the start: when it last
    /// changed, the look that first found it changed, and its limit.
    tracked: BTreeMap<PathBuf, (SystemTime, Instant, Duration)>,
}

/// What a look at the files of a [`Written`] found.
struct Seen {
    /// Whether a file changed since the look before.
    changed: bool,
    /// A file that changed again past its limit.
    over: Option<PathBuf>,
}

impl<'w, 'a> Files<'w, 'a> {
    /// The files of `written` of a tree that started at `start`, now.
    fn new(written: &'w Written<'a>, start: Instant) -> Self {
        let mut files = Self {
            written,
            since: SystemTime::now(),
            changed: None,
            tracked: BTreeMap::new(),
        };
        files.look(start);
        files
    }

    /// Look at the files at `now`.
    fn look(&mut self, now: Instant) -> Seen {
        let mut seen = Seen {
            changed: false,
            over: None,
        };
        for entry in fs::read_dir(self.written.dir)
            .into_iter()
            .flatten()
            .flatten()
        {
            let Ok(modified) = entry.metadata().and_then(|meta| meta.modified()) else {
                continue;
            };
            if self.changed < Some(modified) {
                self.changed = Some(modified);
                seen.changed = true;
            }
            if modified < self.since {
                continue;
            }
            let path = entry.path();
            if let Some((last, first, limit)) = self.tracked.get_mut(&path) {
                if modified > *last {
                    *last = modified;
                    if now.duration_since(*first) >= *limit {
                        seen.over = Some(path);
                    }
                }
            } else if let Some(limit) = (self.written.longest)(&path) {
                self.tracked.insert(path, (modified, now, limit));
            }
        }
        seen
    }
}

/// Read what is left in the pipes after the root exited and its group was
/// killed. Whether both pipes ended.
///
/// Everything the root and its group wrote is in the pipes by then, so
/// they are read without waiting until both are empty or ended. Then their
/// ends are awaited for [`DRAIN_QUIET`] after the last byte, for members of
/// the group that are still dying; [`DRAIN_CAP`] bounds both for a holder
/// that keeps writing.
fn drain(capture: &mut Capture) -> bool {
    drain_within(capture, DRAIN_QUIET, DRAIN_CAP)
}

/// [`drain`] with `quiet` for [`DRAIN_QUIET`] and `cap` for [`DRAIN_CAP`],
/// so a test can make the limit it does not test long enough that a slow
/// thread of the test cannot reach it.
fn drain_within(capture: &mut Capture, quiet: Duration, cap: Duration) -> bool {
    let cap = Instant::now() + cap;
    let mut buffer = vec![0u8; CHUNK];
    loop {
        match capture.read(Duration::ZERO, &mut buffer) {
            Ok(Read::Data) if Instant::now() < cap => {}
            Ok(Read::Data) => return false,
            Ok(Read::Empty) => break,
            Ok(Read::End) | Err(_) => return true,
        }
    }
    let mut last = Instant::now();
    loop {
        let wait = (last + quiet)
            .min(cap)
            .saturating_duration_since(Instant::now());
        if wait.is_zero() {
            return false;
        }
        // `poll` takes whole milliseconds, so an empty look can come back
        // before `wait` passed; the next turn checks the time again.
        match capture.read(wait, &mut buffer) {
            Ok(Read::Data) => last = Instant::now(),
            Ok(Read::Empty) => {}
            Ok(Read::End) | Err(_) => return true,
        }
    }
}

/// Read and discard `reader` on a thread until the pipe ends, so its
/// holders can go on writing.
fn discard_until_end(mut reader: PipeReader) {
    thread::spawn(move || {
        let mut buffer = vec![0u8; CHUNK];
        loop {
            match reader.read(&mut buffer) {
                Ok(0) => return,
                Err(e) if e.kind() != io::ErrorKind::Interrupted => return,
                _ => {}
            }
        }
    });
}

/// Run one step of the session with its stdout and stderr appended to
/// `log`, for at most `limit`.
///
/// # Errors
///
/// Returns [`Error::Spawn`], [`Error::Wait`], [`Error::TimedOut`] when the
/// step ran past `limit`, or [`Error::Interrupted`]; the step's group is
/// killed on each but the first.
pub fn run_step(
    spec: &Spec<'_>,
    log: &File,
    limit: Duration,
    stop: &AtomicBool,
) -> Result<ExitStatus, Error> {
    let mut command = spec.command();
    command
        .stdout(log.try_clone().map_err(Error::Spawn)?)
        .stderr(log.try_clone().map_err(Error::Spawn)?);
    let mut child = command.spawn().map_err(Error::Spawn)?;
    let deadline = Instant::now() + limit;
    let error = loop {
        match child.try_wait() {
            Ok(Some(status)) => return Ok(status),
            Ok(None) => {}
            Err(e) => break Error::Wait(e),
        }
        if stop.load(Ordering::SeqCst) {
            break Error::Interrupted;
        }
        if Instant::now() >= deadline {
            break Error::TimedOut(limit);
        }
        thread::sleep(POLL);
    };
    kill_group(&child);
    let _ = child.wait();
    Err(error)
}

/// How the root process ended, as [`crate::output::parse_run`] takes it.
fn ending(status: ExitStatus) -> Ending {
    status.code().map_or_else(
        || Ending::Signaled(status.signal().unwrap_or(0)),
        Ending::Exited,
    )
}

/// `SIGKILL` the process group of `child`, its own: it was spawned as the
/// leader of a new group. A group that is gone is no error.
fn kill_group(child: &Child) {
    if let Ok(pid) = i32::try_from(child.id()) {
        let _ = killpg(Pid::from_raw(pid), Signal::SIGKILL);
    }
}

/// Sample `pid`, and the wineserver of the prefix when the sampler names
/// one, at the same time, within [`SAMPLE_BUDGET`]; a set `stop` ends the
/// samples at once. The files written.
///
/// `sample` writes each report to its file through `-file`: without it,
/// the tool also keeps a copy of the report in `/tmp`. Its own messages go
/// to a `.log` file beside the report, which is removed once the report is
/// there and otherwise takes the report's name, so the file then says why
/// there is no report.
fn sample(pid: u32, sampler: &Sampler, stop: &AtomicBool) -> Vec<PathBuf> {
    if !sampler.tool.is_file() || fs::create_dir_all(&sampler.dir).is_err() {
        return Vec::new();
    }
    let mut targets = vec![(pid, format!("{}.sample.txt", sampler.stem))];
    if let Some((exe, prefix)) = &sampler.wineserver {
        let name = format!("{}.wineserver-sample.txt", sampler.stem);
        if let Some(server) = procs::server_of(exe, prefix) {
            targets.push((server, name));
        } else {
            let note = format!("no {} serves {}\n", exe.display(), prefix.display());
            let _ = fs::write(sampler.dir.join(name), note);
        }
    }
    let deadline = Instant::now() + SAMPLE_BUDGET;
    let mut running = Vec::new();
    for (pid, name) in targets {
        let path = sampler.dir.join(name);
        let messages = path.with_extension("log");
        // A rerun of the key samples into the same names; a report left
        // from the earlier stall must not pass for this one's.
        let _ = fs::remove_file(&path);
        let Ok(file) = File::create(&messages) else {
            continue;
        };
        let Ok(error_file) = file.try_clone() else {
            continue;
        };
        let child = Command::new(&sampler.tool)
            .args([pid.to_string().as_str(), SAMPLE_SECONDS, "-mayDie", "-file"])
            .arg(&path)
            .stdin(Stdio::null())
            .stdout(file)
            .stderr(error_file)
            .spawn();
        if let Ok(child) = child {
            running.push((child, path, messages));
        } else {
            let _ = fs::remove_file(&messages);
        }
    }
    let mut written = Vec::new();
    for (mut child, path, messages) in running {
        loop {
            let over = stop.load(Ordering::SeqCst) || Instant::now() >= deadline;
            match child.try_wait() {
                Ok(None) if !over => thread::sleep(POLL),
                Ok(None) => {
                    let _ = child.kill();
                    let _ = child.wait();
                    break;
                }
                _ => break,
            }
        }
        if fs::metadata(&path).is_ok_and(|report| report.len() > 0) {
            let _ = fs::remove_file(&messages);
        } else {
            let _ = fs::rename(&messages, &path);
        }
        written.push(path);
    }
    written
}

#[cfg(test)]
mod tests;

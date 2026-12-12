use super::*;

const fn stamp(retina: bool, booted_after: u64) -> Stamp {
    Stamp {
        retina,
        dpi: if retina { 192 } else { 96 },
        emulate_modeset: Some(true),
        booted_after,
    }
}

/// What a launch wants: the stamp's values without its time.
const fn wants(retina: bool, dpi: u32) -> Desktop {
    Desktop {
        retina,
        dpi,
        emulate_modeset: Some(true),
    }
}

#[test]
fn boots_when_no_server_is_up() {
    assert_eq!(decide(Server::Down, None, wants(true, 192)), Decision::Boot);
    assert_eq!(
        decide(Server::Down, Some(&stamp(false, 10)), wants(true, 192)),
        Decision::Boot
    );
}

#[test]
fn reuses_a_session_stamped_with_the_wanted_mode() {
    assert_eq!(
        decide(
            Server::StartedAt(10),
            Some(&stamp(true, 10)),
            wants(true, 192)
        ),
        Decision::Reuse
    );
    assert_eq!(
        decide(
            Server::StartedAt(99),
            Some(&stamp(false, 10)),
            wants(false, 96)
        ),
        Decision::Reuse
    );
}

#[test]
fn restarts_a_session_booted_with_the_other_mode() {
    assert_eq!(
        decide(
            Server::StartedAt(12),
            Some(&stamp(false, 10)),
            wants(true, 192)
        ),
        Decision::Restart("it booted with the other retina mode")
    );
}

#[test]
fn restarts_a_session_booted_with_another_dpi() {
    assert_eq!(
        decide(
            Server::StartedAt(12),
            Some(&stamp(true, 10)),
            wants(true, 144)
        ),
        Decision::Restart("it booted with another DPI")
    );
    let pinned = Stamp {
        dpi: 144,
        ..stamp(true, 10)
    };
    assert_eq!(
        decide(Server::StartedAt(12), Some(&pinned), wants(true, 144)),
        Decision::Reuse
    );
}

/// The desktop's `emulate_modeset` decides the session's mode list, so a
/// launch whose desktop gets another value, `default` included, restarts it.
#[test]
fn restarts_a_session_whose_desktop_has_another_emulate_modeset() {
    for (booted, wanted) in [
        (Some(true), Some(false)),
        (Some(false), Some(true)),
        (Some(true), None),
        (None, Some(false)),
    ] {
        let stamp = Stamp {
            emulate_modeset: booted,
            ..stamp(true, 10)
        };
        let wanted = Desktop {
            emulate_modeset: wanted,
            ..wants(true, 192)
        };
        assert_eq!(
            decide(Server::StartedAt(12), Some(&stamp), wanted),
            Decision::Restart("its desktop has another emulate_modeset"),
            "{booted:?} -> {wanted:?}"
        );
    }
    for value in [Some(true), Some(false), None] {
        let stamp = Stamp {
            emulate_modeset: value,
            ..stamp(true, 10)
        };
        let wanted = Desktop {
            emulate_modeset: value,
            ..wants(true, 192)
        };
        assert_eq!(
            decide(Server::StartedAt(12), Some(&stamp), wanted),
            Decision::Reuse
        );
    }
}

/// The desktop gets the built-in value unless a rule for every process, or
/// for `explorer.exe`, sets another one; a rule for the game alone leaves it.
#[test]
fn the_desktop_s_emulate_modeset_is_the_one_its_rules_give_it() {
    let table = |text: &str| Table::parse_strict(text).unwrap();
    assert_eq!(desktop_emulate_modeset(&Table::new()), Some(true));
    for (text, value) in [
        ("exe=*;emulate_modeset=false", Some(false)),
        ("exe=*;emulate_modeset=default", None),
        ("exe=explorer.exe;emulate_modeset=false", Some(false)),
        ("exe=Game.exe;emulate_modeset=false", Some(true)),
    ] {
        assert_eq!(desktop_emulate_modeset(&table(text)), value, "{text}");
    }
}

#[test]
fn restarts_a_session_nobody_vouches_for() {
    let want = wants(true, 192);
    let unread = decide(Server::Unknown, Some(&stamp(true, 10)), want);
    assert_eq!(unread, Decision::Restart("its start time cannot be read"));
    let unstamped = decide(Server::StartedAt(10), None, want);
    assert_eq!(
        unstamped,
        Decision::Restart("no session stamp records how it booted")
    );
    let older = decide(Server::StartedAt(9), Some(&stamp(true, 10)), want);
    assert_eq!(
        older,
        Decision::Restart("it started before the last stamped boot, outside the launcher")
    );
}

#[test]
fn a_stamp_reads_back_what_it_wrote() {
    for emulate_modeset in [Some(true), Some(false), None] {
        for written in [stamp(true, 1_790_308_524), stamp(false, 0)] {
            let written = Stamp {
                emulate_modeset,
                ..written
            };
            assert_eq!(Stamp::parse(&written.format()), Some(written));
        }
    }
}

#[test]
fn a_stamp_missing_a_line_or_holding_garbage_is_no_stamp() {
    let full = "retina=Y\ndpi=96\nemulate_modeset=Y\nbooted_after=5\n";
    assert!(Stamp::parse(full).is_some());
    assert_eq!(
        Stamp::parse("dpi=96\nemulate_modeset=Y\nbooted_after=5\n"),
        None
    );
    assert_eq!(Stamp::parse("retina=Y\ndpi=96\nemulate_modeset=Y\n"), None);
    assert_eq!(
        Stamp::parse(&full.replace("retina=Y", "retina=maybe")),
        None
    );
    assert_eq!(
        Stamp::parse(&full.replace("booted_after=5", "booted_after=soon")),
        None
    );
    assert_eq!(Stamp::parse(&full.replace("dpi=96", "dpi=high")), None);
    assert_eq!(
        Stamp::parse(&full.replace("emulate_modeset=Y", "emulate_modeset=on")),
        None
    );
    // Written before the DPI or the desktop's emulate_modeset was recorded.
    assert_eq!(Stamp::parse("retina=Y\nbooted_after=5\n"), None);
    assert_eq!(Stamp::parse("retina=Y\ndpi=96\nbooted_after=5\n"), None);
    assert_eq!(Stamp::parse(""), None);
}

#[test]
fn a_running_wineserver_is_one_by_name() {
    // This test binary is not a wineserver.
    assert_eq!(
        process_start(i32::try_from(std::process::id()).unwrap()),
        None
    );
    assert_eq!(process_start(-1), None);
}

/// The lock is taken in wine's directory, created like wine creates it,
/// and a holder in another process keeps it from being taken again and is
/// the PID the lock names.
#[test]
fn takes_wines_lock_and_yields_to_a_running_holder() {
    use std::os::unix::fs::PermissionsExt;
    let root = std::env::temp_dir().join(format!("gamelauncher-lock-{}", std::process::id()));
    let base = root.join("base");
    let prefix = root.join("prefix");
    fs::create_dir_all(&prefix).unwrap();

    let lock = ServerLock::acquire(&base, &prefix).unwrap().unwrap();
    let dir = server_dir(&base, &prefix).unwrap();
    assert!(dir.starts_with(&base));
    assert_eq!(
        fs::metadata(&dir).unwrap().permissions().mode() & 0o777,
        0o700
    );
    assert!(dir.join("lock").is_file());
    drop(lock);
    assert_eq!(server_pid(&base, &prefix).unwrap(), None);

    // fcntl locks are per process, so the holder has to be another one.
    let holder = LockHolder::start(&dir.join("lock"));
    assert!(ServerLock::acquire(&base, &prefix).unwrap().is_none());
    assert_eq!(server_pid(&base, &prefix).unwrap(), Some(holder.pid()));
    // A holder that is not a wineserver has no start time to trust.
    assert_eq!(process_start(holder.pid()), None);
    drop(holder);

    assert!(ServerLock::acquire(&base, &prefix).unwrap().is_some());
    fs::remove_dir_all(&root).unwrap();
}

/// Names the lock file to the copy of this test binary that runs
/// `hold_wines_lock`.
const HOLD_LOCK_ENV: &str = "GAMELAUNCHER_TEST_HOLD_LOCK";

/// What `hold_wines_lock` prints once it has tried to take the lock,
/// followed by `held` or `refused`.
const HOLD_LOCK_SAYS: &str = "lock holder: ";

/// A process holding wine's lock, killed and reaped when this is dropped,
/// also when a failing assert unwinds past it.
struct LockHolder(std::process::Child);

impl LockHolder {
    /// Start a copy of this test binary that takes wine's lock on `path`
    /// the way a wineserver does, and return once it holds the lock.
    ///
    /// It is a new process image rather than a fork of this one. The
    /// harness runs other tests on other threads, and a fork taken while
    /// one of them is inside a one-time libSystem initializer (libnotify's,
    /// for one) aborts in the child, in fork's own child handlers, before
    /// any code of the test runs.
    fn start(path: &Path) -> Self {
        use std::io::BufRead;
        let mut child = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "session::tests::hold_wines_lock"])
            .args(["--ignored", "--nocapture"])
            .env(HOLD_LOCK_ENV, path)
            .stdin(std::process::Stdio::piped())
            .stdout(std::process::Stdio::piped())
            .spawn()
            .unwrap();
        let stdout = child.stdout.take().unwrap();
        let holder = Self(child);
        let said = io::BufReader::new(stdout)
            .lines()
            .map_while(Result::ok)
            .find_map(|line| {
                line.split_once(HOLD_LOCK_SAYS)
                    .map(|(_, word)| word.to_owned())
            });
        match said.as_deref() {
            Some("held") => holder,
            Some(word) => panic!("the lock holder could not take the lock: {word}"),
            None => panic!("the lock holder exited without saying"),
        }
    }

    fn pid(&self) -> i32 {
        i32::try_from(self.0.id()).unwrap()
    }
}

impl Drop for LockHolder {
    fn drop(&mut self) {
        // Either can only fail when the holder has already exited, and
        // then its lock is gone too.
        self.0.kill().ok();
        self.0.wait().ok();
    }
}

/// The holder's side of `LockHolder::start`, which runs it in a copy of
/// this binary and names the lock file in `HOLD_LOCK_ENV`; without that
/// it does nothing. It takes the lock, says whether it got it, and keeps
/// it until it is killed or its stdin closes, which also happens when the
/// test's process ends.
#[test]
#[ignore = "the lock holder of takes_wines_lock_and_yields_to_a_running_holder"]
fn hold_wines_lock() {
    let Some(path) = std::env::var_os(HOLD_LOCK_ENV) else {
        return;
    };
    let file = fs::OpenOptions::new().write(true).open(path).unwrap();
    let word = if try_write_lock(&file).unwrap() {
        "held"
    } else {
        "refused"
    };
    println!("\n{HOLD_LOCK_SAYS}{word}");
    io::copy(&mut io::stdin(), &mut io::sink()).unwrap();
}

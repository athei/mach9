use std::{
    io::{PipeWriter, Write as _},
    os::fd::AsRawFd as _,
};

use super::*;

/// A limit of [`drain_within`] that a test does not test: long enough that
/// no slow thread of a loaded machine or under the background policy
/// reaches it.
const LONG: Duration = Duration::from_secs(30);

/// A limit of [`drain_within`] that a test does test.
const SHORT: Duration = Duration::from_millis(200);

/// A capture of two new pipes, with the write ends of stdout and stderr.
fn capture() -> (Capture, PipeWriter, PipeWriter) {
    let (out_reader, out_writer) = io::pipe().unwrap();
    let (error_reader, error_writer) = io::pipe().unwrap();
    (
        Capture::new(out_reader, error_reader),
        out_writer,
        error_writer,
    )
}

/// One look at the pipes of `capture` that must find data.
fn read_data(capture: &mut Capture) {
    let mut buffer = vec![0u8; CHUNK];
    assert!(matches!(
        capture.read(LONG, &mut buffer).unwrap(),
        Read::Data
    ));
}

#[test]
fn both_ends_of_a_pipe_are_close_on_exec() {
    let (reader, writer) = pipe().unwrap();
    for fd in [reader.as_raw_fd(), writer.as_raw_fd()] {
        // SAFETY: F_GETFD only reads the flags of an open descriptor.
        let flags = unsafe { libc::fcntl(fd, libc::F_GETFD) };
        assert_eq!(flags, libc::FD_CLOEXEC);
    }
}

/// A line written to stderr between the writes of a stdout line comes
/// before it in the merged output, and the stdout line stays whole there
/// and in stdout.
#[test]
fn a_stderr_line_between_the_writes_of_a_stdout_line_comes_before_it() {
    let (mut capture, mut out, mut error) = capture();
    out.write_all(b"0024:wt-run:test_a\nstub.c:15: ").unwrap();
    read_data(&mut capture);
    error
        .write_all(b"0024:trace:seh:RtlGetExtendedContextLength\n")
        .unwrap();
    read_data(&mut capture);
    out.write_all(b"Test failed: expected 1\n").unwrap();
    read_data(&mut capture);
    let (merged, stdout, open) = capture.finish();
    assert_eq!(
        String::from_utf8(merged).unwrap(),
        "0024:wt-run:test_a\n0024:trace:seh:RtlGetExtendedContextLength\nstub.c:15: Test failed: \
         expected 1\n"
    );
    assert_eq!(
        String::from_utf8(stdout).unwrap(),
        "0024:wt-run:test_a\nstub.c:15: Test failed: expected 1\n"
    );
    assert_eq!(open.len(), 2);
}

/// Lines without a newline at the end go into the merged output in the
/// order they started, apart, and stdout keeps its bytes as written.
#[test]
fn unfinished_lines_end_the_merged_output_in_the_order_they_started() {
    let (mut capture, mut out, mut error) = capture();
    error.write_all(b"err: no newline").unwrap();
    read_data(&mut capture);
    out.write_all(b"line\nstub.c:16: Test failed: no newline")
        .unwrap();
    read_data(&mut capture);
    drop((out, error));
    let (merged, stdout, _) = capture.finish();
    assert_eq!(
        String::from_utf8(merged).unwrap(),
        "line\nerr: no newline\nstub.c:16: Test failed: no newline"
    );
    assert_eq!(
        String::from_utf8(stdout).unwrap(),
        "line\nstub.c:16: Test failed: no newline"
    );
}

/// A pipe that ended is no data and no end of the capture while the other
/// is open; the end of both is.
#[test]
fn the_capture_ends_with_both_pipes() {
    let (mut capture, out, mut error) = capture();
    drop(out);
    let mut buffer = vec![0u8; CHUNK];
    assert!(matches!(
        capture.read(LONG, &mut buffer).unwrap(),
        Read::Empty
    ));
    assert!(!capture.is_ended());
    error.write_all(b"last\n").unwrap();
    read_data(&mut capture);
    drop(error);
    assert!(matches!(
        capture.read(LONG, &mut buffer).unwrap(),
        Read::End
    ));
    let (merged, stdout, open) = capture.finish();
    assert_eq!(merged, b"last\n");
    assert_eq!(stdout, b"");
    assert_eq!(open.len(), 0);
}

/// What the root wrote before it exited is all in the pipes, and the drain
/// reads all of it while a holder keeps one open, waiting only for the
/// end, not for a quiet gap before the data: it ends at the quiet limit,
/// not at the cap.
#[test]
fn the_drain_reads_everything_in_the_pipes_while_a_holder_keeps_one_open() {
    let (mut capture, mut out, mut error) = capture();
    let mut data: Vec<u8> = (0..60_000u32)
        .map(|i| b'a' + u8::try_from(i % 26).unwrap())
        .collect();
    data.push(b'\n');
    out.write_all(&data).unwrap();
    error.write_all(b"on stderr\n").unwrap();
    drop(error);
    let start = Instant::now();
    assert!(!drain_within(&mut capture, SHORT, LONG));
    let elapsed = start.elapsed();
    assert!(elapsed >= SHORT && elapsed < LONG, "{elapsed:?}");
    let (merged, stdout, open) = capture.finish();
    assert_eq!(stdout, data);
    assert_eq!(merged.len(), data.len() + b"on stderr\n".len());
    assert_eq!(open.len(), 1);
    drop(out);
}

#[test]
fn the_drain_sees_the_end_of_both_pipes() {
    let (mut capture, mut out, error) = capture();
    out.write_all(b"last line\n").unwrap();
    drop((out, error));
    assert!(drain(&mut capture));
    let (merged, stdout, open) = capture.finish();
    assert_eq!(merged, b"last line\n");
    assert_eq!(stdout, b"last line\n");
    assert_eq!(open.len(), 0);
}

/// Whether the pipe of `watch`, a second handle of its read end, holds
/// nothing to read: the drain has read all of it.
fn read_out(watch: &PipeReader) -> bool {
    let mut fds = [PollFd::new(watch.as_fd(), PollFlags::POLLIN)];
    poll(&mut fds, PollTimeout::ZERO) == Ok(0)
}

/// A member of the killed group that closes a pipe a while after the drain
/// has read what was in it is still seen as the end of the pipes: the
/// drain waits up to its quiet limit for the end.
///
/// The closer waits until the drain has emptied stdout and then 50 ms
/// more, so the end comes while the drain waits, not at its first look.
/// The quiet limit is [`LONG`], so a sleep stretched by a loaded machine or
/// the background policy cannot outlast it.
#[test]
fn the_drain_waits_for_the_end_up_to_its_quiet_limit() {
    let (out_reader, mut out) = io::pipe().unwrap();
    let (error_reader, error) = io::pipe().unwrap();
    drop(error);
    out.write_all(b"last line\n").unwrap();
    let watch = out_reader.try_clone().unwrap();
    let mut capture = Capture::new(out_reader, error_reader);
    let closer = thread::spawn(move || {
        while !read_out(&watch) {
            thread::yield_now();
        }
        thread::sleep(Duration::from_millis(50));
        drop(out);
    });
    let start = Instant::now();
    assert!(drain_within(&mut capture, LONG, LONG));
    assert!(start.elapsed() < LONG);
    let (merged, _, _) = capture.finish();
    assert_eq!(merged, b"last line\n");
    closer.join().unwrap();
}

/// A holder that keeps writing is cut off at the cap.
///
/// The holder writes its next line to stderr once the drain has read the
/// last one, which keeps the output small. The quiet limit is [`LONG`], so
/// the cap ends the drain however long the holder's thread waits between
/// lines.
#[test]
fn the_drain_ends_at_the_cap_for_a_writing_holder() {
    let (out_reader, out) = io::pipe().unwrap();
    let (error_reader, mut writer) = io::pipe().unwrap();
    drop(out);
    writer.write_all(b"chatter\n").unwrap();
    let watch = error_reader.try_clone().unwrap();
    let mut capture = Capture::new(out_reader, error_reader);
    let stop = std::sync::Arc::new(AtomicBool::new(false));
    let stopped = std::sync::Arc::clone(&stop);
    let chatter = thread::spawn(move || {
        loop {
            while !stopped.load(Ordering::SeqCst) && !read_out(&watch) {
                thread::yield_now();
            }
            if stopped.load(Ordering::SeqCst) || writer.write_all(b"chatter\n").is_err() {
                return;
            }
        }
    });
    let start = Instant::now();
    assert!(!drain_within(&mut capture, LONG, SHORT));
    let elapsed = start.elapsed();
    let (merged, _, open) = capture.finish();
    assert!(
        elapsed >= SHORT && elapsed < LONG,
        "{elapsed:?}, {} bytes",
        merged.len()
    );
    assert!(merged.starts_with(b"chatter\n"), "{} bytes", merged.len());
    stop.store(true, Ordering::SeqCst);
    for reader in open {
        discard_until_end(reader);
    }
    chatter.join().unwrap();
}

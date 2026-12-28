//! Reads the output of one `deqp-vk` process: the result of each case it
//! finished, and the case it was in when it ended.
//!
//! deqp-vk prints, for each case, a start line and then a result line
//! (`tcuTestSessionExecutor.cpp`):
//!
//! ```text
//! Test case 'dEQP-VK.draw.renderpass.simple_draw.simple_draw_triangle_list'..
//!   Pass (Rendering succeeded)
//! ```
//!
//! The input is its stdout and stderr merged by lines, so the driver's and
//! the loader's lines can come between the two. A line counts as the result
//! only when it has two spaces and a result name deqp knows, followed by
//! ` (`. They are not always at its start: a case can print a text without a
//! line break before its result. Some report a wrong image only that way and
//! pass, so a pass behind a text counts as a warning.

use crate::deqp::expected::Status;

/// What one process's output says.
#[derive(PartialEq, Eq, Debug)]
pub struct Output {
    /// Each finished case with its status, in output order.
    pub results: Vec<(String, Status)>,
    /// The case that started last and printed no result: the one the
    /// process was in when it ended.
    pub unfinished: Option<String>,
}

/// Read the output `text` of a deqp-vk process.
#[must_use]
pub fn parse(text: &str) -> Output {
    let mut results = Vec::new();
    let mut current: Option<String> = None;
    for line in text.lines() {
        if let Some(case) = line
            .strip_prefix("Test case '")
            .and_then(|rest| rest.strip_suffix("'.."))
        {
            current = Some(case.to_owned());
            continue;
        }
        let Some(status) = result_line(line) else {
            continue;
        };
        if let Some(case) = current.take() {
            results.push((case, status));
        }
    }
    Output {
        results,
        unfinished: current,
    }
}

/// The status of a result line, `  <Result> (<description>)`. Behind a text
/// of the case, a pass is [`Status::Warn`].
fn result_line(line: &str) -> Option<Status> {
    let (at, status) = line
        .split("  ")
        .enumerate()
        .skip(1)
        .find_map(|(at, part)| {
            let (name, _) = part.split_once(" (")?;
            Some((at, Status::from_deqp(name)?))
        })?;
    let alone = at == 1 && line.starts_with("  ");
    if status == Status::Pass && !alone {
        return Some(Status::Warn);
    }
    Some(status)
}

#[cfg(test)]
mod tests;

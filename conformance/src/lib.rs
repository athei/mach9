//! `conformance`: tooling for Wine's graphics conformance tests and the
//! deqp-vk suite.
//!
//! Which executables and units exist is in `wine-tests.toml` ([`model`]).
//! `wine-macros` generates and checks the blocks in Wine's test sources that
//! let a single test function of a unit run alone ([`wine_src`]).
//!
//! A run lists the keys of each unit, runs each key in a process of its own
//! and reads its output ([`output`], [`compatdb_log`]) into an [`Outcome`]
//! per [`TestId`]. The outcomes of one executable are compared with its
//! committed [`baseline`] ([`diff`]) or recorded into it ([`record`]), with
//! the build they come from ([`header`]) and the notes of [`triage`];
//! [`resume`] keeps the finished outcomes of an interrupted run.
//! [`compare`] sets the baselines of two DXGI-family trees side by side.
//! The vkd3d-proton suite runs vkd3d-proton's d3d12 test program the same
//! way, with a reader of its own ([`vkd3d_output`]). The mullion suite runs
//! Mullion's own tests through Mullion's `tests/run.py`, whose report gives
//! the outcomes ([`mullion_output`], [`runner::mullion`]).
//!
//! [`runner`] is the `run` and `record` commands on top of that: it finds
//! the bundle and its state directory ([`layout`]), runs each process tree
//! under a watchdog ([`exec`]) with the scrubbed environment of
//! [`environment`] in one Wine session of a fresh prefix ([`session`],
//! [`procs`]), stops cleanly on a signal ([`interrupt`]), stops before
//! WindowServer runs out of Mach ports ([`window_server`]), keeps game
//! controllers out of dinput's tests ([`controllers`]), and fails a run
//! that changes the bundle's signed `wine.app` ([`seal`]). The command
//! line runs it beside [`activation`], which hands the activation to each
//! test process.
//!
//! [`deqp`] is the deqp-vk suite: cases of Khronos' Vulkan CTS that
//! `deqp-vk.toml` selects, run on KosmicKrisp without Wine.
//!
//! Either can run its test processes under Khronos' Vulkan validation
//! layers and compare their messages with a list of known ones
//! ([`validation`]).
//!
//! [`perf`] compares the speed of two engines on the workloads of
//! `bench/engine.c`.
//!
//! [`Outcome`]: outcome::Outcome
//! [`TestId`]: outcome::TestId

pub mod activation;
pub mod baseline;
pub mod compare;
pub mod compatdb_log;
pub mod controllers;
pub mod deqp;
pub mod diff;
pub mod environment;
pub mod exec;
pub mod header;
pub mod interrupt;
pub mod layout;
pub mod model;
pub mod mullion_output;
pub mod outcome;
pub mod output;
pub mod perf;
pub mod procs;
pub mod record;
pub mod resume;
pub mod runner;
#[cfg(test)]
mod scratch;
pub mod seal;
pub mod session;
pub mod triage;
pub mod validation;
pub mod vkd3d_output;
pub mod window_server;
pub mod wine_src;

//! What a rule's matchers other than `exe` see of a program's main image:
//! the strings of its version resource and its architecture.

use crate::Arch;
#[cfg(doc)]
use crate::runtime::version_info;

/// The parts of a program's main image the database can match on besides
/// its name: its version strings and its architecture.
///
/// The strings of the PE version resource are for the fingerprint, and the
/// architecture for `arch`. Both are set at link time, so stable across
/// install location and patches.
///
/// A string is empty when the image carries no version resource or the
/// resource leaves that field empty. `compatdb.so` reads the strings from
/// the image with [`version_info`] and fills in the architecture of the
/// process ([`Arch::of_process`]); a launcher that wants to see what a
/// program would get fills them in itself.
#[derive(Clone, Default, Debug, PartialEq, Eq)]
pub struct VersionInfo {
    /// The `CompanyName` string.
    pub company: String,
    /// The `ProductName` string.
    pub product: String,
    /// The `OriginalFilename` string.
    pub original_filename: String,
    /// The architecture of the program, or `None` when it is not known, which
    /// no rule with an `arch` matches.
    pub arch: Option<Arch>,
}

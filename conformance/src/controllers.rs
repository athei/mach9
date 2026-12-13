//! Keeps game controllers out of the runs of dinput's tests.
//!
//! dinput's `joystick8`, `force_feedback` and `hotplug` tests count the
//! game controllers DirectInput lists and take their virtual test device to
//! be the only one. With a real controller attached they fail and crash
//! (mach9 #244), and `record` would write those results into the baseline.
//! So `run` and `record` refuse an executable that `wine-tests.toml` marks
//! `no_game_controller` while macOS lists a game controller: a HID device
//! with the joystick, gamepad or multi-axis controller usage of the generic
//! desktop page, among its usage pairs or as its primary usage.
//!
//! The list is the `IOHIDDevice` entries of `ioreg` ([`listed`]), parsed by
//! [`parse_ioreg`]; [`refusal`] decides on it.

use std::fmt;

use crate::procs;

/// macOS's registry dump.
const IOREG_TOOL: &str = "/usr/sbin/ioreg";

/// Every HID device, with its properties and without its children, on lines
/// of any length.
const IOREG_ARGS: [&str; 6] = ["-r", "-c", "IOHIDDevice", "-d1", "-w0", "-l"];

/// The generic desktop usage page.
const GENERIC_DESKTOP: u32 = 0x01;

/// The usages of the generic desktop page that make a game controller.
const CONTROLLER_USAGES: [(u32, &str); 3] = [
    (0x04, "joystick"),
    (0x05, "gamepad"),
    (0x08, "multi-axis controller"),
];

/// A HID device macOS lists as a game controller.
#[derive(Debug, PartialEq, Eq)]
pub struct Controller {
    /// Its `Product` string, empty when it has none.
    pub product: String,
    pub vendor_id: Option<u32>,
    pub product_id: Option<u32>,
    /// The name of its first controller usage.
    pub usage: &'static str,
}

impl fmt::Display for Controller {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        if self.product.is_empty() {
            write!(f, "a HID {}", self.usage)?;
        } else {
            write!(f, "{:?} ({})", self.product, self.usage)?;
        }
        if let (Some(vendor), Some(product)) = (self.vendor_id, self.product_id) {
            write!(f, ", vendor {vendor:04x} product {product:04x}")?;
        }
        Ok(())
    }
}

/// The game controllers macOS lists now.
///
/// # Errors
///
/// Returns a message when `ioreg` fails or runs past its limit.
pub fn listed() -> Result<Vec<Controller>, String> {
    procs::output_limited(IOREG_TOOL, &IOREG_ARGS, procs::HELPER_LIMIT)
        .map(|dump| parse_ioreg(&dump))
        .map_err(|e| format!("`{IOREG_TOOL} {}`: {e}", IOREG_ARGS.join(" ")))
}

/// Refuse `exe` when `listed`, a reading of [`listed`], has a controller.
///
/// # Errors
///
/// Returns a message that names each controller, or says that the list
/// could not be read.
pub fn refusal(exe: &str, listed: Result<Vec<Controller>, String>) -> Result<(), String> {
    let controllers = listed.map_err(|e| {
        format!("cannot tell whether a game controller is attached, which {exe}'s tests need: {e}")
    })?;
    if controllers.is_empty() {
        return Ok(());
    }
    let names: Vec<String> = controllers.iter().map(Controller::to_string).collect();
    Err(format!(
        "{exe}'s tests need no game controller attached, and macOS lists {}: {}; they take \
         their virtual test devices to be the only controllers, and fail and crash with \
         another; turn off or disconnect each, then run the same command again, which \
         continues with the tests not finished yet",
        if controllers.len() == 1 {
            String::from("one")
        } else {
            controllers.len().to_string()
        },
        names.join("; ")
    ))
}

/// The game controllers among the entries of the output of
/// `ioreg -r -c IOHIDDevice -d1 -w0 -l`.
///
/// Each entry starts with a `+-o` line, and each of its properties is a
/// `"<key>" = <value>` line. A device with several HID interfaces has an
/// entry for each, so a controller that equals an earlier one is left out.
#[must_use]
pub fn parse_ioreg(dump: &str) -> Vec<Controller> {
    let mut controllers = Vec::new();
    let mut add = |entry: Option<Entry>| {
        if let Some(controller) = entry.and_then(Entry::controller)
            && !controllers.contains(&controller)
        {
            controllers.push(controller);
        }
    };
    let mut entry: Option<Entry> = None;
    for line in dump.lines() {
        let line = line.trim_start_matches([' ', '|']);
        if line.starts_with("+-o ") {
            add(entry.replace(Entry::default()));
            continue;
        }
        let Some(entry) = entry.as_mut() else {
            continue;
        };
        let Some((key, value)) = property(line) else {
            continue;
        };
        match key {
            "Product" => unquote(value).clone_into(&mut entry.product),
            "VendorID" => entry.vendor_id = value.parse().ok(),
            "ProductID" => entry.product_id = value.parse().ok(),
            "PrimaryUsagePage" => entry.primary_page = value.parse().ok(),
            "PrimaryUsage" => entry.primary_usage = value.parse().ok(),
            "DeviceUsagePairs" => entry.pairs = usage_pairs(value),
            _ => {}
        }
    }
    add(entry);
    controllers
}

/// The properties of one `ioreg` entry that [`parse_ioreg`] reads.
#[derive(Default)]
struct Entry {
    product: String,
    vendor_id: Option<u32>,
    product_id: Option<u32>,
    primary_page: Option<u32>,
    primary_usage: Option<u32>,
    pairs: Vec<(u32, u32)>,
}

impl Entry {
    /// The entry as a controller, when one of its usages makes it one.
    fn controller(self) -> Option<Controller> {
        let primary = self.primary_page.zip(self.primary_usage);
        let usage = self
            .pairs
            .iter()
            .copied()
            .chain(primary)
            .find_map(|(page, usage)| {
                CONTROLLER_USAGES
                    .iter()
                    .find(|(known, _)| page == GENERIC_DESKTOP && *known == usage)
                    .map(|(_, name)| *name)
            })?;
        Some(Controller {
            product: self.product,
            vendor_id: self.vendor_id,
            product_id: self.product_id,
            usage,
        })
    }
}

/// The key and value of a `"<key>" = <value>` line, the value trimmed.
fn property(line: &str) -> Option<(&str, &str)> {
    let rest = line.strip_prefix('"')?;
    let (key, rest) = rest.split_once('"')?;
    let value = rest.trim_start().strip_prefix('=')?;
    Some((key, value.trim()))
}

/// A quoted `ioreg` string without its quotes, or the value as it is.
fn unquote(value: &str) -> &str {
    value
        .strip_prefix('"')
        .and_then(|inner| inner.strip_suffix('"'))
        .unwrap_or(value)
}

/// The page and usage of each `{"DeviceUsagePage"=<n>,"DeviceUsage"=<n>}`
/// of a `DeviceUsagePairs` value; a pair without both numbers is left out.
fn usage_pairs(value: &str) -> Vec<(u32, u32)> {
    value
        .split('{')
        .skip(1)
        .filter_map(|pair| {
            let body = pair.split('}').next()?;
            let mut page = None;
            let mut usage = None;
            for field in body.split(',') {
                match field.split_once('=') {
                    Some(("\"DeviceUsagePage\"", n)) => page = n.trim().parse().ok(),
                    Some(("\"DeviceUsage\"", n)) => usage = n.trim().parse().ok(),
                    _ => {}
                }
            }
            page.zip(usage)
        })
        .collect()
}

#[cfg(test)]
mod tests;

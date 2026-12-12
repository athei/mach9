use super::*;

const SAMPLE: &str = "WINE REGISTRY Version 2\n;; All keys relative to REGISTRY\\\\User\\\\S-1-5-21-0-0-0-1000\n\n#arch=win64\n\n[Software\\\\Wine\\\\Mac Driver] 1787431559\n#time=1dd32773d2e3cd4\n\"AllowSetGamma\"=dword:00000000\n\"RetinaMode\"=\"N\"\n\n[Software\\\\Wine\\\\WineDbg] 1787411048\n#time=1dd32477b50b3e6\n\"ShowCrashDialog\"=dword:00000000\n\n[Volatile Environment] 1787428748\n\"TEMP\"=\"C:\\\\users\\\\player\\\\Temp\"\n";

/// The `X11 Driver` key an earlier launcher wrote, with another value of
/// the key beside the one it wrote.
const X11_DRIVER: &str = "[Software\\\\Wine\\\\X11 Driver] 1787936195\n#time=1dd370e2f8fea46\n\"EmulateModeset\"=\"Y\"\n\"UseXRandR\"=\"N\"\n\n";

/// [`SAMPLE`] as a prefix of an earlier launcher has it.
fn upgraded() -> String {
    SAMPLE.replace(
        "[Volatile Environment]",
        &format!("{X11_DRIVER}[Volatile Environment]"),
    )
}

#[test]
fn finds_values_in_their_own_key_only() {
    let [retina_off, _, crash_off] = settings(false, 96);
    assert!(has_value(SAMPLE, &retina_off));
    assert!(has_value(SAMPLE, &crash_off));
    let [retina_on, _, _] = settings(true, 96);
    assert!(!has_value(SAMPLE, &retina_on));
    // The same line under another key does not count.
    let elsewhere = "[Other] 1\n\"RetinaMode\"=\"Y\"\n";
    assert!(!has_value(elsewhere, &retina_on));
    let without_crash = SAMPLE.replace("\"ShowCrashDialog\"=dword:00000000\n", "");
    assert!(!has_value(&without_crash, &crash_off));
}

#[test]
fn replaces_a_value_in_place_and_leaves_the_rest() {
    let [retina_on, _, _] = settings(true, 96);
    let updated = set_value(SAMPLE, &retina_on);
    assert_eq!(
        updated,
        SAMPLE.replace("\"RetinaMode\"=\"N\"", "\"RetinaMode\"=\"Y\"")
    );
    assert!(has_value(&updated, &retina_on));
}

#[test]
fn adds_a_value_after_the_keys_metadata() {
    let without = SAMPLE.replace("\"RetinaMode\"=\"N\"\n", "");
    let [retina_on, _, _] = settings(true, 96);
    let updated = set_value(&without, &retina_on);
    assert!(updated.contains(
        "[Software\\\\Wine\\\\Mac Driver] 1787431559\n#time=1dd32773d2e3cd4\n\"RetinaMode\"=\"Y\"\n\"AllowSetGamma\"=dword:00000000\n"
    ));
    assert!(has_value(&updated, &retina_on));
}

#[test]
fn adds_a_missing_key_at_the_end() {
    let without = "WINE REGISTRY Version 2\n\n[Other] 1\n\"A\"=\"b\"\n";
    let [_, _, crash_off] = settings(false, 96);
    let updated = set_value(without, &crash_off);
    assert!(updated.starts_with(without));
    assert!(updated.contains("\n[Software\\\\Wine\\\\WineDbg] "));
    assert!(updated.ends_with("\"ShowCrashDialog\"=dword:00000000\n"));
    assert!(has_value(&updated, &crash_off));
    // Only one blank line separates it from the key before.
    assert!(updated.contains("\"A\"=\"b\"\n\n[Software"));
}

#[test]
fn the_dpi_goes_in_the_desktop_key_and_not_wines_font_cache() {
    let [_, dpi, _] = settings(true, 192);
    assert_eq!(dpi.line(), "\"LogPixels\"=dword:000000c0");
    // A real prefix also holds the value under Wine's own Fonts key, where
    // the font code records the DPI its cache was built for. That copy is
    // not the setting.
    let cached = "[Software\\\\Wine\\\\Fonts] 1\n\"LogPixels\"=dword:000000c0\n\n\
                  [Control Panel\\\\Desktop] 1\n#time=1\n\"ActiveWndTrackTimeout\"=dword:00000000\n";
    assert!(!has_value(cached, &dpi));
    let updated = set_value(cached, &dpi);
    assert!(updated.contains(
        "[Control Panel\\\\Desktop] 1\n#time=1\n\"LogPixels\"=dword:000000c0\n\"ActiveWndTrackTimeout\""
    ));
    assert!(has_value(&updated, &dpi));
    let [_, unscaled, _] = settings(true, 96);
    assert!(!has_value(&updated, &unscaled));
}

#[test]
fn plans_nothing_a_file_write_or_reg_add() {
    let complete = set_value(SAMPLE, &Setting::log_pixels(96));
    let unchanged = settings(false, 96);
    assert_eq!(plan(Some(&complete), true, &unchanged), Plan::Nothing);
    assert_eq!(plan(Some(&complete), false, &unchanged), Plan::Nothing);

    // Only what is missing is written or added.
    let retina_on = settings(true, 96);
    assert_eq!(
        plan(Some(&complete), true, &retina_on),
        Plan::WriteFile {
            text: complete.replace("\"RetinaMode\"=\"N\"", "\"RetinaMode\"=\"Y\""),
            missing: vec![&retina_on[0]],
            removed: vec![],
        }
    );
    // A running session has loaded user.reg already.
    assert_eq!(
        plan(Some(&complete), false, &retina_on),
        Plan::RegAdd(vec![&retina_on[0]])
    );
    // A prefix wine has not created yet has nothing to write into.
    let wanted = settings(false, 96);
    assert_eq!(
        plan(None, true, &wanted),
        Plan::RegAdd(wanted.iter().collect())
    );
}

/// An earlier launcher's `EmulateModeset` goes before a fresh session
/// boots, also when every wanted value is in place, and the rest of its key
/// stays.
#[test]
fn removes_the_emulate_modeset_an_earlier_launcher_wrote() {
    let old = set_value(&upgraded(), &Setting::log_pixels(96));
    let (key, name) = STALE[0];
    assert!(has_named(&old, key, name));
    let unchanged = settings(false, 96);
    let removed = old.replace("\"EmulateModeset\"=\"Y\"\n", "");
    assert_eq!(
        plan(Some(&old), true, &unchanged),
        Plan::WriteFile {
            text: removed.clone(),
            missing: vec![],
            removed: vec![STALE[0]],
        }
    );
    assert!(!has_named(&removed, key, name));
    assert!(removed.contains(
        "[Software\\\\Wine\\\\X11 Driver] 1787936195\n#time=1dd370e2f8fea46\n\"UseXRandR\"=\"N\"\n"
    ));
    // Together with a value to add.
    let retina_on = settings(true, 96);
    assert_eq!(
        plan(Some(&old), true, &retina_on),
        Plan::WriteFile {
            text: removed.replace("\"RetinaMode\"=\"N\"", "\"RetinaMode\"=\"Y\""),
            missing: vec![&retina_on[0]],
            removed: vec![STALE[0]],
        }
    );
    // A running session keeps it until its next boot.
    assert_eq!(plan(Some(&old), false, &unchanged), Plan::Nothing);
    // A value of that name under another key stays.
    let elsewhere = "[Other] 1\n\"EmulateModeset\"=\"Y\"\n";
    assert!(!has_named(elsewhere, key, name));
    assert_eq!(remove_value(elsewhere, key, name), elsewhere);
}

#[test]
fn the_last_key_runs_to_the_end_of_the_file() {
    let text = "[Software\\\\Wine\\\\WineDbg] 1\n\"X\"=\"y\"";
    let (start, end) = section(text, r"Software\\Wine\\WineDbg").unwrap();
    assert_eq!(&text[start..end], text);
    assert!(section(text, r"Software\\Wine\\Mac Driver").is_none());
}

#[test]
fn reg_add_key_uses_single_backslashes() {
    let [retina, dpi, crash] = settings(true, 192);
    assert_eq!(retina.hkcu_key(), r"HKCU\Software\Wine\Mac Driver");
    assert_eq!(dpi.hkcu_key(), r"HKCU\Control Panel\Desktop");
    assert_eq!(dpi.value, "192");
    assert_eq!(dpi.kind, "REG_DWORD");
    assert_eq!(crash.hkcu_key(), r"HKCU\Software\Wine\WineDbg");
    assert_eq!(retina.value, "Y");
    assert_eq!(crash.value, "0");
}

use super::*;

const PASS: &str = include_str!("../../tests/fixtures/output/pass.txt");
const CHILD_FAILURES: &str = include_str!("../../tests/fixtures/output/child-failures.txt");
const WHOLE: &str = include_str!("../../tests/fixtures/output/whole.txt");

#[test]
fn lines_are_the_compatdb_lines_without_prefix() {
    let windows = PASS.replace('\n', "\r\n");
    let lines = lines(&windows);
    assert_eq!(lines.len(), 18);
    assert_eq!(lines[0], "d3d11_test.exe [x86_64 (arm64ec)]");
    assert_eq!(lines[11], "  opengl = egl, built-in");
}

#[test]
fn each_process_has_its_trees_and_opengl() {
    let processes = Processes::parse(PASS);
    assert_eq!(processes.dxgi("d3d11_test.exe"), Ok(Dxgi::DxmtVkd3d));
    assert_eq!(processes.d3d9("D3D11_TEST.EXE"), Ok(D3d9::Mtld3d));
    assert_eq!(processes.opengl("d3d11_test.exe"), Ok(OpenGl::Egl));
    assert_eq!(processes.dxgi("services.exe"), Ok(Dxgi::DxmtVkd3d));
    assert_eq!(processes.opengl("services.exe"), Err(ImplError::NoLine));
    assert_eq!(processes.dxgi("explorer.exe"), Err(ImplError::NoProcess));

    let whole = Processes::parse(WHOLE);
    assert_eq!(whole.d3d9("ddraw_test.exe"), Ok(D3d9::Mtld3d));
}

#[test]
fn a_parent_and_its_child_must_agree() {
    let processes = Processes::parse(CHILD_FAILURES);
    assert_eq!(processes.dxgi("vulkan-1_test.exe"), Ok(Dxgi::DxmtVkd3d));
    let text = CHILD_FAILURES.replacen(
        "compatdb:   opengl = egl, built-in",
        "compatdb:   opengl = cgl, WINE_COMPATDB line 1",
        1,
    );
    assert_eq!(
        Processes::parse(&text).opengl("vulkan-1_test.exe"),
        Err(ImplError::Differ(vec![
            String::from("opengl = cgl, WINE_COMPATDB line 1"),
            String::from("opengl = egl, built-in"),
        ]))
    );
}

/// Two processes of one executable that start at once can print both
/// headers before their settings.
#[test]
fn two_headers_of_one_executable_can_precede_the_settings_of_both() {
    let text = "compatdb: a.exe [aarch64]\ncompatdb: a.exe [aarch64]\ncompatdb:   opengl = egl, \
                built-in\ncompatdb:   opengl = egl, built-in\n";
    assert_eq!(Processes::parse(text).opengl("a.exe"), Ok(OpenGl::Egl));
    let other = text.replacen("a.exe", "b.exe", 1);
    assert_eq!(
        Processes::parse(&other).opengl("b.exe"),
        Err(ImplError::NoLine)
    );
}

/// The second of two processes that start at once can print its header
/// between the settings of the first: its block then has the first one's
/// line too.
#[test]
fn a_header_can_come_between_the_settings_of_another_process() {
    let text = "compatdb: a.exe [aarch64]\ncompatdb:   opengl = egl, built-in\ncompatdb: a.exe \
                [aarch64]\ncompatdb:   opengl = egl, built-in\ncompatdb:   emulate_modeset = \
                true, built-in\ncompatdb:   emulate_modeset = true, built-in\n";
    let processes = Processes::parse(text);
    assert_eq!(processes.opengl("a.exe"), Ok(OpenGl::Egl));
    assert_eq!(processes.emulate_modeset("a.exe"), Ok(Some(true)));
    let one = text.replacen("compatdb:   emulate_modeset = true, built-in\n", "", 1);
    assert_eq!(
        Processes::parse(&one).emulate_modeset("a.exe"),
        Err(ImplError::NoLine)
    );
    let differ = text.replacen("emulate_modeset = true", "emulate_modeset = false", 1);
    assert_eq!(
        Processes::parse(&differ).emulate_modeset("a.exe"),
        Err(ImplError::Differ(vec![
            String::from("emulate_modeset = false, built-in"),
            String::from("emulate_modeset = true, built-in"),
        ]))
    );
}

/// Two processes that started at once need a line of each: lines that
/// disagree differ, and with one line the other process lacks its own, as
/// one that printed only its header does.
#[test]
fn two_processes_at_once_need_a_line_of_each() {
    let headers = "compatdb: a.exe [aarch64]\ncompatdb: a.exe [aarch64]\n";
    let differ = format!(
        "{headers}compatdb:   opengl = egl, built-in\ncompatdb:   opengl = cgl, built-in\n"
    );
    assert_eq!(
        Processes::parse(&differ).opengl("a.exe"),
        Err(ImplError::Differ(vec![
            String::from("opengl = egl, built-in"),
            String::from("opengl = cgl, built-in"),
        ]))
    );
    let one = format!("{headers}compatdb:   opengl = egl, built-in\n");
    assert_eq!(
        Processes::parse(&one).opengl("a.exe"),
        Err(ImplError::NoLine)
    );
    assert_eq!(
        Processes::parse(headers).opengl("a.exe"),
        Err(ImplError::NoLine)
    );
}

/// Two interleaved blocks can put two lines of one setting under one
/// header; when they disagree the processes differ.
#[test]
fn two_lines_of_one_setting_in_a_block_must_agree() {
    let text = "compatdb: a.exe [i386]\ncompatdb: b.exe [i386]\ncompatdb:   opengl = egl, \
                built-in\ncompatdb:   opengl = cgl, WINE_COMPATDB line 1\n";
    assert_eq!(
        Processes::parse(text).opengl("b.exe"),
        Err(ImplError::Differ(vec![
            String::from("opengl = egl, built-in"),
            String::from("opengl = cgl, WINE_COMPATDB line 1"),
        ]))
    );
    let same = text.replace("cgl, WINE_COMPATDB line 1", "egl, built-in");
    assert_eq!(Processes::parse(&same).opengl("b.exe"), Ok(OpenGl::Egl));
}

#[test]
fn a_tree_that_was_not_prepended_is_not_applied() {
    for line in [
        "dxgi = dxmt, built-in: /Users/me/dist/wine/lib/wine/dxgi/dxmt/x86_64-windows missing, \
         using the default dir",
        "dxgi = dxmt, built-in: ntdll lacks prepend_dll_path",
        "dxgi = wined3d, unset (upstream: wined3d): cannot locate lib/wine",
    ] {
        let text = format!("compatdb: d3d11_test.exe [i386]\ncompatdb:   {line}\n");
        assert_eq!(
            Processes::parse(&text).dxgi("d3d11_test.exe"),
            Err(ImplError::NotApplied(line.to_owned()))
        );
    }
    let text = "compatdb: d3d11_test.exe [i386]\ncompatdb:   dxgi = vulkan (from /x), built-in\n";
    assert_eq!(
        Processes::parse(text).dxgi("d3d11_test.exe"),
        Err(ImplError::Unknown(String::from(
            "dxgi = vulkan (from /x), built-in"
        )))
    );
}

/// An i386 process names its d3d8 tree, also when it is not the one a rule
/// asked for; a 64-bit process has none.
#[test]
fn the_d3d8_tree_of_an_i386_process_and_none_of_a_64_bit_one() {
    for (line, tree) in [
        (
            "d3d8 = wined3d (from /Users/me/dist/wine/lib/wine/d3d8/wined3d), unset (upstream: \
             wined3d)",
            D3d8::Wined3d,
        ),
        (
            "d3d8 = mtld3d (from /Users/me/dist/wine/lib/wine/d3d8/mtld3d), WINE_COMPATDB line 1",
            D3d8::Mtld3d,
        ),
        (
            "d3d8 = wined3d (from /Users/me/dist/wine/lib/wine/d3d8/wined3d), WINE_COMPATDB line \
             1: mtld3d needs d3d9 = mtld3d, the process has d3d9 = wined3d",
            D3d8::Wined3d,
        ),
    ] {
        let text = format!("compatdb: d3d8_test.exe [i386]\ncompatdb:   {line}\n");
        assert_eq!(
            Processes::parse(&text).d3d8("d3d8_test.exe"),
            Ok(tree),
            "{line}"
        );
    }
    let line = "d3d8 = wined3d, unset (upstream: wined3d): no tree, neither implementation has a \
                64-bit d3d8.dll";
    let text = format!("compatdb: a.exe [x86_64 (arm64ec)]\ncompatdb:   {line}\n");
    assert_eq!(
        Processes::parse(&text).d3d8("a.exe"),
        Err(ImplError::NotApplied(line.to_owned()))
    );
    // A block from a compatdb.so without the key has no line.
    assert_eq!(
        Processes::parse(WHOLE).d3d8("ddraw_test.exe"),
        Err(ImplError::NoLine)
    );
}

#[test]
fn an_unset_opengl_is_apple_s_and_a_missing_hook_is_not_applied() {
    let unset = "compatdb: a.exe [aarch64] company=\"Valve\"\ncompatdb:   opengl = unset \
                 (upstream: Apple's OpenGL), reset by WINE_COMPATDB line 2\n";
    assert_eq!(Processes::parse(unset).opengl("a.exe"), Ok(OpenGl::Cgl));
    let line = "opengl = egl, built-in for exe=a.exe: ntdll lacks set_compat_opengl, ignored";
    let text = format!("compatdb: a.exe [aarch64]\ncompatdb:   {line}\n");
    assert_eq!(
        Processes::parse(&text).opengl("a.exe"),
        Err(ImplError::NotApplied(line.to_owned()))
    );
}

#[test]
fn emulate_modeset_is_a_rule_s_value_or_the_registry_s() {
    for (line, value) in [
        ("emulate_modeset = true, built-in", Some(true)),
        ("emulate_modeset = false, WINE_COMPATDB line 1", Some(false)),
        (
            "emulate_modeset = unset (upstream: the registry's EmulateModeset, otherwise off: a \
             mode change switches the display), reset by WINE_COMPATDB line 1",
            None,
        ),
    ] {
        let text = format!("compatdb: a.exe [i386]\ncompatdb:   {line}\n");
        assert_eq!(
            Processes::parse(&text).emulate_modeset("a.exe"),
            Ok(value),
            "{line}"
        );
    }
    let line = "emulate_modeset = true, built-in: ntdll lacks set_compat_emulate_modeset, ignored";
    let text = format!("compatdb: a.exe [i386]\ncompatdb:   {line}\n");
    assert_eq!(
        Processes::parse(&text).emulate_modeset("a.exe"),
        Err(ImplError::NotApplied(line.to_owned()))
    );
    let text = "compatdb: a.exe [i386]\ncompatdb:   emulate_modeset = yes, built-in\n";
    assert_eq!(
        Processes::parse(text).emulate_modeset("a.exe"),
        Err(ImplError::Unknown(String::from(
            "emulate_modeset = yes, built-in"
        )))
    );
    assert_eq!(
        Processes::parse(PASS).emulate_modeset("d3d11_test.exe"),
        Ok(Some(true))
    );
    // A block from a compatdb.so without the key has no line.
    assert_eq!(
        Processes::parse(WHOLE).emulate_modeset("ddraw_test.exe"),
        Err(ImplError::NoLine)
    );
}

#[test]
fn the_wined3d_renderer_is_unset_or_named() {
    assert_eq!(Processes::parse(PASS).wined3d("d3d11_test.exe"), Ok(None));
    for (line, renderer) in [
        ("wined3d = vulkan, WINE_COMPATDB line 1", Wined3d::Vulkan),
        ("wined3d = gl, built-in for exe=a.exe", Wined3d::Gl),
        (
            "wined3d = vulkan, from the inherited WINE_D3D_CONFIG",
            Wined3d::Vulkan,
        ),
    ] {
        let text = format!("compatdb: a.exe [i386]\ncompatdb:   {line}\n");
        assert_eq!(
            Processes::parse(&text).wined3d("a.exe"),
            Ok(Some(renderer)),
            "{line}"
        );
    }
    let text = "compatdb: a.exe [i386]\ncompatdb:   wined3d = metal, built-in\n";
    assert_eq!(
        Processes::parse(text).wined3d("a.exe"),
        Err(ImplError::Unknown(String::from(
            "wined3d = metal, built-in"
        )))
    );
}

/// A line without indent that is no header ends the block, so the lines
/// after it belong to no process.
#[test]
fn a_line_that_is_no_header_ends_the_block() {
    let text = "compatdb: a.exe [i386]\ncompatdb: required ntdll symbols missing, doing \
                nothing\ncompatdb:   dxgi = dxmt (from /x), built-in\n";
    assert_eq!(Processes::parse(text).dxgi("a.exe"), Err(ImplError::NoLine));
    assert_eq!(
        header_exe("My Game.exe [x86_64 (arm64ec)]"),
        Some("My Game.exe")
    );
    assert_eq!(header_exe("[i386]"), None);
    assert_eq!(header_exe("a.exe [arm]"), None);
}

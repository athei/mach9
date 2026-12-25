use super::*;

fn unit<'c>(config: &'c Config, exe: &str, name: &str) -> &'c Unit {
    config
        .exes
        .iter()
        .find(|e| e.name == exe)
        .and_then(|e| e.units.iter().find(|u| u.name == name))
        .expect("the unit is configured")
}

fn wrapping(unit: &Unit) -> &Wrapping {
    match &unit.selection {
        Selection::Wrapped(wrapping) => wrapping,
        Selection::Whole => panic!("{} runs as a whole", unit.name),
    }
}

/// The value of `NAME="..."` in the shell file `file`, read as `text`.
fn shell_value<'t>(text: &'t str, file: &str, name: &str) -> &'t str {
    let prefix = format!("{name}=\"");
    text.lines()
        .find_map(|line| line.strip_prefix(&prefix))
        .and_then(|rest| rest.strip_suffix('"'))
        .unwrap_or_else(|| panic!("{file} sets no {name}"))
}

/// The exes and their PE directories are what the bundle builds:
/// `WINE_TESTS` of `bin/lib/wine-tests.sh` without d3d9 and d3d8, which
/// mtld3d's own runner covers, each built for the directories its
/// `:<pe-dir>,...` names or else for every `TEST_PE_DIRS` of
/// `bin/lib/profile.sh`.
#[test]
fn the_builtin_config_matches_the_wine_tests_of_wine_tests_sh() {
    let bin = concat!(env!("CARGO_MANIFEST_DIR"), "/../bin/lib");
    let profile = std::fs::read_to_string(format!("{bin}/profile.sh")).unwrap();
    let wine_tests = std::fs::read_to_string(format!("{bin}/wine-tests.sh")).unwrap();
    let all_dirs: Vec<&str> = shell_value(&profile, "profile.sh", "TEST_PE_DIRS")
        .split_whitespace()
        .collect();
    let built: Vec<(&str, Vec<&str>)> = shell_value(&wine_tests, "wine-tests.sh", "WINE_TESTS")
        .split_whitespace()
        .map(|entry| match entry.split_once(':') {
            Some((name, dirs)) => (name, dirs.split(',').collect()),
            None => (entry, all_dirs.clone()),
        })
        .filter(|(name, _)| !["d3d9", "d3d8"].contains(name))
        .collect();
    let config = Config::builtin().unwrap();
    let configured: Vec<(&str, Vec<&str>)> = config
        .exes
        .iter()
        .filter(|exe| exe.program == Program::Wine)
        .map(|exe| {
            (
                exe.name.as_str(),
                exe.pe_dirs.iter().map(PeDir::as_str).collect(),
            )
        })
        .collect();
    assert_eq!(configured, built);
}

#[test]
fn defaults_fill_in_the_file_and_the_key_position() {
    let config = Config::builtin().unwrap();
    let d3d11 = unit(&config, "d3d11", "d3d11");
    assert_eq!(d3d11.file, "dlls/d3d11/tests/d3d11.c");
    let helpers = &wrapping(d3d11).dispatch;
    assert_eq!((helpers[0].args, helpers[0].key), (1, 1));
    let range = helpers
        .iter()
        .find(|h| h.name == "queue_for_each_feature_level_in_range")
        .unwrap();
    assert_eq!((range.args, range.key), (3, 3));
    assert_eq!(
        unit(&config, "d3d10", "reflection").file,
        "dlls/d3dcompiler_43/tests/reflection.c"
    );
    let prefixes: Vec<&str> = wrapping(unit(&config, "dxgi", "dxgi"))
        .dispatch
        .iter()
        .map(|h| h.prefix.as_str())
        .collect();
    assert_eq!(prefixes, ["", "d3d10:", "d3d12:"]);
    let dxgi = unit(&config, "dxgi", "dxgi");
    assert!(dxgi.runs_on_d3d12("d3d12:test_swapchain_present"));
    assert!(!dxgi.runs_on_d3d12("d3d10:test_swapchain_present"));
    assert!(!dxgi.runs_on_d3d12("test_adapter_luid"));
}

/// A config with one exe and one unit whose body is `unit`.
fn one_unit(unit: &str) -> String {
    format!("[[exe]]\nname = \"x\"\ndir = \"dlls/x/tests\"\n\n[[exe.unit]]\nname = \"x\"\n{unit}\n")
}

#[test]
fn mistakes_in_the_config_are_errors() {
    for (unit, expected) in [
        ("colour = 1", "unit x/x: unknown key `colour`"),
        (
            "dispatch = [{ name = \"f\", args = 2, key = 3 }]",
            "`key` of f is 3, past its 2 arguments",
        ),
        (
            "dispatch = [{ name = \"f\", key = 0 }]",
            "`key` of f must be a positive integer",
        ),
        (
            "dispatch = [{ name = \"f\", prefix = \"a,b:\" }]",
            "`prefix` of f must be a C name followed by `:`",
        ),
        (
            "dispatch = [{ name = \"f\", prefix = \"d3d10\" }]",
            "`prefix` of f must be a C name followed by `:`",
        ),
        (
            "dispatch = [{ name = \"f\", prefix = \"a:b:\" }]",
            "`prefix` of f must be a C name followed by `:`",
        ),
        (
            "dispatch = [{ name = \"f\", argc = 1 }]",
            "unknown dispatch key `argc`",
        ),
        (
            "dispatch = [{ name = \"f\", prefix = \"a:\", d3d12 = 1 }]",
            "`d3d12` of f must be a boolean",
        ),
        (
            "dispatch = [{ name = \"f\", d3d12 = true }]",
            "`d3d12` of f needs a `prefix`",
        ),
        (
            "whole = true\nsetup = [\"f\"]",
            "a whole unit takes no `dispatch`, `setup`, `tests` or `excluded`",
        ),
        (
            "whole = true\ntests = [\"f\"]",
            "a whole unit takes no `dispatch`, `setup`, `tests` or `excluded`",
        ),
        (
            "whole = true\nexcluded = [{ key = \"f\", reason = \"r\" }]",
            "a whole unit takes no `dispatch`, `setup`, `tests` or `excluded`",
        ),
        (
            "excluded = [\"f\"]",
            "unit x/x: an `excluded` entry must be an inline table",
        ),
        (
            "excluded = [{ key = \"f\" }]",
            "an `excluded` entry needs a `reason` that is a non-empty string",
        ),
        (
            "excluded = [{ key = \"f\", reason = \"\" }]",
            "an `excluded` entry needs a `reason` that is a non-empty string",
        ),
        (
            "excluded = [{ key = \"f\", reason = \"r\", leg = \"i386\" }]",
            "unknown excluded key `leg`",
        ),
        (
            "excluded = [{ key = \"f\", reason = \"r\" }, { key = \"f\", reason = \"s\" }]",
            "duplicate excluded key of unit x/x f",
        ),
        ("setup = [\"f\", \"f\"]", "duplicate setup of unit x/x f"),
        (
            "setup = [\"not a name\"]",
            "`setup` holds a value that is not a valid name",
        ),
        ("tests = [\"f\", \"f\"]", "duplicate tests of unit x/x f"),
        (
            "dispatch = [{ name = \"f\" }]\nsetup = [\"f\"]",
            "f is both setup and a dispatch helper",
        ),
        (
            "setup = [\"f\"]\ntests = [\"f\"]",
            "f is in `tests` and also setup or a dispatch helper",
        ),
        (
            "dispatch = [{ name = \"f\" }]\ntests = [\"f\"]",
            "f is in `tests` and also setup or a dispatch helper",
        ),
    ] {
        let error = Config::parse(&one_unit(unit)).err().unwrap_or_default();
        assert!(error.contains(expected), "{unit}: {error}");
    }
}

#[test]
fn pe_dirs_take_only_the_bundle_directories() {
    let with = |pe_dirs: &str| {
        Config::parse(&format!(
            "[[exe]]\nname = \"x\"\ndir = \"d\"\npe_dirs = {pe_dirs}\n\n[[exe.unit]]\nname = \"x\"\n"
        ))
    };
    let config = with("[\"x86_64-windows\"]").unwrap();
    let dirs: Vec<&str> = config.exes[0].pe_dirs.iter().map(PeDir::as_str).collect();
    assert_eq!(dirs, ["x86_64-windows"]);
    for (pe_dirs, expected) in [
        ("[\"arm64ec-windows\"]", "holds \"arm64ec-windows\""),
        ("[]", "`pe_dirs` is empty"),
        (
            "[\"i386-windows\", \"i386-windows\"]",
            "duplicate pe_dirs of exe x i386-windows",
        ),
        ("\"i386-windows\"", "`pe_dirs` must be an array"),
    ] {
        let error = with(pe_dirs).err().unwrap_or_default();
        assert!(error.contains(expected), "{pe_dirs}: {error}");
    }
}

/// The DXGI-family tests need DXMT, the OpenGL and wined3d ones Mesa's EGL
/// with wined3d on OpenGL, and vulkan-1, dinput, user32 and `ws2_32` nothing.
#[test]
fn the_builtin_config_expects_the_default_implementations() {
    let config = Config::builtin().unwrap();
    for exe in &config.exes {
        let expect = &exe.expect;
        let got = (expect.dxgi, expect.opengl, expect.wined3d);
        let wanted = match exe.name.as_str() {
            "d3d10" | "d3d10_1" | "d3d10core" | "d3d11" | "d3d12" | "dxgi" | "d2d1"
            | VKD3D_PROTON => (Some(Dxgi::DxmtVkd3d), None, None),
            MULLION => (Some(Dxgi::DxmtMullion), None, None),
            "ddraw" => (None, Some(OpenGl::Egl), Some(Wined3d::Gl)),
            "opengl32" => (None, Some(OpenGl::Egl), None),
            "vulkan-1" | "dinput" | "user32" | "ws2_32" => (None, None, None),
            other => panic!("no expectation for {other}"),
        };
        assert_eq!(got, wanted, "{}", exe.name);
    }
}

#[test]
fn the_vkd3d_proton_and_mullion_suites_follow_the_wine_tests() {
    let config = Config::builtin().unwrap();
    let [.., vkd3d, mullion] = &config.exes[..] else {
        panic!("too few suites");
    };
    assert_eq!(vkd3d.name, VKD3D_PROTON);
    assert_eq!(vkd3d.program, Program::Vkd3dProton);
    assert_eq!(vkd3d.pe_dirs, [PeDir::X86_64]);
    let units: Vec<&str> = vkd3d.units.iter().map(|unit| unit.name.as_str()).collect();
    assert_eq!(units, ["d3d12"]);
    assert_eq!(mullion.name, MULLION);
    assert_eq!(mullion.program, Program::Mullion);
    assert_eq!(mullion.pe_dirs, [PeDir::Aarch64]);
    assert!(mullion.fresh_prefix);
    let units: Vec<&str> = mullion
        .units
        .iter()
        .map(|unit| unit.name.as_str())
        .collect();
    assert_eq!(units, ["native", "native_metal3"]);
    let others = &config.exes[..config.exes.len() - 2];
    assert!(others.iter().all(|exe| exe.program == Program::Wine));
}

#[test]
fn expect_takes_compatdb_values_only() {
    let with = |expect: &str| {
        Config::parse(&format!(
            "[[exe]]\nname = \"x\"\ndir = \"d\"\nexpect = {expect}\n\n[[exe.unit]]\nname = \"x\"\n"
        ))
    };
    let config = with("{ opengl = \"cgl\", wined3d = \"vulkan\" }").unwrap();
    assert_eq!(config.exes[0].expect.opengl, Some(OpenGl::Cgl));
    assert_eq!(config.exes[0].expect.wined3d, Some(Wined3d::Vulkan));
    assert_eq!(config.exes[0].expect.dxgi, None);
    let config = with("{ dxgi = \"DXMT\" }").unwrap();
    assert_eq!(config.exes[0].expect.dxgi, Some(Dxgi::DxmtVkd3d));
    for (expect, error) in [
        ("{ dxgi = \"metal\" }", "exe x: `expect.dxgi`: "),
        ("{ d3d9 = \"mtld3d\" }", "unknown key `expect.d3d9`"),
        ("{ d3d8 = \"mtld3d\" }", "unknown key `expect.d3d8`"),
        ("{ opengl = 1 }", "`expect.opengl` must be a string"),
        ("\"dxmt\"", "`expect` must be a table"),
    ] {
        let message = with(expect).err().unwrap_or_default();
        assert!(message.contains(error), "{expect}: {message}");
    }
}

#[test]
fn unlisted_names_are_no_units() {
    let with = |unlisted: &str| {
        Config::parse(&format!(
            "[[exe]]\nname = \"x\"\ndir = \"d\"\nunlisted = {unlisted}\n\n[[exe.unit]]\nname = \"x\"\n"
        ))
    };
    let config = with("[\"msg\", \"win\"]").unwrap();
    let exe = &config.exes[0];
    assert_eq!(exe.unlisted, ["msg", "win"]);
    let units: Vec<&str> = exe.units.iter().map(|u| u.name.as_str()).collect();
    assert_eq!(units, ["x"]);
    let config = Config::parse(&one_unit("")).unwrap();
    assert_eq!(config.exes[0].unlisted, Vec::<String>::new());
    for (unlisted, expected) in [
        ("[\"x\"]", "exe x: x is both a unit and unlisted"),
        ("[\"msg\", \"msg\"]", "duplicate unlisted of exe x msg"),
        (
            "[\"not a name\"]",
            "`unlisted` holds a value that is not a valid name",
        ),
        ("\"msg\"", "`unlisted` must be an array of names"),
    ] {
        let error = with(unlisted).err().unwrap_or_default();
        assert!(error.contains(expected), "{unlisted}: {error}");
    }
}

/// The builtin user32 exe runs only its display units, as wholes.
#[test]
fn user32_runs_only_monitor_and_sysparams() {
    let config = Config::builtin().unwrap();
    let user32 = config.exes.iter().find(|e| e.name == "user32").unwrap();
    let units: Vec<(&str, bool)> = user32
        .units
        .iter()
        .map(|u| (u.name.as_str(), matches!(u.selection, Selection::Whole)))
        .collect();
    assert_eq!(units, [("monitor", true), ("sysparams", true)]);
    assert_eq!(user32.unlisted.len(), 22);
}

#[test]
fn fresh_prefix_is_a_boolean_and_off_by_default() {
    let with = |value: &str| {
        Config::parse(&format!(
            "[[exe]]\nname = \"x\"\ndir = \"d\"\nfresh_prefix = {value}\n\n[[exe.unit]]\nname = \"x\"\n"
        ))
    };
    assert!(with("true").unwrap().exes[0].fresh_prefix);
    assert!(!with("false").unwrap().exes[0].fresh_prefix);
    assert!(!Config::parse(&one_unit("")).unwrap().exes[0].fresh_prefix);
    let error = with("\"yes\"").err().unwrap_or_default();
    assert!(
        error.contains("exe x: `fresh_prefix` must be true or false"),
        "{error}"
    );
}

#[test]
fn no_game_controller_is_a_boolean_and_off_by_default() {
    let with = |value: &str| {
        Config::parse(&format!(
            "[[exe]]\nname = \"x\"\ndir = \"d\"\nno_game_controller = {value}\n\n[[exe.unit]]\nname = \"x\"\n"
        ))
    };
    assert!(with("true").unwrap().exes[0].no_game_controller);
    assert!(!with("false").unwrap().exes[0].no_game_controller);
    assert!(!Config::parse(&one_unit("")).unwrap().exes[0].no_game_controller);
    let error = with("1").err().unwrap_or_default();
    assert!(
        error.contains("exe x: `no_game_controller` must be true or false"),
        "{error}"
    );
}

#[test]
fn needs_activation_names_functions_or_the_whole_unit() {
    let with = |rest: &str| Config::parse(&one_unit(rest));
    let needs = |rest: &str| {
        with(rest).unwrap().exes[0].units[0]
            .needs_activation
            .clone()
    };
    assert_eq!(needs(""), Vec::<String>::new());
    assert_eq!(
        needs("needs_activation = [\"test_a\", \"d3d10:test_b\"]"),
        ["test_a", "d3d10:test_b"]
    );
    assert_eq!(needs("whole = true\nneeds_activation = [\"*\"]"), ["*"]);
    for wrong in [
        "needs_activation = [\"*\"]",
        "needs_activation = [\"\"]",
        "needs_activation = true",
        "whole = true\nneeds_activation = [\"test_a\"]",
    ] {
        let error = with(wrong).err().unwrap_or_default();
        assert!(error.contains("`needs_activation`"), "{wrong}: {error}");
    }
    let error = with("needs_activation = [\"test_a\", \"test_a\"]")
        .err()
        .unwrap_or_default();
    assert!(error.contains("duplicate needs_activation"), "{error}");
}

#[test]
fn duplicate_units_and_exes_are_errors() {
    let unit = one_unit("");
    let twice = format!("{unit}\n[[exe.unit]]\nname = \"x\"\n");
    let error = Config::parse(&twice).err().unwrap_or_default();
    assert!(error.contains("duplicate unit of exe x x"), "{error}");

    let error = Config::parse(&format!("{unit}\n{unit}"))
        .err()
        .unwrap_or_default();
    assert!(error.contains("duplicate executable x"), "{error}");

    let error = Config::parse("[[exe]]\nname = \"a b\"\ndir = \"d\"\n")
        .err()
        .unwrap_or_default();
    assert!(error.contains("a name holds only"), "{error}");
}

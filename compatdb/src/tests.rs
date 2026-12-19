use compatdb_core::{
    Argument, D3d9, DllOverride, Dxgi, ENV_VAR, EnvName, FILE_ENV_VAR, runtime::linger_at_exit,
};

use super::*;

/// What a test returns, so a missing value fails it through `?` rather
/// than a panic in the test body.
type TestResult = Result<(), Box<dyn std::error::Error>>;

#[test]
fn a_native_arm64_program_gets_dxmt_and_mtld3d_and_either_tree_a_rule_asks_for() {
    let native = Arch::Aarch64;
    // The built-in rules give it dxmt and mtld3d, as an x86 program.
    let game = Table::builtin().resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(effective_dxgi(game.dxgi(), native), Dxgi::Dxmt);
    assert_eq!(effective_d3d9(game.d3d9(), native), D3d9::Mtld3d);
    // Without a rule, wined3d, as in upstream Wine.
    assert_eq!(effective_dxgi(None, native), Dxgi::Wined3d);
    assert_eq!(effective_d3d9(None, native), D3d9::Wined3d);
    // Every tree of each family is what it gets when a rule asks for it.
    for &requested in Dxgi::ALL {
        assert_eq!(effective_dxgi(Some(requested), native), requested);
    }
    for requested in [D3d9::Mtld3d, D3d9::Wined3d] {
        assert_eq!(effective_d3d9(Some(requested), native), requested);
    }
}

/// The built-in rules give every process mtld3d's D3D8, which it gets only
/// beside mtld3d's D3D9; the d3d8 line says why when it does not.
#[test]
fn the_d3d8_line_says_why_a_process_does_not_get_mtld3d() -> TestResult {
    let game = Table::builtin().resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.d3d8(), Some(D3d8::Mtld3d));
    assert_eq!(scalar_source(&game, Scalar::D3d8), "built-in");
    let d3d9 = effective_d3d9(game.d3d9(), Arch::I386);
    let asked = effective_d3d8(game.d3d8(), Arch::I386);
    assert_eq!(
        (asked, d3d8_tree(asked, d3d9)),
        (D3d8::Mtld3d, D3d8::Mtld3d)
    );
    assert_eq!(d3d8_note(asked, d3d8_tree(asked, d3d9), d3d9), "");

    let table = Table::parse_strict(
        "exe=game.exe;d3d8=mtld3d\nexe=old.exe;d3d8=mtld3d;d3d9=wined3d\nexe=d3d9.exe;d3d9=wined3d",
    )?
    .with_builtin();
    let version = VersionInfo::default();
    let game = table.resolve("game.exe", &version, None);
    let d3d9 = effective_d3d9(game.d3d9(), Arch::I386);
    let asked = effective_d3d8(game.d3d8(), Arch::I386);
    assert_eq!(
        (asked, d3d8_tree(asked, d3d9)),
        (D3d8::Mtld3d, D3d8::Mtld3d)
    );
    assert_eq!(d3d8_note(asked, d3d8_tree(asked, d3d9), d3d9), "");

    // A rule that moves D3D9 to wined3d moves the built-in D3D8 with it.
    let moved = table.resolve("d3d9.exe", &version, None);
    let d3d9 = effective_d3d9(moved.d3d9(), Arch::I386);
    let asked = effective_d3d8(moved.d3d8(), Arch::I386);
    assert_eq!(scalar_source(&moved, Scalar::D3d8), "built-in");
    assert_eq!(d3d8_tree(asked, d3d9), D3d8::Wined3d);
    assert_eq!(
        d3d8_note(asked, d3d8_tree(asked, d3d9), d3d9),
        ": mtld3d needs d3d9 = mtld3d, the process has d3d9 = wined3d"
    );

    let old = table.resolve("old.exe", &version, None);
    let d3d9 = effective_d3d9(old.d3d9(), Arch::I386);
    let asked = effective_d3d8(old.d3d8(), Arch::I386);
    assert_eq!(d3d8_tree(asked, d3d9), D3d8::Wined3d);
    assert_eq!(
        d3d8_note(asked, d3d8_tree(asked, d3d9), d3d9),
        ": mtld3d needs d3d9 = mtld3d, the process has d3d9 = wined3d"
    );

    assert_eq!(
        d3d8_no_tree_line(D3d8::Mtld3d, &scalar_source(&old, Scalar::D3d8)),
        "  d3d8 = mtld3d, WINE_COMPATDB line 2: no tree, neither implementation has a 64-bit \
         d3d8.dll"
    );
    assert_eq!(
        d3d8_no_tree_line(D3d8::Mtld3d, &scalar_source(&moved, Scalar::D3d8)),
        "  d3d8 = mtld3d, built-in: no tree, neither implementation has a 64-bit d3d8.dll"
    );
    Ok(())
}

/// The source of the built-in rule for World of Warcraft, as the log
/// names it.
fn wow() -> Origin {
    Origin::BuiltInFor("WoW.exe (Blizzard Entertainment, World of Warcraft, WoW.exe)".into())
}

#[test]
fn the_env_line_of_a_profiled_process_says_what_fex_gets() {
    let name = "FEX_EXTENDEDDEBUGINFO";
    // The line of a process whose block is `block` and whose variable reads
    // `value` from either environment.
    let line = |block: &str, value: Option<&str>| {
        let block: Vec<u16> = block.encode_utf16().collect();
        let mut resolution = Table::builtin().resolve("game.exe", &VersionInfo::default(), None);
        resolution.fold_profiler_env(&block, |_| None);
        let steps = resolution.env_steps(|variable| value.is_some() && variable == name);
        steps
            .iter()
            .find(|step| step.entry.name().as_str() == name)
            .map(|step| env_line(step, value, env_value(&block, name).is_some()))
    };
    let set = Some("  env FEX_EXTENDEDDEBUGINFO=1, WINE_PROF_SERVICE: set");
    assert_eq!(line("OTHER=x\0\0", None).as_deref(), set);
    // Only the unix environment has it, which FEX does not read.
    assert_eq!(line("OTHER=x\0\0", Some("1")).as_deref(), set);
    assert_eq!(
        line("FEX_EXTENDEDDEBUGINFO=0\0\0", Some("0")).as_deref(),
        Some(
            "  env FEX_EXTENDEDDEBUGINFO=1, WINE_PROF_SERVICE: \
             left alone, the process has FEX_EXTENDEDDEBUGINFO=0"
        )
    );
}

#[test]
fn the_wined3d_line_names_the_renderer() {
    let unset = source(Key::Wined3d, None, None);
    let line = Origin::Line(2);
    // A renderer a rule set wins the line over any config, and reads like
    // any other setting.
    for config in [None, Some(("renderer=vulkan", None))] {
        assert_eq!(
            wined3d_line(Some(Wined3d::Gl), &line.label(), None, config),
            "  wined3d = gl, WINE_COMPATDB line 2"
        );
    }
    assert_eq!(
        wined3d_line(Some(Wined3d::Vulkan), &wow().label(), None, None),
        "  wined3d = vulkan, built-in for WoW.exe (Blizzard Entertainment, World of \
         Warcraft, WoW.exe)"
    );
    // Not set: what a config asks for, inherited or from a rule's env,
    // else what upstream Wine does, which may still come from the
    // registry.
    assert_eq!(
        wined3d_line(None, &unset, None, Some(("csmt=0,renderer=vulkan", None))),
        "  wined3d = vulkan, from the inherited WINE_D3D_CONFIG"
    );
    assert_eq!(
        wined3d_line(None, &unset, None, Some(("renderer=vulkan", Some(&line)))),
        "  wined3d = vulkan, from the WINE_D3D_CONFIG of WINE_COMPATDB line 2"
    );
    assert_eq!(
        wined3d_line(
            None,
            &unset,
            None,
            Some(("renderer=vulkan", Some(&Origin::BuiltIn)))
        ),
        "  wined3d = vulkan, from the WINE_D3D_CONFIG of built-in"
    );
    for config in [None, Some(("", None)), Some(("csmt=0", Some(&line)))] {
        assert_eq!(
            wined3d_line(None, &unset, None, config),
            format!("  wined3d = {unset}")
        );
    }
    // A reset says so, with or without a config that asks for a
    // renderer.
    let reset = source(Key::Wined3d, None, Some(&line));
    assert_eq!(
        wined3d_line(None, &reset, Some(&line), None),
        format!(
            "  wined3d = unset (upstream: {}), reset by WINE_COMPATDB line 2",
            upstream(Key::Wined3d)
        )
    );
    assert_eq!(
        wined3d_line(None, &reset, Some(&line), Some(("renderer=vulkan", None))),
        "  wined3d = vulkan, from the inherited WINE_D3D_CONFIG, reset by WINE_COMPATDB line 2"
    );
    assert_eq!(
        wined3d_line(
            None,
            &reset,
            Some(&line),
            Some(("renderer=gl", Some(&Origin::Line(3))))
        ),
        "  wined3d = gl, from the WINE_D3D_CONFIG of WINE_COMPATDB line 3, reset by \
         WINE_COMPATDB line 2"
    );
}

#[test]
fn a_reset_scalar_and_a_default_dll_override_say_which_line_reset_them() {
    assert_eq!(
        source(Key::DpiAware, None, Some(&Origin::Line(3))),
        format!(
            "unset (upstream: {}), reset by WINE_COMPATDB line 3",
            upstream(Key::DpiAware)
        )
    );
    // A value set after the reset is what the line shows.
    assert_eq!(
        source(Key::DpiAware, Some(&Origin::Line(4)), None),
        "WINE_COMPATDB line 4"
    );
    let reset = |removed: Vec<Origin>| DllOverrideReset {
        module: "mscoree".into(),
        by: Origin::Line(1),
        removed,
    };
    assert_eq!(
        dll_reset_line(&reset(vec![Origin::BuiltIn])),
        "  dll_overrides mscoree=default, WINE_COMPATDB line 1: removes the override from \
         built-in"
    );
    assert_eq!(
        dll_reset_line(&reset(vec![Origin::BuiltIn, wow()])),
        "  dll_overrides mscoree=default, WINE_COMPATDB line 1: removes the override from \
         built-in; built-in for WoW.exe (Blizzard Entertainment, World of Warcraft, WoW.exe)"
    );
    assert_eq!(
        dll_reset_line(&reset(Vec::new())),
        "  dll_overrides mscoree=default, WINE_COMPATDB line 1: no override to remove"
    );
}

#[test]
fn the_list_and_env_lines_name_the_source_of_each_entry_and_what_happened() -> TestResult {
    assert_eq!(
        list_line(Key::Arguments, &[] as &[String], &[], Applied::Each(&[])),
        "  arguments = unset (upstream: the command line the process was started with)"
    );
    let args = ["--in-process-gpu".to_string(), "-x".to_string()];
    let from = [wow(), Origin::Line(1)];
    assert_eq!(
        list_line(Key::Arguments, &args, &from, Applied::Each(&[false, true])),
        "  arguments = --in-process-gpu (built-in for WoW.exe (Blizzard Entertainment, \
         World of Warcraft, WoW.exe), already present); -x (WINE_COMPATDB line 1, \
         appended)"
    );
    assert_eq!(
        list_line(
            Key::Arguments,
            &["-x"],
            &[Origin::Line(1)],
            Applied::Skipped("Chromium crashpad handler")
        ),
        "  arguments = -x (WINE_COMPATDB line 1, skipped: Chromium crashpad handler)"
    );
    assert_eq!(
        list_line(
            Key::DllOverrides,
            &[DllOverride::new("mscoree,mshtml=")?],
            &[Origin::BuiltIn],
            Applied::Always
        ),
        "  dll_overrides = mscoree,mshtml= (built-in)"
    );
    let name = EnvName::new("FEX_X87REDUCEDPRECISION")?;
    let one = EnvEntry::new(name.clone(), "1")?;
    let removal = EnvEntry::remove(name);
    let step = |value: &str, applied, replaced_by: Option<Origin>| EnvStep {
        entry: if value.is_empty() {
            removal.clone()
        } else {
            one.clone()
        },
        origin: Origin::BuiltIn,
        applied,
        replaced_by,
        removes: None,
    };
    assert_eq!(
        env_line(&step("1", true, None), None, false),
        "  env FEX_X87REDUCEDPRECISION=1, built-in: set"
    );
    assert_eq!(
        env_line(&step("", true, None), Some("0"), true),
        "  env FEX_X87REDUCEDPRECISION=, built-in: removed"
    );
    assert_eq!(
        env_line(&step("", true, None), None, false),
        "  env FEX_X87REDUCEDPRECISION=, built-in: not set, nothing to remove"
    );
    // A removal after an earlier entry set the variable undoes that one,
    // whether or not the process had it.
    let undo = EnvStep {
        origin: Origin::Line(3),
        removes: Some(Origin::BuiltIn),
        ..step("", true, None)
    };
    assert_eq!(
        env_line(&undo, None, false),
        "  env FEX_X87REDUCEDPRECISION=, WINE_COMPATDB line 3: removes the value from \
         built-in"
    );
    assert_eq!(
        env_line(&step("1", false, None), Some("0"), true),
        "  env FEX_X87REDUCEDPRECISION=1, built-in: left alone, the process has \
         FEX_X87REDUCEDPRECISION=0"
    );
    // A value only the unix environment has, as a child started with a
    // block of its own inherits it, goes into the block; an empty one does
    // not.
    assert_eq!(
        env_line(&step("1", false, None), Some("0"), false),
        "  env FEX_X87REDUCEDPRECISION=1, built-in: left alone, the unix environment has \
         FEX_X87REDUCEDPRECISION=0, which goes into the environment block"
    );
    assert_eq!(
        env_line(&step("1", false, None), Some(""), false),
        "  env FEX_X87REDUCEDPRECISION=1, built-in: left alone, the process has \
         FEX_X87REDUCEDPRECISION="
    );
    assert_eq!(
        env_line(&step("1", true, Some(Origin::Line(2))), None, false),
        "  env FEX_X87REDUCEDPRECISION=1, built-in: replaced by a later entry from \
         WINE_COMPATDB line 2"
    );
    assert_eq!(
        env_line(&step("1", true, Some(wow())), None, false),
        "  env FEX_X87REDUCEDPRECISION=1, built-in: replaced by a later entry from \
         built-in for WoW.exe (Blizzard Entertainment, World of Warcraft, WoW.exe)"
    );
    Ok(())
}

#[test]
fn an_arguments_override_line_names_what_it_dropped() -> TestResult {
    let dropped = ArgumentsDropped {
        by: Origin::Line(1),
        entries: vec![
            (Argument::new("--in-process-gpu")?, wow()),
            (Argument::new("-x")?, Origin::BuiltIn),
        ],
    };
    assert_eq!(
        dropped_line(&dropped),
        "  arguments_override, WINE_COMPATDB line 1: dropped --in-process-gpu (built-in \
         for WoW.exe (Blizzard Entertainment, World of Warcraft, WoW.exe)); -x (built-in)"
    );
    Ok(())
}

#[test]
fn an_unset_line_says_what_upstream_wine_does() {
    assert_eq!(
        unset_line(Key::Gcmouse),
        "  gcmouse = unset (upstream: on, GameController's movement)"
    );
    assert_eq!(
        unset_line(Key::EmulateModeset),
        "  emulate_modeset = unset (upstream: the registry's EmulateModeset, otherwise off: a \
         mode change switches the display)"
    );
    assert_eq!(
        unset_line(Key::ForceNx),
        "  force_nx = unset (upstream: no-execute off when the executable or a DLL lacks the \
         NX_COMPAT flag)"
    );
    assert_eq!(
        unset_line(Key::OpenGl),
        "  opengl = unset (upstream: Apple's OpenGL)"
    );
    assert_eq!(
        unset_line(Key::Env),
        "  env = unset (upstream: the environment the process was started with)"
    );
    assert_eq!(source(Key::Dxgi, None, None), "unset (upstream: wined3d)");
    assert_eq!(source(Key::Dxgi, Some(&Origin::BuiltIn), None), "built-in");
    assert_eq!(
        source(Key::Dxgi, Some(&Origin::Line(4)), None),
        "WINE_COMPATDB line 4"
    );
    // Every key the log prints a line for says what upstream Wine does.
    for scalar in Scalar::ALL {
        assert!(!upstream(scalar.key()).is_empty(), "{scalar}");
    }
    for key in [Key::DllOverrides, Key::Arguments, Key::Env] {
        assert!(!upstream(key).is_empty(), "{key}");
    }
}

#[test]
fn the_metal_hud_and_debug_channels_lines_name_value_and_source() -> TestResult {
    let table = Table::parse_strict(
        "exe=game.exe;metal_hud=true;debug_channels=+relay;debug_channels=-heap\n\
         exe=tool.exe;metal_hud=default",
    )?
    .with_builtin();
    let none = VersionInfo::default();
    let game = table.resolve("game.exe", &none, None);
    assert_eq!(
        switch_line(&game, Scalar::MetalHud),
        "  metal_hud = true, WINE_COMPATDB line 1"
    );
    assert_eq!(
        debug_channels_line(&game),
        "  debug_channels = +relay (WINE_COMPATDB line 1); -heap (WINE_COMPATDB line 1); \
         logged only: Wine reads WINEDEBUG before compatdb.so loads"
    );
    let other = table.resolve("other.exe", &none, None);
    assert_eq!(
        switch_line(&other, Scalar::MetalHud),
        "  metal_hud = unset (upstream: the MTL_HUD_ variables of the environment the process \
         was started with)"
    );
    assert_eq!(
        debug_channels_line(&other),
        "  debug_channels = unset (upstream: the WINEDEBUG the process was started with)"
    );
    let tool = table.resolve("tool.exe", &none, None);
    assert_eq!(
        switch_line(&tool, Scalar::MetalHud),
        "  metal_hud = unset (upstream: the MTL_HUD_ variables of the environment the process \
         was started with), reset by WINE_COMPATDB line 2"
    );
    Ok(())
}

#[test]
fn the_nvext_line_names_value_and_source() -> TestResult {
    let table = Table::parse_strict(
        "exe=game.exe;nvext=true\n\
         exe=*;nvext=false\n\
         exe=tool.exe;nvext=default",
    )?
    .with_builtin();
    let none = VersionInfo::default();
    let line = |exe: &str| switch_line(&table.resolve(exe, &none, None), Scalar::Nvext);
    assert_eq!(line("game.exe"), "  nvext = true, WINE_COMPATDB line 1");
    assert_eq!(line("other.exe"), "  nvext = false, WINE_COMPATDB line 2");
    assert_eq!(
        line("tool.exe"),
        "  nvext = unset (upstream: the DXMT_ENABLE_NVEXT and MULLION_ENABLE_NVEXT of the \
         environment the process was started with, otherwise off), reset by WINE_COMPATDB line 3"
    );
    let builtin = Table::new().with_builtin();
    assert_eq!(
        switch_line(&builtin.resolve("game.exe", &none, None), Scalar::Nvext),
        "  nvext = unset (upstream: the DXMT_ENABLE_NVEXT and MULLION_ENABLE_NVEXT of the \
         environment the process was started with, otherwise off)"
    );
    Ok(())
}

#[test]
fn the_nvext_line_says_when_ntdll_cannot_take_the_driver_values() -> TestResult {
    let table = Table::parse_strict("exe=game.exe;nvext=true\nexe=other.exe;nvext=false")?;
    let none = VersionInfo::default();
    let line = |exe: &str, hooked| nvext_line(&table.resolve(exe, &none, None), hooked);
    assert_eq!(
        line("game.exe", true),
        "  nvext = true, WINE_COMPATDB line 1"
    );
    assert_eq!(
        line("game.exe", false),
        "  nvext = true, WINE_COMPATDB line 1: ntdll lacks set_compat_nvext, the display \
         adapters keep Wine's driver values"
    );
    assert_eq!(
        line("other.exe", false),
        "  nvext = false, WINE_COMPATDB line 2: ntdll lacks set_compat_nvext, the display \
         adapters keep Wine's driver values"
    );
    // Without a rule nothing goes to ntdll, so the hook does not matter.
    assert_eq!(
        line("tool.exe", false),
        "  nvext = unset (upstream: the DXMT_ENABLE_NVEXT and MULLION_ENABLE_NVEXT of the \
         environment the process was started with, otherwise off)"
    );
    Ok(())
}

#[test]
fn the_linger_line_says_whether_the_app_pid_names_this_process() {
    let pid = std::process::id();
    let app = pid.to_string();
    let line =
        |app_pid: Option<&str>, hooked| linger_line(app_pid, linger_at_exit(app_pid, pid), hooked);
    assert_eq!(
        line(None, true),
        "  linger_at_exit = off, WINE_COMPATDB_APP_PID unset"
    );
    assert_eq!(
        line(Some(&app), true),
        format!("  linger_at_exit = on, WINE_COMPATDB_APP_PID={pid} is this process")
    );
    let other = pid.wrapping_add(1).to_string();
    for hooked in [true, false] {
        assert_eq!(
            line(Some(&other), hooked),
            format!("  linger_at_exit = off, WINE_COMPATDB_APP_PID={other} is another process")
        );
    }
    assert_eq!(
        line(Some(&app), false),
        format!(
            "  linger_at_exit = on, WINE_COMPATDB_APP_PID={pid} is this process: ntdll lacks \
             set_compat_linger_at_exit, ignored"
        )
    );
}

#[test]
fn the_steam_app_line_names_the_variable_and_the_id() {
    assert_eq!(steam_app_line(220), "  SteamAppId = 220");
}

/// A process as [`Process::current`] leaves it, with the environment block
/// `env`. Nothing here reads through the pointers.
fn process(exe: &str, env: &str) -> Process {
    Process {
        params: std::ptr::null_mut(),
        params32: None,
        arch: Arch::X86_64,
        image_path: Vec::new(),
        exe: exe.into(),
        version: VersionInfo::default(),
        cmdline: Vec::new(),
        env: env.encode_utf16().collect(),
    }
}

#[test]
fn a_process_resolves_with_the_app_id_of_its_environment_block() -> TestResult {
    let table = Table::parse_strict("exe=steam:220;gcmouse=false")?.with_builtin();
    let game = process("hl2.exe", "A=1\0SteamAppId=220\0\0");
    assert_eq!(game.steam_app(), Some(220));
    assert_eq!(game.resolve(&table).gcmouse(), Some(false));
    // Steam's own processes have the variable empty.
    let steam = process("steam.exe", "SteamAppId=\0\0");
    assert_eq!(steam.steam_app(), None);
    assert_eq!(steam.resolve(&table).gcmouse(), Some(true));
    // Another app, and no variable at all.
    let other = process("hl2.exe", "SteamAppId=221\0\0");
    assert_eq!(other.resolve(&table).gcmouse(), Some(true));
    let outside = process("hl2.exe", "A=1\0\0");
    assert_eq!(outside.resolve(&table).gcmouse(), Some(true));
    Ok(())
}

#[test]
fn an_ignored_arguments_override_says_so_in_the_log() {
    assert_eq!(
        override_ignored_line(&Origin::Line(2)),
        "  arguments_override, WINE_COMPATDB line 2: ignored, a Steam app id can match more than \
         one program"
    );
}

#[test]
fn the_log_labels_each_arch() {
    assert_eq!(arch_name(Arch::X86_64), "x86_64 (arm64ec)");
    assert_eq!(arch_name(Arch::I386), "i386");
    assert_eq!(arch_name(Arch::Aarch64), "aarch64");
}

#[test]
fn without_wine_compatdb_the_table_is_the_builtin_one() {
    // load_table reads the variables a developer's shell may set; the answer
    // is only predictable without them.
    if std::env::var_os(ENV_VAR).is_some() || std::env::var_os(FILE_ENV_VAR).is_some() {
        return;
    }
    let (table, lines) = load_table();
    assert_eq!(table, Table::builtin());
    assert_eq!(lines, [] as [String; 0]);
}

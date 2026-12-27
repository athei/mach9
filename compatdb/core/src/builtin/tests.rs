use super::*;
use crate::{
    ArgumentsDropped, DllOverrideReset, EnvName, Origin, Resolution, Scalar, ScalarValue, Source,
    Table, VersionInfo, Wined3d,
};

/// What a test returns, so a missing value fails it through `?` rather
/// than a panic in the test body.
type TestResult = Result<(), Box<dyn std::error::Error>>;

/// [`Table::parse_lenient`], with the diagnostics as `compatdb.so` logs
/// them.
fn parse(text: &str) -> (Table, Vec<String>) {
    let (table, diagnostics) = Table::parse_lenient(text);
    (table, diagnostics.iter().map(ToString::to_string).collect())
}

/// Record in `resolution` that the rule `origin` names set `scalar` to
/// `value`, as resolving a more specific rule does.
fn set_by(resolution: &mut Resolution, scalar: Scalar, value: ScalarValue, origin: &Origin) {
    resolution.fold_scalar(scalar, Setting::Set(value), origin);
}

/// The env entries a process gets applied when it already has the
/// variables in `has`, as `NAME=value`, and the names of those left
/// alone.
fn applied(resolution: &Resolution, has: &[&str]) -> (Vec<String>, Vec<String>) {
    let steps = resolution.env_steps(|name| has.contains(&name));
    let (set, kept): (Vec<_>, Vec<_>) = steps.into_iter().partition(|s| s.applied);
    (
        set.into_iter().map(|s| s.entry.to_string()).collect(),
        kept.into_iter()
            .map(|s| s.entry.name().to_string())
            .collect(),
    )
}

/// The env entry that sets `name` to `value`, or removes it when `value`
/// is empty.
fn env(name: &str, value: &str) -> EnvEntry {
    EnvEntry::literal(name, value)
}

/// The env of the FEX rule. The variable is spelled out here to guard
/// against a typo: FEX matches the name exactly and parses the value as
/// an integer.
fn fex_env() -> Vec<EnvEntry> {
    vec![env("FEX_X87REDUCEDPRECISION", "1")]
}

/// The env every process gets from the built-in rules.
fn wildcard_env() -> Vec<EnvEntry> {
    fex_env()
}

/// The DLL overrides every process gets from the built-in rules: Gecko is
/// disabled, and the D3DX and D3DCompiler DLLs load native, then builtin.
/// No process gets an entry for mscoree, Mono's loader.
fn wildcard_overrides() -> Vec<DllOverride> {
    vec![DllOverride::literal("mshtml="), d3dx_override()]
}

/// `wildcard_overrides()` followed by `more`.
fn wildcard_overrides_and(more: &[&str]) -> Vec<DllOverride> {
    let mut overrides = wildcard_overrides();
    overrides.extend(more.iter().map(|entry| DllOverride::literal(entry)));
    overrides
}

/// Every D3DX and D3DCompiler DLL Wine builds, the directories of its
/// `dlls/`. Spelled out to guard the ranges the rule builds its entry
/// from.
const D3DX_AND_D3DCOMPILER: [&str; 46] = [
    "d3dx9_24",
    "d3dx9_25",
    "d3dx9_26",
    "d3dx9_27",
    "d3dx9_28",
    "d3dx9_29",
    "d3dx9_30",
    "d3dx9_31",
    "d3dx9_32",
    "d3dx9_33",
    "d3dx9_34",
    "d3dx9_35",
    "d3dx9_36",
    "d3dx9_37",
    "d3dx9_38",
    "d3dx9_39",
    "d3dx9_40",
    "d3dx9_41",
    "d3dx9_42",
    "d3dx9_43",
    "d3dx10_33",
    "d3dx10_34",
    "d3dx10_35",
    "d3dx10_36",
    "d3dx10_37",
    "d3dx10_38",
    "d3dx10_39",
    "d3dx10_40",
    "d3dx10_41",
    "d3dx10_42",
    "d3dx10_43",
    "d3dx11_42",
    "d3dx11_43",
    "d3dcompiler_33",
    "d3dcompiler_34",
    "d3dcompiler_35",
    "d3dcompiler_36",
    "d3dcompiler_37",
    "d3dcompiler_38",
    "d3dcompiler_39",
    "d3dcompiler_40",
    "d3dcompiler_41",
    "d3dcompiler_42",
    "d3dcompiler_43",
    "d3dcompiler_46",
    "d3dcompiler_47",
];

/// The entry of the D3DX and D3DCompiler rule, `D3DX_AND_D3DCOMPILER`
/// without the modules in `without`, native then builtin.
fn d3dx_override_without(without: &[&str]) -> DllOverride {
    let modules: Vec<&str> = D3DX_AND_D3DCOMPILER
        .into_iter()
        .filter(|module| !without.contains(module))
        .collect();
    DllOverride::literal(&format!("{}=n,b", modules.join(",")))
}

/// The entry of the D3DX and D3DCompiler rule.
fn d3dx_override() -> DllOverride {
    d3dx_override_without(&[])
}

/// The load order ntdll ends up with for `module` after `compatdb.so`
/// adds the entries of `resolution` in order: ntdll keeps the last entry
/// for a module, so the last entry that names it decides. Names match as
/// ntdll matches them: ASCII-case-insensitively, without `.dll`.
fn final_order<'a>(resolution: &'a Resolution, module: &str) -> Option<&'a str> {
    let stem = |name: &str| {
        let lower = name.to_ascii_lowercase();
        lower.strip_suffix(".dll").unwrap_or(&lower).to_owned()
    };
    let module = stem(module);
    resolution
        .dll_overrides
        .iter()
        .rev()
        .find(|entry| entry.modules().any(|m| stem(m) == module))
        .map(DllOverride::order)
}

/// `wildcard_env()` followed by `more`.
fn wildcard_env_and(more: &[EnvEntry]) -> Vec<EnvEntry> {
    let mut env = wildcard_env();
    env.extend_from_slice(more);
    env
}

/// The built-in table with the lines of `text` appended, as compatdb.so
/// builds it from `WINE_COMPATDB`; `text` must parse cleanly.
fn with_lines(text: &str) -> Table {
    let mut table = Table::builtin();
    let (rules, diagnostics) = parse(text);
    assert!(diagnostics.is_empty(), "{diagnostics:?}");
    table.append(rules);
    table
}

/// What a process without a rule of its own gets: the `*` rules alone.
fn plain() -> Resolution {
    Table::builtin().resolve("game.exe", &VersionInfo::default(), None)
}

/// The built-in rule for the executable `exe`.
fn rule<'a>(table: &'a Table, exe: &str) -> Result<&'a Rule, String> {
    table
        .rules
        .iter()
        .find(|r| r.exe == exe)
        .ok_or_else(|| format!("no rule for {exe}"))
}

/// The version resource and arch that the built-in `rule` pins, filled in
/// with its own fingerprint values and arch.
fn version_of(rule: &Rule) -> VersionInfo {
    let text = |pin: Option<&Fingerprint>| pin.map_or_default(|p| p.as_str().to_owned());
    VersionInfo {
        company: text(rule.company()),
        product: text(rule.product()),
        original_filename: text(rule.original_filename()),
        arch: rule.arch(),
    }
}

#[test]
fn a_variable_the_caller_set_wins_over_a_builtin_default() {
    let game = plain();
    // Unset, the defaults apply.
    let (set, kept) = applied(&game, &[]);
    assert_eq!(set, ["FEX_X87REDUCEDPRECISION=1"]);
    assert_eq!(kept, [] as [&str; 0]);
    // Exported by the caller, the default leaves it alone.
    let (set, kept) = applied(&game, &["FEX_X87REDUCEDPRECISION"]);
    assert_eq!(set, [] as [&str; 0]);
    assert_eq!(kept, ["FEX_X87REDUCEDPRECISION"]);
    // The steps say where each entry came from.
    let steps = game.env_steps(|_| false);
    assert_eq!(steps.first().map(|s| &s.origin), Some(&Origin::BuiltIn));
}

#[test]
fn a_rule_for_one_game_or_from_the_launcher_replaces_what_the_caller_set() {
    // A rule for one game and a launcher's own `*` rule both replace the
    // caller's value, since whoever wrote them chose it for that
    // process.
    for text in [
        "exe=game.exe;env=FEX_X87REDUCEDPRECISION=0",
        "exe=*;env=FEX_X87REDUCEDPRECISION=0",
    ] {
        let table = with_lines(text);
        let game = table.resolve("game.exe", &VersionInfo::default(), None);
        let (set, kept) = applied(&game, &["FEX_X87REDUCEDPRECISION"]);
        assert_eq!(kept, ["FEX_X87REDUCEDPRECISION"], "{text}");
        assert_eq!(set, ["FEX_X87REDUCEDPRECISION=0"], "{text}");
    }
    // Only the built-in `*` rules' own entries are defaults.
    let table = with_lines("exe=*;env=A=1");
    for (source, r) in table.entries() {
        let builtin_star = source == Source::BuiltIn && r.exe.is_any();
        assert_eq!(
            Origin::of(source, r).env_is_default(),
            builtin_star,
            "{}",
            r.matchers()
        );
    }
}

#[test]
fn the_table_asks_fex_for_reduced_x87_precision() {
    let table = Table::builtin();
    let fex: Vec<&Rule> = table.rules.iter().filter(|r| !r.env.is_empty()).collect();
    // One `*` rule sets it; the other env rules are the CEF helpers'.
    let star: Vec<&&Rule> = fex.iter().filter(|r| r.exe.is_any()).collect();
    assert_eq!(star.len(), 1);
    assert_eq!(star.first().map(|r| r.env.clone()), Some(fex_env()));
    // Every process gets it: x86_64, i386 and native ARM64 alike, since
    // rules do not match on the arch.
    assert_eq!(plain().env, wildcard_env());
}

#[test]
fn no_env_default_names_a_variable_wine_keeps_out_of_the_block() {
    // The prefixes of `is_ignored_env_var` and `is_special_env_var` in
    // Wine's dlls/ntdll/unix/env.c, compared case-sensitively as there. A
    // value only the unix environment has goes into the block for a default
    // (runtime::env_to_apply), which these variables must not reach.
    let kept_out = [
        "NIXPKGS_",
        "QT_",
        "SDL_AUDIODRIVER=",
        "SDL_AUDIO_DRIVER=",
        "SDL_VIDEODRIVER=",
        "SDL_VIDEO_DRIVER=",
        "WAYLAND_DISPLAY=",
        "VK_",
        "PATH=",
        "PWD=",
        "HOME=",
        "TEMP=",
        "TMP=",
        "TMPDIR=",
        "XDG_",
    ];
    for rule in defaults() {
        for entry in &rule.env {
            // Wine imports `WINE<name>` as `<name>` for these too.
            let named = format!("{}=", entry.name());
            let imported = named.strip_prefix("WINE").unwrap_or(&named);
            assert!(
                !kept_out
                    .iter()
                    .any(|prefix| named.starts_with(prefix) || imported.starts_with(prefix)),
                "{named}"
            );
        }
    }
}

#[test]
fn a_rule_turns_reduced_x87_precision_off_for_one_game_or_every_process() -> TestResult {
    // For one game: an empty value, which removes the variable, folds
    // after the default.
    let table = with_lines("exe=old.exe;env=FEX_X87REDUCEDPRECISION=");
    let old = table.resolve("Old.exe", &VersionInfo::default(), None);
    let removed = env("FEX_X87REDUCEDPRECISION", "");
    assert_eq!(old.env, wildcard_env_and(std::slice::from_ref(&removed)));
    let block: Vec<u16> = "FEX_X87REDUCEDPRECISION=1\0OTHER=x\0\0"
        .encode_utf16()
        .collect();
    let merged = crate::runtime::merge_env(&block, &old.env).ok_or("unchanged")?;
    assert_eq!(String::from_utf16_lossy(&merged), "OTHER=x\0\0");
    // Another process keeps it.
    let other = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(other.env, wildcard_env());
    // For every process: a `*` rule removes it, even where the caller
    // exported it, since it is not a default.
    let table = with_lines("exe=*;env=FEX_X87REDUCEDPRECISION=");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.env, wildcard_env_and(&[removed]));
    let (set, _) = applied(&game, &["FEX_X87REDUCEDPRECISION"]);
    assert_eq!(set, ["FEX_X87REDUCEDPRECISION="]);
    Ok(())
}

#[test]
fn the_table_asks_the_mac_driver_for_mesas_egl_unless_a_rule_opts_out() {
    // It is a setting, not an env entry, so nothing a process starts
    // inherits it.
    let game = plain();
    assert_eq!(game.opengl(), Some(OpenGl::Egl));
    assert_eq!(
        game.scalar(Scalar::OpenGl).set_by.as_ref(),
        Some(&Origin::BuiltIn)
    );
    assert_eq!(game.env, wildcard_env());
    // A rule for one game gives it Apple's OpenGL and changes nothing else
    // for it; another process keeps the default.
    let table = with_lines("exe=game.exe;opengl=cgl");
    let game = table.resolve("Game.exe", &VersionInfo::default(), None);
    let mut expected = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(expected.opengl(), Some(OpenGl::Egl));
    set_by(
        &mut expected,
        Scalar::OpenGl,
        ScalarValue::OpenGl(OpenGl::Cgl),
        &Origin::Line(1),
    );
    assert_eq!(game, expected);
    // A `*` rule gives every process Apple's OpenGL.
    let table = with_lines("exe=*;opengl=cgl");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.opengl(), Some(OpenGl::Cgl));
    assert_eq!(game.env, wildcard_env());
}

#[test]
fn the_table_keeps_no_execute_on_unless_a_rule_opts_out() {
    // Any process gets it, whatever its name or version resource. It is
    // a setting, not an env entry, so nothing a process starts inherits
    // it.
    let game = Table::builtin().resolve("Some Game.exe", &VersionInfo::default(), None);
    assert_eq!(game.force_nx(), Some(true));
    assert_eq!(
        game.scalar(Scalar::ForceNx).set_by.as_ref(),
        Some(&Origin::BuiltIn)
    );
    assert_eq!(game.env, wildcard_env());
    // A rule for one game opts that game out and nothing else changes for
    // it; another process keeps the default.
    let table = with_lines("exe=game.exe;force_nx=false");
    let game = table.resolve("Game.exe", &VersionInfo::default(), None);
    let mut expected = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(expected.force_nx(), Some(true));
    set_by(
        &mut expected,
        Scalar::ForceNx,
        ScalarValue::Bool(false),
        &Origin::Line(1),
    );
    assert_eq!(game, expected);
    // A `*` rule gives every process Wine's behaviour.
    let table = with_lines("exe=*;force_nx=false");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.force_nx(), Some(false));
}

#[test]
fn wined3d_on_vulkan_is_a_setting_for_one_game_and_never_a_default() {
    // wined3d on KosmicKrisp still crashes in too many places to be every
    // process's renderer, so no built-in rule sets the wined3d setting or
    // WINE_D3D_CONFIG. A game rule opts in, and only that game gets it.
    assert!(
        !Table::builtin()
            .rules
            .iter()
            .any(|r| !r.wined3d.is_unset() || r.env.iter().any(|e| *e.name() == "WINE_D3D_CONFIG"))
    );
    let mut game = plain();
    game.fold_derived_env();
    assert_eq!(game.wined3d(), None);
    assert_eq!(game.env, wildcard_env());
    let table = with_lines("exe=game.exe;wined3d=vulkan");
    let mut game = table.resolve("Game.exe", &VersionInfo::default(), None);
    game.fold_derived_env();
    assert_eq!(game.wined3d(), Some(Wined3d::Vulkan));
    let vulkan = env("WINE_D3D_CONFIG", "renderer=vulkan");
    assert_eq!(game.env, wildcard_env_and(&[vulkan]));
    assert_eq!(
        game.env_from.last().map(|f| &f.origin),
        Some(&Origin::Line(1))
    );
    let mut other = table.resolve("other.exe", &VersionInfo::default(), None);
    other.fold_derived_env();
    assert_eq!(other.wined3d(), None);
    assert_eq!(other.env, wildcard_env());
}

#[test]
fn the_table_leaves_vulkan_1_alone() {
    // The bundle ships Wine's Vulkan, so no built-in rule disables the
    // loader.
    assert!(!Table::builtin().rules.iter().any(|r| {
        r.dll_overrides
            .iter()
            .any(|o| o.as_str().contains("vulkan"))
    }));
    assert_eq!(plain().dll_overrides, wildcard_overrides());
}

#[test]
fn the_builtin_table_pins_gta_iv_and_round_trips() -> TestResult {
    let table = Table::builtin();
    let gta = rule(&table, "GTAIV.exe")?;
    assert_eq!(
        gta.company().map(Fingerprint::as_str),
        Some("Rockstar Games")
    );
    assert_eq!(
        gta.product().map(Fingerprint::as_str),
        Some("Grand Theft Auto IV")
    );
    assert!(
        gta.arguments
            .first()
            .is_some_and(|a| a.as_str().starts_with("-availablevidmem"))
    );
    // The D3D9 quirks are mtld3d's, not ours.
    assert_eq!(gta.env, []);

    // Every rule could travel as a rule of WINE_COMPATDB: everything but
    // the source does, and the parser gives each rule its line.
    let mut sent = Table::new();
    for rule in table.rules() {
        sent.push(rule.clone());
    }
    assert_eq!(Table::parse_strict(&sent.to_string()), Ok(sent));
    // The built-in rules themselves never travel.
    assert_eq!(table.to_string(), "");
    Ok(())
}

#[test]
fn the_builtin_table_pins_the_cef_helpers_to_dxmt() -> TestResult {
    let table = Table::builtin();
    for exe in ["steamwebhelper.exe", "SocialClubHelper.exe"] {
        let helper = rule(&table, exe)?;
        assert_eq!(helper.dxgi, Setting::Set(Dxgi::DxmtVkd3d), "{exe}");
        assert_eq!(helper.arguments, [] as [&str; 0], "{exe}");
    }
    Ok(())
}

#[test]
fn only_the_cef_helpers_and_superposition_set_env() -> TestResult {
    // Every rule that matches a launcher or a game must leave the
    // environment alone, or the games started from it would inherit the
    // entries. The `*` env rule is an exception: it is meant for every
    // process, so a child that inherits it gets what it would get
    // anyway. So is Superposition's launcher, whose one child has a rule
    // that removes the entry
    // (`superpositions_launcher_gets_amds_vendor_id_and_the_benchmark_does_not`).
    let hud_off = vec![env("MTL_HUD_ENABLED", "0")];
    let helpers = ["steamwebhelper.exe", "SocialClubHelper.exe"];
    let superposition = ["launcher.exe", "superposition.exe"];
    let table = Table::builtin();
    for rule in &table.rules {
        if superposition.contains(&rule.exe.as_str()) {
            let names: Vec<&str> = rule.env.iter().map(|e| e.name().as_str()).collect();
            assert_eq!(names, ["DXMT_CONFIG"], "{}", rule.matchers());
        } else if helpers.contains(&rule.exe.as_str()) {
            assert_eq!(rule.env, hud_off, "{}", rule.matchers());
        } else if rule.exe.is_any() && !rule.env.is_empty() {
            assert_eq!(rule.env, fex_env(), "{}", rule.matchers());
        } else {
            assert_eq!(rule.env, [], "{}", rule.matchers());
        }
    }
    let hud_off = wildcard_env_and(&hud_off);
    assert_eq!(rule(&table, "GTAIV.exe")?.env, []);
    // The resolved environment of a helper is that entry after the
    // wildcard ones.
    let steam = VersionInfo {
        company: "Valve Corporation".into(),
        product: "Steam Client WebHelper".into(),
        original_filename: "steamwebhelper.exe".into(),
        arch: None,
    };
    assert_eq!(
        table.resolve("steamwebhelper.exe", &steam, None).env,
        hud_off
    );
    let social = VersionInfo {
        company: "Take-Two Interactive Software, Inc.".into(),
        product: "Social Club UI".into(),
        original_filename: "SocialClubHelper.exe".into(),
        arch: None,
    };
    assert_eq!(
        table.resolve("SocialClubHelper.exe", &social, None).env,
        hud_off
    );
    // A game's fingerprinted rule applies, and its environment is the
    // wildcard one alone.
    let gta_version = VersionInfo {
        company: "Rockstar Games".into(),
        product: "Grand Theft Auto IV".into(),
        original_filename: "GTAIV.exe".into(),
        arch: None,
    };
    let resolution = table.resolve("GTAIV.exe", &gta_version, None);
    assert_eq!(
        resolution.arguments_from,
        [Origin::BuiltInFor(
            "GTAIV.exe (Rockstar Games, Grand Theft Auto IV)".into()
        )]
    );
    assert_eq!(resolution.env, wildcard_env());
    Ok(())
}

#[test]
fn every_builtin_rule_has_an_exe_and_none_matches_a_bare_basename() -> TestResult {
    // A rule naming an executable must also pin its version resource, or
    // it would catch every program of that name; a rule for a Steam app id
    // names no file and counts as pinned. The exceptions are a rule for one
    // of Wine's own programs, which have no version resource to pin
    // (`WINE_PROGRAMS`), and for a game without a company or product name
    // (`UNVERSIONED_GAMES`); they must name the executable alone. The `*` rules
    // are a different case: they are meant for every process, and several
    // of them are not duplicates of each other.
    let table = Table::builtin();
    for rule in &table.rules {
        // Its parts are literals, which must be what the checked
        // constructors make of their text.
        assert_eq!(Exe::new(rule.exe.as_str()).as_ref(), Ok(&rule.exe));
        for pin in [&rule.company, &rule.product, &rule.original_filename]
            .into_iter()
            .flatten()
        {
            assert_eq!(Fingerprint::new(pin.as_str()).as_ref(), Ok(pin));
        }
        for entry in &rule.dll_overrides {
            assert_eq!(DllOverride::new(entry.as_str()).as_ref(), Ok(entry));
        }
        for argument in &rule.arguments {
            assert_eq!(Argument::new(argument.as_str()).as_ref(), Ok(argument));
        }
        for entry in &rule.env {
            let name = EnvName::new(entry.name().as_str())?;
            let checked = EnvEntry::new(name, entry.value().unwrap_or_default())?;
            assert_eq!(&checked, entry);
        }
        assert_eq!(
            rule.is_unfingerprinted(),
            is_wine_program(rule.exe.as_str()) || is_unversioned_game(rule.exe.as_str()),
            "{} matches on its executable alone, or needs no pin and has one",
            rule.matchers()
        );
    }
    // Each Wine program is a lowercase basename, matched in any case.
    for program in WINE_PROGRAMS {
        assert_eq!(program.to_ascii_lowercase(), *program);
        assert!(is_wine_program(&program.to_ascii_uppercase()), "{program}");
    }
    assert!(!is_wine_program("wineboot.exe"));
    assert!(is_unversioned_game("GTA_SA.exe"));
    assert!(!is_unversioned_game("GTAIV.exe"));
    assert!(table.sources().iter().all(|s| *s == Source::BuiltIn));
    assert_eq!(table.duplicate_matchers(), []);
    Ok(())
}

#[test]
fn every_process_gets_the_wildcard_defaults() {
    let resolution = plain();
    assert_eq!(resolution.dll_overrides, wildcard_overrides());
    assert_eq!(resolution.dpi_aware(), Some(true));
    // No `*` rule forces large address awareness: the executable's flag
    // decides, as in upstream Wine.
    assert_eq!(resolution.large_address_aware(), None);
    assert_eq!(
        resolution.scalar(Scalar::LargeAddressAware).set_by.as_ref(),
        None
    );
    assert_eq!(resolution.gcmouse(), Some(true));
    assert_eq!(resolution.emulate_modeset(), Some(true));
    assert_eq!(resolution.force_nx(), Some(true));
    assert_eq!(resolution.opengl(), Some(OpenGl::Egl));
    assert_eq!(resolution.env, wildcard_env());
    assert_eq!(resolution.dxgi(), Some(Dxgi::DxmtVkd3d));
    assert_eq!(resolution.d3d9(), Some(D3d9::Mtld3d));
    assert_eq!(resolution.d3d8(), Some(D3d8::Mtld3d));
    assert_eq!(resolution.arguments, [] as [&str; 0]);
    // Every value comes from a built-in `*` rule.
    let set: Vec<Scalar> = Scalar::ALL
        .iter()
        .copied()
        .filter(|&scalar| resolution.scalar(scalar).value.is_some())
        .collect();
    assert_eq!(set.len(), 8);
    for scalar in set {
        assert_eq!(
            resolution.scalar(scalar).set_by,
            Some(Origin::BuiltIn),
            "{scalar}"
        );
    }
    assert!(
        resolution
            .dll_overrides_from
            .iter()
            .chain(resolution.env_from.iter().map(|f| &f.origin))
            .all(|origin| *origin == Origin::BuiltIn)
    );
}

#[test]
fn the_pins_for_one_program_beat_the_builtin_direct3d_rules() -> TestResult {
    // Every built-in rule for one program that names a tree keeps it
    // over the built-in `*` rules.
    let table = Table::builtin();
    let pins: Vec<&Rule> = table
        .rules
        .iter()
        .filter(|r| !r.exe.is_any() && (!r.dxgi.is_unset() || !r.d3d9.is_unset()))
        .collect();
    assert_ne!(pins.len(), 0);
    for pin in &pins {
        let resolution = table.resolve(pin.exe.as_str(), &version_of(pin), None);
        let from = Origin::BuiltInFor(pin.matchers());
        if let Setting::Set(dxgi) = pin.dxgi {
            assert_eq!(resolution.dxgi(), Some(dxgi), "{}", pin.matchers());
            assert_eq!(resolution.scalar(Scalar::Dxgi).set_by.as_ref(), Some(&from));
        }
        if let Setting::Set(d3d9) = pin.d3d9 {
            assert_eq!(resolution.d3d9(), Some(d3d9), "{}", pin.matchers());
            assert_eq!(resolution.scalar(Scalar::D3d9).set_by.as_ref(), Some(&from));
        }
    }
    // A `*` rule from WINE_COMPATDB is less specific than a built-in rule
    // for one program, so the pinned programs keep their tree, while a
    // setting they do not pin moves.
    let star = with_lines("exe=*;dxgi=dxmt;d3d9=wined3d\nexe=*;dxgi=wined3d");
    for pin in &pins {
        let resolution = star.resolve(pin.exe.as_str(), &version_of(pin), None);
        let Setting::Set(dxgi) = pin.dxgi else {
            continue;
        };
        assert_eq!(resolution.dxgi(), Some(dxgi), "{}", pin.matchers());
        assert_eq!(
            resolution.scalar(Scalar::Dxgi).set_by.as_ref(),
            Some(&Origin::BuiltInFor(pin.matchers()))
        );
        assert_eq!(resolution.d3d9(), Some(D3d9::Wined3d), "{}", pin.matchers());
    }
    // Every other program gets the `*` rules' tree.
    let game = star.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.dxgi(), Some(Dxgi::Wined3d));
    assert_eq!(
        game.scalar(Scalar::Dxgi).set_by.as_ref(),
        Some(&Origin::Line(2))
    );
    // The helpers are pinned to DXMT, which the last `*` rule moved every
    // other program off.
    assert_eq!(
        rule(&table, "SocialClubHelper.exe")?.dxgi,
        Setting::Set(Dxgi::DxmtVkd3d)
    );
    Ok(())
}

#[test]
fn a_launcher_rule_for_one_program_beats_the_fingerprinted_builtin_one() -> TestResult {
    let helper = rule(&Table::builtin(), "SocialClubHelper.exe")?.clone();
    let version = version_of(&helper);
    // A rule naming the executable folds after the built-in rules naming
    // one, with its fingerprint or without one.
    for text in [
        "exe=SocialClubHelper.exe;dxgi=wined3d",
        "exe=SocialClubHelper.exe;company=Take-Two Interactive Software;dxgi=wined3d",
    ] {
        let resolution = with_lines(text).resolve("SocialClubHelper.exe", &version, None);
        assert_eq!(resolution.dxgi(), Some(Dxgi::Wined3d), "{text}");
        assert_eq!(
            resolution.scalar(Scalar::Dxgi).set_by.as_ref(),
            Some(&Origin::Line(1)),
            "{text}"
        );
    }
    Ok(())
}

#[test]
fn a_launcher_star_rule_beats_a_fingerprinted_builtin_star_rule() -> TestResult {
    // Of the `*` rules, a built-in one with a fingerprint still folds
    // before every one from WINE_COMPATDB.
    let mut table = Table::of_builtin(vec![
        Rule::new(Exe::Any)
            .with_company(Fingerprint::new("Acme")?)
            .with_dpi_aware(false),
    ]);
    let (lines, diagnostics) = parse("exe=*;dpi_aware=true");
    assert!(diagnostics.is_empty(), "{diagnostics:?}");
    table.append(lines);
    let acme = VersionInfo {
        company: "Acme".into(),
        ..VersionInfo::default()
    };
    let game = table.resolve("game.exe", &acme, None);
    assert_eq!(game.dpi_aware(), Some(true));
    assert_eq!(
        game.scalar(Scalar::DpiAware).set_by.as_ref(),
        Some(&Origin::Line(1))
    );
    Ok(())
}

#[test]
fn a_star_rule_of_the_launcher_beats_a_builtin_star_rule() {
    let table = with_lines("exe=*;opengl=cgl;dll_overrides=mscoree=n,b");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.opengl(), Some(OpenGl::Cgl));
    assert_eq!(
        game.scalar(Scalar::OpenGl).set_by.as_ref(),
        Some(&Origin::Line(1))
    );
    // Its list entries come after the built-in `*` rules' ones.
    assert_eq!(game.dll_overrides, wildcard_overrides_and(&["mscoree=n,b"]));
}

#[test]
fn the_cef_helpers_keep_the_metal_hud_off_under_a_launcher_star_metal_hud() -> TestResult {
    let table = with_lines("exe=*;metal_hud=true");
    let helper = rule(&table, "steamwebhelper.exe")?.clone();
    let mut resolution = table.resolve("steamwebhelper.exe", &version_of(&helper), None);
    resolution.fold_derived_env();
    assert_eq!(resolution.metal_hud(), Some(false));
    assert_eq!(
        resolution.scalar(Scalar::MetalHud).set_by,
        Some(Origin::BuiltInFor(helper.matchers()))
    );
    // The helper's `metal_hud=false` is the last setter, so its removals
    // take the place of the `*` rule's entries, and its own
    // MTL_HUD_ENABLED=0 after them is the value the process gets.
    let mut want = wildcard_env();
    want.extend(crate::metal_hud_env(false));
    want.push(env("MTL_HUD_ENABLED", "0"));
    assert_eq!(resolution.env, want);
    let steps = resolution.env_steps(|_| false);
    let enabled: Vec<(String, Option<Origin>)> = steps
        .iter()
        .filter(|step| step.entry.name().as_str() == "MTL_HUD_ENABLED")
        .map(|step| (step.entry.to_string(), step.replaced_by.clone()))
        .collect();
    assert_eq!(
        enabled,
        [
            (
                String::from("MTL_HUD_ENABLED="),
                Some(Origin::BuiltInFor(helper.matchers()))
            ),
            (String::from("MTL_HUD_ENABLED=0"), None),
        ]
    );
    // A game keeps the HUD.
    let mut game = table.resolve("game.exe", &VersionInfo::default(), None);
    game.fold_derived_env();
    let mut want = wildcard_env();
    want.extend(crate::metal_hud_env(true));
    assert_eq!(game.env, want);
    Ok(())
}

/// The value each `MTL_HUD_` variable ends up with after the env entries
/// of `resolution` apply in a process that has none of them, as
/// `NAME=value`, `NAME=` for one that is removed, sorted by name.
fn final_hud_env(resolution: &Resolution) -> Vec<String> {
    let mut last = std::collections::BTreeMap::new();
    for step in resolution.env_steps(|_| false) {
        let name = step.entry.name().as_str().to_owned();
        if step.applied && name.starts_with("MTL_HUD_") {
            last.insert(name, step.entry.to_string());
        }
    }
    last.into_values().collect()
}

#[test]
fn the_preview_of_a_cef_helper_reports_the_metal_hud_its_env_gives() -> TestResult {
    let builtin = Table::builtin();
    let mut star = Table::new();
    star.push(Rule::new(Exe::Any).with_metal_hud(true));
    let off = [
        "MTL_HUD_ALIGNMENT=",
        "MTL_HUD_ELEMENTS=",
        "MTL_HUD_ENABLED=0",
    ];
    for exe in ["steamwebhelper.exe", "SocialClubHelper.exe"] {
        let version = version_of(rule(&builtin, exe)?);
        // With or without a launcher `*` rule that shows the HUD, the
        // helper's preview says the HUD is off, and so does its env.
        for table in [Table::new(), star.clone()] {
            let preview = table.preview(exe, &version);
            assert_eq!(preview.metal_hud(), Some(false), "{exe}");
            assert_eq!(final_hud_env(&preview), off, "{exe}");
        }
    }
    // A game under the same `*` rule shows it, and its env agrees.
    let game = star.preview("game.exe", &VersionInfo::default());
    assert_eq!(game.metal_hud(), Some(true));
    let mut on: Vec<String> = crate::metal_hud_env(true)
        .iter()
        .map(ToString::to_string)
        .collect();
    on.sort();
    assert_eq!(final_hud_env(&game), on);
    Ok(())
}

#[test]
fn a_star_rule_gives_every_process_wined3d() {
    // For each family on its own.
    let table = with_lines("exe=*;dxgi=wined3d");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.dxgi(), Some(Dxgi::Wined3d));
    assert_eq!(
        game.scalar(Scalar::Dxgi).set_by.as_ref(),
        Some(&Origin::Line(1))
    );
    assert_eq!(game.d3d9(), Some(D3d9::Mtld3d));
    let table = with_lines("exe=*;d3d9=wined3d");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.dxgi(), Some(Dxgi::DxmtVkd3d));
    assert_eq!(game.d3d9(), Some(D3d9::Wined3d));
    assert_eq!(game.d3d8(), Some(D3d8::Mtld3d));
    let table = with_lines("exe=*;d3d8=wined3d");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.d3d9(), Some(D3d9::Mtld3d));
    assert_eq!(game.d3d8(), Some(D3d8::Wined3d));
    // A rule for one game gives it wined3d and leaves the others alone.
    let table = with_lines("exe=game.exe;dxgi=wined3d;d3d9=wined3d");
    let game = table.resolve("Game.exe", &VersionInfo::default(), None);
    assert_eq!(game.dxgi(), Some(Dxgi::Wined3d));
    assert_eq!(game.d3d9(), Some(D3d9::Wined3d));
    let other = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(other.dxgi(), Some(Dxgi::DxmtVkd3d));
}

/// The rule the conformance runner's `--dxgi dxmt-mullion` sets beats the
/// built-in `*` rule that gives every process dxmt-vkd3d, for each test program,
/// and leaves the other families to the built-in rules.
#[test]
fn a_star_rule_gives_every_process_mullions_d3d12() {
    assert_eq!(plain().dxgi(), Some(Dxgi::DxmtVkd3d));
    let table = with_lines("exe=*;dxgi=dxmt-mullion");
    for exe in ["d3d11_test.exe", "d3d12_test.exe", "vkd3d-proton_test.exe"] {
        let test = table.resolve(exe, &VersionInfo::default(), None);
        assert_eq!(test.dxgi(), Some(Dxgi::DxmtMullion), "{exe}");
        assert_eq!(
            test.scalar(Scalar::Dxgi).set_by.as_ref(),
            Some(&Origin::Line(1)),
            "{exe}"
        );
        assert_eq!(test.d3d9(), Some(D3d9::Mtld3d), "{exe}");
    }
}

#[test]
fn a_game_rule_gives_one_game_wines_d3d8() {
    let table = with_lines("exe=Game.exe;d3d8=wined3d");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.d3d8(), Some(D3d8::Wined3d));
    assert_eq!(
        game.scalar(Scalar::D3d8).set_by.as_ref(),
        Some(&Origin::Line(1))
    );
    // Its D3D9 stays mtld3d's.
    assert_eq!(game.d3d9(), Some(D3d9::Mtld3d));
    let other = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(other.d3d8(), Some(D3d8::Mtld3d));
    assert_eq!(
        other.scalar(Scalar::D3d8).set_by.as_ref(),
        Some(&Origin::BuiltIn)
    );
}

#[test]
fn a_game_rule_turns_gcmouse_off() {
    let table = with_lines("exe=Game.exe;gcmouse=false");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.gcmouse(), Some(false));
    // Nothing else changes for that game.
    let mut expected = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(expected.gcmouse(), Some(true));
    set_by(
        &mut expected,
        Scalar::Gcmouse,
        ScalarValue::Bool(false),
        &Origin::Line(1),
    );
    assert_eq!(game, expected);
}

#[test]
fn a_launch_wide_rule_turns_gcmouse_off_and_a_game_rule_back_on() {
    // Off for every process is what upstream Wine does without a value.
    let table = with_lines("exe=*;gcmouse=false\nexe=Game.exe;gcmouse=true");
    let other = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(other.gcmouse(), Some(false));
    assert_eq!(
        other.scalar(Scalar::Gcmouse).set_by.as_ref(),
        Some(&Origin::Line(1))
    );
    assert_eq!(other.force_nx(), Some(true));
    assert_eq!(other.dpi_aware(), Some(true));
    let game = table.resolve("Game.exe", &VersionInfo::default(), None);
    assert_eq!(game.gcmouse(), Some(true));
    assert_eq!(
        game.scalar(Scalar::Gcmouse).set_by.as_ref(),
        Some(&Origin::Line(2))
    );
}

#[test]
fn a_game_rule_gives_one_game_real_mode_changes() {
    let table = with_lines("exe=Game.exe;emulate_modeset=false");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.emulate_modeset(), Some(false));
    // Nothing else changes for that game, and every other process keeps
    // the built-in value.
    let mut expected = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(expected.emulate_modeset(), Some(true));
    assert_eq!(
        expected.scalar(Scalar::EmulateModeset).set_by.as_ref(),
        Some(&Origin::BuiltIn)
    );
    set_by(
        &mut expected,
        Scalar::EmulateModeset,
        ScalarValue::Bool(false),
        &Origin::Line(1),
    );
    assert_eq!(game, expected);
}

#[test]
fn default_hands_emulate_modeset_back_to_the_registry() {
    let table = with_lines("exe=*;emulate_modeset=default\nexe=Game.exe;emulate_modeset=true");
    let other = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(other.emulate_modeset(), None);
    assert_eq!(
        other.scalar(Scalar::EmulateModeset).reset_by.as_ref(),
        Some(&Origin::Line(1))
    );
    let game = table.resolve("Game.exe", &VersionInfo::default(), None);
    assert_eq!(game.emulate_modeset(), Some(true));
    assert_eq!(
        game.scalar(Scalar::EmulateModeset).set_by.as_ref(),
        Some(&Origin::Line(2))
    );
}

#[test]
fn a_game_rule_gives_one_game_4_gb() {
    let table = with_lines("exe=old.exe;large_address_aware=true");
    let old = table.resolve("Old.exe", &VersionInfo::default(), None);
    assert_eq!(old.large_address_aware(), Some(true));
    assert_eq!(
        old.scalar(Scalar::LargeAddressAware).set_by.as_ref(),
        Some(&Origin::Line(1))
    );
    // Nothing else changes for that game.
    let mut expected = table.resolve("other.exe", &VersionInfo::default(), None);
    set_by(
        &mut expected,
        Scalar::LargeAddressAware,
        ScalarValue::Bool(true),
        &Origin::Line(1),
    );
    assert_eq!(old, expected);
    // Another process keeps the executable's flag.
    let other = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(other.large_address_aware(), None);
    // A launch-wide rule gives every process 4 GB, and a rule for one
    // game takes it back to the executable's flag.
    let table = with_lines(
        "exe=*;large_address_aware=true\n\
         exe=old.exe;large_address_aware=false",
    );
    let other = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(other.large_address_aware(), Some(true));
    let old = table.resolve("Old.exe", &VersionInfo::default(), None);
    assert_eq!(old.large_address_aware(), Some(false));
}

#[test]
fn a_line_of_the_old_format_changes_nothing() {
    // A launcher that still drops or changes a built-in rule by name
    // sends lines without an exe. Each is ignored with a warning for its
    // old keys and one for the line, and the table stays the built-in
    // one: dropping no longer turns a default off.
    for text in [
        "name=dpi-aware;enabled=false",
        "name=large-address-aware;large_address_aware=false",
        "name=world-of-warcraft;large_address_aware=false",
    ] {
        let mut table = Table::builtin();
        let (rules, diagnostics) = parse(text);
        assert!(
            diagnostics
                .last()
                .is_some_and(|d| d == "WINE_COMPATDB line 1: ignoring the line, it has no exe"),
            "{text}: {diagnostics:?}"
        );
        assert!(
            diagnostics
                .first()
                .is_some_and(|d| d == "WINE_COMPATDB line 1: ignoring unknown key \"name\""),
            "{text}: {diagnostics:?}"
        );
        table.append(rules);
        assert_eq!(table, Table::builtin(), "{text}");
    }
    // With an exe, the rest of the line applies as a rule of its own.
    let (rules, diagnostics) = parse("name=my-game;exe=game.exe;dpi_aware=false");
    assert_eq!(
        diagnostics,
        ["WINE_COMPATDB line 1: ignoring unknown key \"name\""]
    );
    let mut table = Table::builtin();
    table.append(rules);
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.dpi_aware(), Some(false));
}

/// The version resource of World of Warcraft's `WoW.exe`, as compatdb.so
/// reads it from the shipped 1.12.1 and 3.3.5a clients, the patched
/// 1.12.1 client of the Turtle server included: the three strings are the
/// same in all of them.
fn wow_version() -> VersionInfo {
    VersionInfo {
        company: "Blizzard Entertainment".into(),
        product: "World of Warcraft".into(),
        original_filename: "WoW.exe".into(),
        arch: None,
    }
}

/// Where the built-in rule for World of Warcraft says its values come
/// from.
fn wow() -> Origin {
    Origin::BuiltInFor("WoW.exe (Blizzard Entertainment, World of Warcraft, WoW.exe)".into())
}

#[test]
fn world_of_warcraft_gets_4_gb_and_nothing_else_changes() {
    let table = Table::builtin();
    let mut expected = plain();
    set_by(
        &mut expected,
        Scalar::LargeAddressAware,
        ScalarValue::Bool(true),
        &wow(),
    );
    assert_eq!(table.resolve("WoW.exe", &wow_version(), None), expected);
    // The 3.3.5a client spells its file Wow.exe; the basename matches
    // case-insensitively.
    assert_eq!(table.resolve("Wow.exe", &wow_version(), None), expected);
    // A WoW.exe without that resource or from another company, and an
    // executable of another name with it, keep the executable's flag.
    let other = VersionInfo {
        company: "Some Vendor".into(),
        ..wow_version()
    };
    for (exe, version) in [
        ("WoW.exe", VersionInfo::default()),
        ("WoW.exe", other),
        ("WowError.exe", wow_version()),
    ] {
        assert_eq!(table.resolve(exe, &version, None), plain(), "{exe}");
    }
}

#[test]
fn a_rule_from_wine_compatdb_leaves_world_of_warcraft_to_its_flag() {
    // A rule of WINE_COMPATDB naming the executable folds after the
    // fingerprinted built-in one, with or without a fingerprint, so it
    // wins; a `*` rule folds before it.
    let wow =
        Origin::BuiltInFor("WoW.exe (Blizzard Entertainment, World of Warcraft, WoW.exe)".into());
    for (text, wins) in [
        (
            "exe=WoW.exe;company=Blizzard;large_address_aware=false",
            true,
        ),
        ("exe=WoW.exe;large_address_aware=false", true),
        ("exe=*;large_address_aware=false", false),
    ] {
        let table = with_lines(text);
        let client = table.resolve("WoW.exe", &wow_version(), None);
        let (value, from) = if wins {
            (false, Origin::Line(1))
        } else {
            (true, wow.clone())
        };
        assert_eq!(client.large_address_aware(), Some(value), "{text}");
        assert_eq!(
            client.scalar(Scalar::LargeAddressAware).set_by.as_ref(),
            Some(&from),
            "{text}"
        );
    }
    // `default` hands it back to the executable's flag, as unset.
    let table = with_lines("exe=WoW.exe;large_address_aware=default");
    let client = table.resolve("WoW.exe", &wow_version(), None);
    assert_eq!(client.large_address_aware(), None);
    assert_eq!(
        client.scalar(Scalar::LargeAddressAware).set_by.as_ref(),
        None
    );
    assert_eq!(
        client.scalar(Scalar::LargeAddressAware).reset_by.as_ref(),
        Some(&Origin::Line(1))
    );
}

/// [`wow_version`] in a process of `arch`. The x64 client 1.60.1.70938 has
/// the same three strings as the 32-bit ones.
fn wow_version_of(arch: Arch) -> VersionInfo {
    VersionInfo {
        arch: Some(arch),
        ..wow_version()
    }
}

/// Where the built-in rule for the x64 World of Warcraft client says its
/// values come from.
fn wow_x64() -> Origin {
    Origin::BuiltInFor(
        "WoW.exe [x86_64] (Blizzard Entertainment, World of Warcraft, WoW.exe)".into(),
    )
}

#[test]
fn only_the_x64_world_of_warcraft_client_gets_mullion_s_d3d12() {
    let table = Table::builtin();
    // Every client gets the value of the rule without an arch.
    let mut client = plain();
    set_by(
        &mut client,
        Scalar::LargeAddressAware,
        ScalarValue::Bool(true),
        &wow(),
    );
    let mut x64 = client.clone();
    set_by(
        &mut x64,
        Scalar::Dxgi,
        ScalarValue::Dxgi(Dxgi::DxmtMullion),
        &wow_x64(),
    );
    // The x64 client spells its file Wow.exe.
    for exe in ["Wow.exe", "WoW.exe"] {
        assert_eq!(
            table.resolve(exe, &wow_version_of(Arch::X86_64), None),
            x64,
            "{exe}"
        );
    }
    // A client of another arch, or of one that is not known, keeps the
    // default tree.
    for arch in [Arch::I386, Arch::Aarch64] {
        assert_eq!(
            table.resolve("WoW.exe", &wow_version_of(arch), None),
            client,
            "{arch}"
        );
    }
    assert_eq!(table.resolve("WoW.exe", &wow_version(), None), client);
    // Another x64 program keeps it too: one of another name, one of the
    // same name without the version resource, and one from another company.
    let bare = VersionInfo {
        arch: Some(Arch::X86_64),
        ..VersionInfo::default()
    };
    let other = VersionInfo {
        company: "Some Vendor".into(),
        ..wow_version_of(Arch::X86_64)
    };
    for (exe, version) in [
        ("game.exe", bare.clone()),
        ("WowError.exe", wow_version_of(Arch::X86_64)),
        ("WoW.exe", bare),
        ("WoW.exe", other),
    ] {
        assert_eq!(table.resolve(exe, &version, None), plain(), "{exe}");
    }
}

#[test]
fn the_x64_world_of_warcraft_client_can_load_d3d12() {
    let client = Table::builtin().resolve("Wow.exe", &wow_version_of(Arch::X86_64), None);
    for dll in ["d3d12", "d3d12core", "dxcore"] {
        assert_eq!(final_order(&client, dll), None, "{dll}");
    }
}

#[test]
fn a_rule_for_the_x64_world_of_warcraft_client_gives_it_vkd3d_proton_back() {
    // A rule naming the executable folds after the built-in one and wins;
    // a `*` rule folds before it.
    for (text, dxgi) in [
        ("exe=Wow.exe;dxgi=dxmt-vkd3d", Dxgi::DxmtVkd3d),
        ("exe=*;dxgi=dxmt-vkd3d", Dxgi::DxmtMullion),
    ] {
        let table = with_lines(text);
        let client = table.resolve("Wow.exe", &wow_version_of(Arch::X86_64), None);
        assert_eq!(client.dxgi(), Some(dxgi), "{text}");
    }
}

/// The version resource of GTA V Enhanced's `GTA5_Enhanced.exe`, as
/// compatdb.so logs it.
fn gta_v_enhanced_version() -> VersionInfo {
    VersionInfo {
        company: "Rockstar Games".into(),
        product: "Grand Theft Auto V".into(),
        original_filename: "GTA5_Enhanced.exe".into(),
        arch: Some(Arch::X86_64),
    }
}

#[test]
fn only_gta_v_enhanced_gets_mullion_s_d3d12() {
    let table = Table::builtin();
    let mut game = plain();
    set_by(
        &mut game,
        Scalar::Dxgi,
        ScalarValue::Dxgi(Dxgi::DxmtMullion),
        &Origin::BuiltInFor(
            "GTA5_Enhanced.exe [x86_64] (Rockstar Games, Grand Theft Auto V, \
             GTA5_Enhanced.exe)"
                .into(),
        ),
    );
    assert_eq!(
        table.resolve("GTA5_Enhanced.exe", &gta_v_enhanced_version(), None),
        game
    );
    // The same name from another company, the older game's executable and
    // a 32-bit process keep the default tree.
    let other = VersionInfo {
        company: "Some Vendor".into(),
        ..gta_v_enhanced_version()
    };
    let older = VersionInfo {
        original_filename: "GTA5.exe".into(),
        ..gta_v_enhanced_version()
    };
    let i386 = VersionInfo {
        arch: Some(Arch::I386),
        ..gta_v_enhanced_version()
    };
    for (exe, version) in [
        ("GTA5_Enhanced.exe", other),
        ("GTA5.exe", older),
        ("GTA5_Enhanced.exe", i386),
    ] {
        assert_eq!(table.resolve(exe, &version, None), plain(), "{exe}");
    }
}

#[test]
fn a_rule_for_gta_v_enhanced_gives_it_vkd3d_proton_back() {
    // A rule naming the executable folds after the built-in one and wins;
    // a `*` rule folds before it.
    for (text, dxgi) in [
        ("exe=GTA5_Enhanced.exe;dxgi=dxmt-vkd3d", Dxgi::DxmtVkd3d),
        ("exe=*;dxgi=dxmt-vkd3d", Dxgi::DxmtMullion),
    ] {
        let table = with_lines(text);
        let game = table.resolve("GTA5_Enhanced.exe", &gta_v_enhanced_version(), None);
        assert_eq!(game.dxgi(), Some(dxgi), "{text}");
    }
}

#[test]
fn within_wine_compatdb_a_more_specific_rule_still_wins() {
    // Whatever the line order, the rule of WINE_COMPATDB for the game
    // folds after its `*` rule and beats it.
    for text in [
        "exe=*;dpi_aware=false\nexe=game.exe;dpi_aware=true",
        "exe=game.exe;dpi_aware=true\nexe=*;dpi_aware=false",
    ] {
        let table = with_lines(text);
        let game = table.resolve("game.exe", &VersionInfo::default(), None);
        assert_eq!(game.dpi_aware(), Some(true), "{text}");
        let other = table.resolve("other.exe", &VersionInfo::default(), None);
        assert_eq!(other.dpi_aware(), Some(false), "{text}");
    }
}

#[test]
fn default_hands_a_setting_back_to_upstream_wine() {
    // For every process: each built-in `*` value becomes unset.
    let table = with_lines(
        "exe=*;dxgi=default;d3d9=default;d3d8=default;opengl=default;dpi_aware=default;\
         gcmouse=default;emulate_modeset=default;force_nx=default",
    );
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.dxgi(), None);
    assert_eq!(game.d3d9(), None);
    assert_eq!(game.d3d8(), None);
    assert_eq!(game.opengl(), None);
    assert_eq!(game.dpi_aware(), None);
    assert_eq!(game.gcmouse(), None);
    assert_eq!(game.emulate_modeset(), None);
    assert_eq!(game.force_nx(), None);
    // Each says which rule reset it; wined3d, large_address_aware, metal_hud,
    // the captures and nvext, which no built-in `*` rule sets, the line
    // leaves alone.
    for &scalar in Scalar::ALL {
        let state = game.scalar(scalar);
        assert_eq!(state.set_by, None, "{scalar}");
        let reset = !matches!(
            scalar,
            Scalar::Wined3d
                | Scalar::LargeAddressAware
                | Scalar::MetalHud
                | Scalar::VulkanCapture
                | Scalar::MetalCapture
                | Scalar::Nvext
        );
        assert_eq!(state.reset_by, reset.then_some(Origin::Line(1)), "{scalar}");
    }
    // Then the trees are upstream Wine's.
    assert_eq!(
        crate::runtime::effective_dxgi(game.dxgi(), crate::runtime::Arch::X86_64),
        Dxgi::Wined3d
    );
    assert_eq!(
        crate::runtime::effective_d3d8(game.d3d8(), crate::runtime::Arch::I386),
        D3d8::Wined3d
    );
    // A rule folded later sets it again, and the reset is gone.
    let table = with_lines("exe=*;dpi_aware=default\nexe=game.exe;dpi_aware=false");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.dpi_aware(), Some(false));
    assert_eq!(game.scalar(Scalar::DpiAware).reset_by.as_ref(), None);
    assert_eq!(
        game.scalar(Scalar::DpiAware).set_by.as_ref(),
        Some(&Origin::Line(2))
    );
    let other = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(other.dpi_aware(), None);
    assert_eq!(
        other.scalar(Scalar::DpiAware).reset_by.as_ref(),
        Some(&Origin::Line(1))
    );
}

#[test]
fn a_default_dll_override_hands_gecko_back_to_the_registry() {
    // The built-in entry for mshtml comes out, whatever the spelling.
    for text in [
        "exe=*;dll_overrides=mshtml=default",
        "exe=*;dll_overrides=MSHTML.dll=default",
    ] {
        let table = with_lines(text);
        let game = table.resolve("game.exe", &VersionInfo::default(), None);
        assert_eq!(game.dll_overrides, [d3dx_override()], "{text}");
        assert_eq!(game.dll_overrides_from, [Origin::BuiltIn], "{text}");
        assert_eq!(game.dll_overrides_reset.len(), 1, "{text}");
        assert_eq!(
            game.dll_overrides_reset.first().map(|r| &r.removed),
            Some(&vec![Origin::BuiltIn]),
            "{text}"
        );
    }
    // No built-in entry names mscoree, so this resets nothing, in
    // rundll32.exe neither.
    let table = with_lines("exe=*;dll_overrides=mscoree=default");
    for exe in ["game.exe", "rundll32.exe"] {
        let resolution = table.resolve(exe, &VersionInfo::default(), None);
        assert_eq!(resolution.dll_overrides, wildcard_overrides(), "{exe}");
        assert_eq!(
            resolution.dll_overrides_reset,
            [DllOverrideReset {
                module: "mscoree".into(),
                by: Origin::Line(1),
                removed: Vec::new(),
            }],
            "{exe}"
        );
        assert_eq!(final_order(&resolution, "mscoree"), None, "{exe}");
    }
    // A module no entry names is reported with nothing removed, and a
    // later entry gives a reset module a load order again.
    let table = with_lines("exe=*;dll_overrides=d3d12=default;dll_overrides=mscoree=b");
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(game.dll_overrides, wildcard_overrides_and(&["mscoree=b"]));
    assert_eq!(
        game.dll_overrides_reset,
        [DllOverrideReset {
            module: "d3d12".into(),
            by: Origin::Line(1),
            removed: Vec::new(),
        }]
    );
}

#[test]
fn a_launch_wide_rule_beats_the_builtin_dpi_default() {
    // Both are plain `*` rules, so specificity does not separate them.
    // The launcher's rule comes after the built-ins in the table, and
    // the stable sort in `resolve` keeps that order.
    let table = with_lines("exe=*;dpi_aware=false");
    let resolution = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(resolution.dpi_aware(), Some(false));
    assert_eq!(
        resolution.scalar(Scalar::DpiAware).set_by.as_ref(),
        Some(&Origin::Line(1))
    );
}

#[test]
fn a_rule_for_one_program_makes_it_unaware() {
    let table = with_lines("exe=old.exe;dpi_aware=false");
    assert_eq!(
        table
            .resolve("Old.exe", &VersionInfo::default(), None)
            .dpi_aware(),
        Some(false)
    );
    assert_eq!(
        table
            .resolve("other.exe", &VersionInfo::default(), None)
            .dpi_aware(),
        Some(true)
    );
}

#[test]
fn a_launch_wide_rule_re_enables_gecko_after_the_builtins() {
    // What a launcher sends for a top-level `dll_overrides`: its own `*`
    // rule. Within the wildcard tier the rules fold in table order, which
    // puts the built-ins first, and ntdll keeps the last entry for a
    // module, so `mshtml=b` wins over the built-in `mshtml=`.
    let table = with_lines("exe=*;dll_overrides=mshtml=b");
    let resolution = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(
        resolution.dll_overrides,
        wildcard_overrides_and(&["mshtml=b"])
    );
    assert_eq!(final_order(&resolution, "mshtml"), Some("b"));
    assert_eq!(
        resolution.dll_overrides_from,
        [Origin::BuiltIn, Origin::BuiltIn, Origin::Line(1)]
    );
    assert_eq!(table.duplicate_matchers(), []);
}

#[test]
fn every_process_disables_gecko_and_leaves_mono_alone() {
    // ntdll loads mscoree for every IL-only image, so a .NET 5+ program
    // needs it; mshtml prompts for Gecko from any process.
    let game = plain();
    assert_eq!(final_order(&game, "mshtml"), Some(""));
    assert_eq!(final_order(&game, "mscoree"), None);
    let dotnet = Table::builtin().resolve("DotNetApp.exe", &VersionInfo::default(), None);
    assert_eq!(dotnet, game);
}

#[test]
fn rundll32_keeps_mscoree_so_wineboot_installs_wine_mono() {
    // wineboot runs wine.inf's RegisterDlls in rundll32.exe, whose
    // DllRegisterServer of mscoree installs the bundle's Wine Mono into the
    // prefix; with the runtime in the bundle it opens no installer. So no
    // built-in rule names rundll32.exe, and it gets what every process gets.
    let table = Table::builtin();
    assert!(rule(&table, "rundll32.exe").is_err());
    for exe in ["rundll32.exe", "RUNDLL32.EXE"] {
        let rundll32 = table.resolve(exe, &VersionInfo::default(), None);
        assert_eq!(rundll32, plain(), "{exe}");
        assert_eq!(final_order(&rundll32, "mscoree"), None, "{exe}");
    }
    // A launcher rule for rundll32.exe, which needs no fingerprint, keeps
    // the support package out of a prefix, and reaches no other process.
    let table = with_lines("exe=rundll32.exe;dll_overrides=mscoree=");
    let rundll32 = table.resolve("rundll32.exe", &VersionInfo::default(), None);
    assert_eq!(final_order(&rundll32, "mscoree"), Some(""));
    let game = table.resolve("game.exe", &VersionInfo::default(), None);
    assert_eq!(final_order(&game, "mscoree"), None);
}

#[test]
fn every_process_loads_d3dx_and_d3dcompiler_native_then_builtin() {
    // One `*` rule without a fingerprint, with one entry that names every
    // D3DX and D3DCompiler DLL Wine builds. The order is `n,b`: plain `n`
    // would fail to load a DLL that has only Wine's placeholder in the
    // prefix.
    let rule = native_d3dx_and_d3dcompiler();
    assert!(defaults().contains(&rule));
    assert!(rule.exe.is_any());
    assert_eq!(
        (rule.company(), rule.product(), rule.original_filename()),
        (None, None, None)
    );
    assert_eq!(rule.dll_overrides, [d3dx_override()]);
    let modules: Vec<&str> = rule
        .dll_overrides
        .iter()
        .flat_map(DllOverride::modules)
        .collect();
    assert_eq!(modules, D3DX_AND_D3DCOMPILER);
    assert!(
        rule.dll_overrides
            .iter()
            .all(|entry| entry.order() == "n,b")
    );
    // Every process gets it from the built-in rule, whatever its name or
    // version resource, the programs with a built-in rule of their own
    // included.
    let steam = version_of(&steam_web_helper());
    let nfs = VersionInfo {
        company: "Electronic Arts".into(),
        product: "Need for Speed ProStreet".into(),
        original_filename: "nfs.exe".into(),
        arch: None,
    };
    let table = Table::builtin();
    for (exe, version) in [
        ("game.exe", VersionInfo::default()),
        ("nfs.exe", nfs),
        ("WoW.exe", wow_version()),
        ("steamwebhelper.exe", steam),
    ] {
        let resolution = table.resolve(exe, &version, None);
        let at = resolution
            .dll_overrides
            .iter()
            .position(|entry| *entry == d3dx_override());
        assert_eq!(
            at.and_then(|at| resolution.dll_overrides_from.get(at)),
            Some(&Origin::BuiltIn),
            "{exe}"
        );
        for module in D3DX_AND_D3DCOMPILER {
            assert_eq!(
                final_order(&resolution, module),
                Some("n,b"),
                "{exe} {module}"
            );
        }
    }
    // Steam's web helper ships `D3DCompiler_47.dll` in its own folder and
    // loads it native too.
    let helper = table.resolve("steamwebhelper.exe", &version_of(&steam_web_helper()), None);
    assert_eq!(final_order(&helper, "D3DCompiler_47.dll"), Some("n,b"));
    // No other built-in rule gives one of these DLLs a load order.
    for other in table.rules.iter().filter(|r| **r != rule) {
        for entry in &other.dll_overrides {
            assert!(
                !entry.modules().any(|m| D3DX_AND_D3DCOMPILER
                    .iter()
                    .any(|d| d.eq_ignore_ascii_case(m))),
                "{}",
                other.matchers()
            );
        }
    }
}

#[test]
fn a_later_rule_changes_the_order_of_one_d3dx_or_d3dcompiler_dll() {
    // A launcher's `*` rule and its rule for one game both fold after the
    // built-in `*` rule, and ntdll keeps the last entry for a module, so
    // each wins for the DLL it names and the other DLLs keep `n,b`.
    let table =
        with_lines("exe=game.exe;dll_overrides=d3dcompiler_43=n\nexe=*;dll_overrides=d3dx9_34=b");
    let game = table.resolve("Game.exe", &VersionInfo::default(), None);
    assert_eq!(
        game.dll_overrides,
        wildcard_overrides_and(&["d3dx9_34=b", "d3dcompiler_43=n"])
    );
    assert_eq!(final_order(&game, "d3dcompiler_43"), Some("n"));
    assert_eq!(final_order(&game, "D3DX9_34.dll"), Some("b"));
    assert_eq!(final_order(&game, "d3dx9_43"), Some("n,b"));
    let other = table.resolve("other.exe", &VersionInfo::default(), None);
    assert_eq!(final_order(&other, "d3dcompiler_43"), Some("n,b"));
    assert_eq!(final_order(&other, "d3dx9_34"), Some("b"));
    // `default` takes one DLL out of the built-in entry, so the registry
    // and WINEDLLOVERRIDES decide for it again; the others keep `n,b`.
    let table = with_lines("exe=game.exe;dll_overrides=D3DX9_34.dll=default");
    let game = table.resolve("Game.exe", &VersionInfo::default(), None);
    assert_eq!(
        game.dll_overrides,
        [
            DllOverride::literal("mshtml="),
            d3dx_override_without(&["d3dx9_34"])
        ]
    );
    assert_eq!(final_order(&game, "d3dx9_34"), None);
    assert_eq!(final_order(&game, "d3dx9_33"), Some("n,b"));
    assert_eq!(
        game.dll_overrides_reset,
        [DllOverrideReset {
            module: "D3DX9_34.dll".into(),
            by: Origin::Line(1),
            removed: vec![Origin::BuiltIn],
        }]
    );
}

#[test]
fn an_arguments_override_drops_a_builtin_programs_switch() -> TestResult {
    let table = Table::builtin();
    let bitwarden = rule(&table, "Bitwarden.exe")?;
    let version = version_of(bitwarden);
    let from = Origin::BuiltInFor(bitwarden.matchers());
    // A rule from WINE_COMPATDB for the program folds after the built-in
    // one, with or without a fingerprint, and replaces its switch.
    for (text, want) in [
        (
            "exe=Bitwarden.exe;company=Bitwarden;arguments_override=",
            vec![],
        ),
        ("exe=Bitwarden.exe;arguments_override=-x", vec!["-x"]),
    ] {
        let table = with_lines(text);
        let program = table.resolve("Bitwarden.exe", &version, None);
        assert_eq!(program.arguments, want, "{text}");
        assert_eq!(
            program.arguments_dropped,
            [ArgumentsDropped {
                by: Origin::Line(1),
                entries: vec![(Argument::new("--no-sandbox")?, from.clone())],
            }],
            "{text}"
        );
    }
    // A `*` override folds before it: the switch is appended after it.
    let table = with_lines("exe=*;arguments_override=-x");
    let program = table.resolve("Bitwarden.exe", &version, None);
    assert_eq!(program.arguments, ["-x", "--no-sandbox"]);
    assert_eq!(program.arguments_dropped, []);
    Ok(())
}

#[test]
fn a_steam_rule_keeps_the_switches_of_the_builtin_rules_for_a_program() -> TestResult {
    for (exe, switch) in [
        ("GTAIV.exe", "-availablevidmem 2048.0"),
        ("Bitwarden.exe", "--no-sandbox"),
    ] {
        // The field stays in the rule and its text, and the fold ignores it,
        // with or without entries. The rule's own `arguments` still append.
        for (text, want) in [
            ("exe=steam:12210;arguments_override=-x", vec![switch]),
            ("exe=steam:12210;arguments_override=", vec![switch]),
            (
                "exe=steam:12210;arguments_override=-x;arguments=-own",
                vec![switch, "-own"],
            ),
        ] {
            let table = with_lines(text);
            assert_eq!(table.to_string(), text);
            let version = version_of(rule(&table, exe)?);
            let program = table.resolve(exe, &version, Some(12210));
            assert_eq!(program.arguments, want, "{exe} {text}");
            assert_eq!(program.arguments_dropped, [], "{exe} {text}");
            assert_eq!(
                program.arguments_override_ignored,
                [Origin::Line(1)],
                "{exe} {text}"
            );
            // Without the id the rule does not match, so nothing is ignored.
            let other = table.resolve(exe, &version, None);
            assert_eq!(other.arguments_override_ignored, [], "{exe} {text}");
        }
        // A rule for the program itself still replaces the switch.
        let text = format!("exe={exe};arguments_override=-x");
        let table = with_lines(&text);
        let version = version_of(rule(&table, exe)?);
        let program = table.resolve(exe, &version, Some(12210));
        assert_eq!(program.arguments, ["-x"], "{exe}");
        assert_eq!(program.arguments_override_ignored, [], "{exe}");
        assert_eq!(program.arguments_dropped.len(), 1, "{exe}");
    }
    Ok(())
}

#[test]
fn a_steam_rule_beats_the_builtin_pins_of_every_program_that_holds_the_id() -> TestResult {
    let id = Some(12210);
    let table = with_lines("exe=steam:12210;dxgi=wined3d");
    let helper = version_of(rule(&table, "SocialClubHelper.exe")?);
    let held = table.resolve("SocialClubHelper.exe", &helper, id);
    assert_eq!(held.dxgi(), Some(crate::Dxgi::Wined3d));
    assert_eq!(
        held.scalar(Scalar::Dxgi).set_by.as_ref(),
        Some(&Origin::Line(1))
    );
    assert_eq!(
        table.resolve("SocialClubHelper.exe", &helper, None).dxgi(),
        Some(crate::Dxgi::DxmtVkd3d)
    );

    let hud = |text: &str, version: &VersionInfo, exe: &str| {
        let mut resolution = with_lines(text).resolve(exe, version, id);
        resolution.fold_derived_env();
        (resolution.metal_hud(), final_hud_env(&resolution))
    };
    let on: Vec<String> = crate::metal_hud_env(true)
        .iter()
        .map(ToString::to_string)
        .collect();
    let (shown, env) = hud(
        "exe=steam:12210;metal_hud=true",
        &helper,
        "SocialClubHelper.exe",
    );
    assert_eq!(shown, Some(true));
    assert!(env.iter().all(|entry| on.contains(entry)), "{env:?}");

    // A fingerprint narrows it to the game: the helper keeps its pin.
    let narrow = "exe=steam:12210;product=Grand Theft Auto IV;metal_hud=true";
    let (shown, env) = hud(narrow, &helper, "SocialClubHelper.exe");
    assert_eq!(shown, Some(false));
    assert!(env.contains(&String::from("MTL_HUD_ENABLED=0")), "{env:?}");
    let game = version_of(rule(&table, "GTAIV.exe")?);
    assert_eq!(hud(narrow, &game, "GTAIV.exe").0, Some(true));
    Ok(())
}

#[test]
fn the_rules_for_one_program_match_the_real_binaries_resources() {
    // Guards the fingerprints against a typo: these are the strings read
    // out of the shipped exes. Each program gets its rule's value from
    // that rule.
    let steam = VersionInfo {
        company: "Valve Corporation".into(),
        product: "Steam Client WebHelper".into(),
        original_filename: "steamwebhelper.exe".into(),
        arch: None,
    };
    let social = VersionInfo {
        company: "Take-Two Interactive Software, Inc.".into(),
        product: "Social Club UI".into(),
        original_filename: "SocialClubHelper.exe".into(),
        arch: None,
    };
    let gta = VersionInfo {
        company: "Rockstar Games".into(),
        product: "Grand Theft Auto IV".into(),
        original_filename: "GTAIV.exe".into(),
        arch: None,
    };
    // NosTale's client names its company and nothing else.
    let nostale = VersionInfo {
        company: "Entwell".into(),
        ..VersionInfo::default()
    };
    let table = Table::builtin();
    let builtin = |m: &str| Origin::BuiltInFor(m.into());
    let r = table.resolve("steamwebhelper.exe", &steam, None);
    assert_eq!(
        r.scalar(Scalar::Dxgi).set_by,
        Some(builtin(
            "steamwebhelper.exe (Valve Corporation, Steam Client WebHelper)"
        ))
    );
    let r = table.resolve("SocialClubHelper.exe", &social, None);
    let social_rule = "SocialClubHelper.exe (Take-Two Interactive Software, Social Club UI)";
    assert_eq!(r.scalar(Scalar::Dxgi).set_by, Some(builtin(social_rule)));
    let r = table.resolve("GTAIV.exe", &gta, None);
    assert_eq!(
        r.arguments_from,
        [builtin("GTAIV.exe (Rockstar Games, Grand Theft Auto IV)")]
    );
    let r = table.resolve("NostaleClientX.exe", &nostale, None);
    assert_eq!(
        r.scalar(Scalar::DpiAware).set_by.as_ref(),
        Some(&builtin("NostaleClientX.exe (Entwell)"))
    );
    let r = table.resolve("AoK HD.exe", &aoe2_hd_version(), None);
    assert_eq!(
        r.scalar(Scalar::DpiAware).set_by.as_ref(),
        Some(&builtin("AoK HD.exe (Microsoft Corporation)"))
    );
    let r = table.resolve("WoW.exe", &wow_version(), None);
    assert_eq!(
        r.scalar(Scalar::LargeAddressAware).set_by.as_ref(),
        Some(&wow())
    );
    let r = table.resolve("DungeonSiege2.exe", &dungeon_siege_2_version(), None);
    assert_eq!(
        r.scalar(Scalar::ForceNx).set_by.as_ref(),
        Some(&builtin(
            "DungeonSiege2.exe (Gas Powered Games, Gas Powered Games Dungeon Siege II)"
        ))
    );
    // An unrelated program of the same name gets only the `*` rules.
    for exe in [
        "steamwebhelper.exe",
        "SocialClubHelper.exe",
        "GTAIV.exe",
        "GTA5_Enhanced.exe",
        "NostaleClientX.exe",
        "AoK HD.exe",
        "WoW.exe",
        "Bitwarden.exe",
        "msedgewebview2.exe",
        "DungeonSiege2.exe",
        "launcher.exe",
        "superposition.exe",
    ] {
        assert_eq!(
            table.resolve(exe, &VersionInfo::default(), None),
            plain(),
            "{exe}"
        );
    }
}

#[test]
fn the_nostale_client_is_dpi_unaware_and_nothing_else_changes() {
    // The fingerprinted rule beats the DPI default for the client alone;
    // every other setting stays the wildcards'.
    let nostale = VersionInfo {
        company: "Entwell".into(),
        ..VersionInfo::default()
    };
    let table = Table::builtin();
    let mut expected = plain();
    set_by(
        &mut expected,
        Scalar::DpiAware,
        ScalarValue::Bool(false),
        &Origin::BuiltInFor("NostaleClientX.exe (Entwell)".into()),
    );
    assert_eq!(
        table.resolve("NostaleClientX.exe", &nostale, None),
        expected
    );
    assert_eq!(
        table
            .resolve("NostaleClientX.exe", &VersionInfo::default(), None)
            .dpi_aware(),
        Some(true)
    );
}

/// The version resource of Bitwarden desktop's `Bitwarden.exe` 2026.11.0, as
/// compatdb.so reads it from the shipped exe, in a process of `arch`. The
/// ARM64 and the x64 build have the same strings.
fn bitwarden_version(arch: Arch) -> VersionInfo {
    VersionInfo {
        company: "Bitwarden Inc.".into(),
        product: "Bitwarden".into(),
        original_filename: String::new(),
        arch: Some(arch),
    }
}

#[test]
fn only_the_arm64_build_of_bitwarden_runs_without_the_sandbox() {
    let table = Table::builtin();
    let from = Origin::BuiltInFor("Bitwarden.exe [aarch64] (Bitwarden Inc., Bitwarden)".into());
    let mut expected = plain();
    expected.arguments = vec![Argument::literal("--no-sandbox")];
    expected.arguments_from = vec![from];
    assert_eq!(
        table.resolve("Bitwarden.exe", &bitwarden_version(Arch::Aarch64), None),
        expected
    );
    // The x64 build keeps its sandbox, which works there, and so does a
    // 32-bit one or a process whose arch is not known.
    for arch in [Arch::X86_64, Arch::I386] {
        assert_eq!(
            table.resolve("Bitwarden.exe", &bitwarden_version(arch), None),
            plain(),
            "{arch}"
        );
    }
    let unknown = VersionInfo {
        arch: None,
        ..bitwarden_version(Arch::Aarch64)
    };
    assert_eq!(table.resolve("Bitwarden.exe", &unknown, None), plain());
    // Another ARM64 program of the same name gets only the `*` rules.
    let other = VersionInfo {
        arch: Some(Arch::Aarch64),
        ..VersionInfo::default()
    };
    assert_eq!(table.resolve("Bitwarden.exe", &other, None), plain());
}

#[test]
fn the_arguments_of_the_arm64_bitwarden_rule_reach_the_command_line_once() {
    let table = Table::builtin();
    let resolution = table.resolve("Bitwarden.exe", &bitwarden_version(Arch::Aarch64), None);
    let exe = "\"C:\\Program Files\\Bitwarden\\Bitwarden.exe\"";
    let (cmdline, appended) =
        crate::runtime::append_cmdline_each(&utf16(exe), &resolution.arguments);
    assert_eq!(appended, [true]);
    assert_eq!(
        cmdline.map(|c| String::from_utf16_lossy(&c)),
        Some(format!("{exe} --no-sandbox"))
    );
    // A Chromium child inherits the switch and does not get it again.
    let child = "Bitwarden.exe --type=renderer --no-sandbox";
    let (cmdline, appended) =
        crate::runtime::append_cmdline_each(&utf16(child), &resolution.arguments);
    assert_eq!(appended, [false]);
    assert_eq!(cmdline, None);
    // A child the browser starts without the switch gets it appended.
    let child = "Bitwarden.exe --type=utility --utility-sub-type=network.mojom.NetworkService";
    let (cmdline, appended) =
        crate::runtime::append_cmdline_each(&utf16(child), &resolution.arguments);
    assert_eq!(appended, [true]);
    assert_eq!(
        cmdline.map(|c| String::from_utf16_lossy(&c)),
        Some(format!("{child} --no-sandbox"))
    );
}

/// The version resource of the WebView2 runtime's `msedgewebview2.exe`
/// 159.0.4402.72, as compatdb.so reads it from the shipped exe, in a process
/// of `arch`.
fn webview2_version(arch: Arch) -> VersionInfo {
    VersionInfo {
        company: "Microsoft Corporation".into(),
        product: "Microsoft Edge WebView2".into(),
        original_filename: "msedgewebview2.exe".into(),
        arch: Some(arch),
    }
}

const WEBVIEW2_SWITCH: &str = "--disable-features=ForceSWDCompWhenDCompFallbackRequired";

/// What the WebView2 rule for every arch resolves to on its own.
fn webview2_without_software_dcomp() -> Resolution {
    let mut expected = plain();
    expected.arguments = vec![Argument::literal(WEBVIEW2_SWITCH)];
    expected.arguments_from = vec![Origin::BuiltInFor(
        "msedgewebview2.exe (Microsoft Corporation, Microsoft Edge WebView2)".into(),
    )];
    expected
}

#[test]
fn only_the_arm64_webview2_runtime_runs_without_the_sandbox() {
    let table = Table::builtin();
    let mut expected = webview2_without_software_dcomp();
    expected
        .arguments
        .insert(0, Argument::literal("--no-sandbox"));
    expected.arguments_from.insert(
        0,
        Origin::BuiltInFor(
            "msedgewebview2.exe [aarch64] (Microsoft Corporation, Microsoft Edge WebView2)".into(),
        ),
    );
    assert_eq!(
        table.resolve("msedgewebview2.exe", &webview2_version(Arch::Aarch64), None),
        expected
    );
    // The x64 runtime keeps its sandbox, and so does a process whose arch
    // is not known.
    for arch in [Arch::X86_64, Arch::I386] {
        assert_eq!(
            table.resolve("msedgewebview2.exe", &webview2_version(arch), None),
            webview2_without_software_dcomp(),
            "{arch}"
        );
    }
    let unknown = VersionInfo {
        arch: None,
        ..webview2_version(Arch::Aarch64)
    };
    assert_eq!(
        table.resolve("msedgewebview2.exe", &unknown, None),
        webview2_without_software_dcomp()
    );
    // Another ARM64 program of the same name gets only the `*` rules.
    let other = VersionInfo {
        arch: Some(Arch::Aarch64),
        ..VersionInfo::default()
    };
    assert_eq!(table.resolve("msedgewebview2.exe", &other, None), plain());
    // So does Edge itself, which has the same company but another product.
    let edge = VersionInfo {
        product: "Microsoft Edge".into(),
        ..webview2_version(Arch::Aarch64)
    };
    assert_eq!(table.resolve("msedgewebview2.exe", &edge, None), plain());
}

#[test]
fn the_arguments_of_the_arm64_webview2_rules_reach_the_command_line_once() {
    let table = Table::builtin();
    let resolution = table.resolve("msedgewebview2.exe", &webview2_version(Arch::Aarch64), None);
    let exe = "\"C:\\Program Files (x86)\\Microsoft\\EdgeWebView\\Application\\159.0.4402.72\\\
               msedgewebview2.exe\" --embedded-browser-webview=1";
    let (cmdline, appended) =
        crate::runtime::append_cmdline_each(&utf16(exe), &resolution.arguments);
    assert_eq!(appended, [true, true]);
    assert_eq!(
        cmdline.map(|c| String::from_utf16_lossy(&c)),
        Some(format!("{exe} --no-sandbox {WEBVIEW2_SWITCH}"))
    );
    // A child the browser starts with the switches does not get them again.
    let child = format!("msedgewebview2.exe --type=gpu-process --no-sandbox {WEBVIEW2_SWITCH}");
    let (cmdline, appended) =
        crate::runtime::append_cmdline_each(&utf16(&child), &resolution.arguments);
    assert_eq!(appended, [false, false]);
    assert_eq!(cmdline, None);
}

#[test]
fn every_build_of_the_webview2_runtime_runs_without_software_dcomp() {
    let table = Table::builtin();
    let expected = webview2_without_software_dcomp();
    for arch in [Arch::Aarch64, Arch::X86_64] {
        let resolution = table.resolve("msedgewebview2.exe", &webview2_version(arch), None);
        assert_eq!(
            resolution.arguments.last(),
            expected.arguments.last(),
            "{arch}"
        );
        assert_eq!(
            resolution.arguments_from.last(),
            expected.arguments_from.last(),
            "{arch}"
        );
    }
    // Another program of that name gets only the `*` rules.
    assert_eq!(
        table.resolve("msedgewebview2.exe", &VersionInfo::default(), None),
        plain()
    );
}

#[test]
fn the_webview2_switch_joins_the_list_the_host_app_passes() {
    let table = Table::builtin();
    let resolution = table.resolve("msedgewebview2.exe", &webview2_version(Arch::Aarch64), None);
    // The browser process of a Tauri app, which disables features of its own.
    let browser = "\"C:\\Program Files (x86)\\Microsoft\\EdgeWebView\\Application\\159.0.4402.72\\\
                   msedgewebview2.exe\" --embedded-browser-webview=1 \
                   --disable-features=msWebOOUI,msPdfOOUI,msSmartScreenProtection";
    let (cmdline, appended) =
        crate::runtime::append_cmdline_each(&utf16(browser), &resolution.arguments);
    assert_eq!(appended, [true, true]);
    assert_eq!(
        cmdline.map(|c| String::from_utf16_lossy(&c)),
        Some(format!(
            "{browser} --no-sandbox \
             --disable-features=ForceSWDCompWhenDCompFallbackRequired,\
             msWebOOUI,msPdfOOUI,msSmartScreenProtection"
        ))
    );
    // A child whose list already names the feature is left alone.
    let child = "msedgewebview2.exe --type=gpu-process --no-sandbox \
                 --disable-features=ForceSWDCompWhenDCompFallbackRequired,msWebOOUI";
    let (cmdline, appended) =
        crate::runtime::append_cmdline_each(&utf16(child), &resolution.arguments);
    assert_eq!((cmdline, appended), (None, vec![false, false]));
}

#[test]
fn the_webview2_crashpad_handler_keeps_its_command_line() {
    // The handler the browser starts, as the runtime starts it: both rules
    // match it, and neither switch reaches it, so it stays up.
    let table = Table::builtin();
    let resolution = table.resolve("msedgewebview2.exe", &webview2_version(Arch::Aarch64), None);
    assert_eq!(resolution.arguments, ["--no-sandbox", WEBVIEW2_SWITCH]);
    let handler = "\"C:\\Program Files (x86)\\Microsoft\\EdgeWebView\\Application\\159.0.4402.72\\\
                   msedgewebview2.exe\" --type=crashpad-handler \
                   --user-data-dir=C:\\users\\user\\AppData\\Local\\app\\EBWebView /prefetch:4 \
                   --monitor-self-annotation=ptype=crashpad-handler \
                   --user-stream-region=96,655";
    let (cmdline, appended) =
        crate::runtime::append_cmdline_each(&utf16(handler), &resolution.arguments);
    assert_eq!((cmdline, appended), (None, vec![false, false]));
}

#[test]
fn two_rules_for_the_webview2_runtime_both_append() {
    // A launcher's rule for the program folds after the built-in one, and
    // both lists of arguments apply.
    let table = with_lines("exe=msedgewebview2.exe;arguments=--no-sandbox");
    let resolution = table.resolve("msedgewebview2.exe", &webview2_version(Arch::X86_64), None);
    assert_eq!(resolution.arguments, [WEBVIEW2_SWITCH, "--no-sandbox"]);
    // So do two built-in rules with the same matchers, in table order.
    let sandbox = Rule {
        arguments: vec![Argument::literal("--no-sandbox")],
        ..webview2_no_software_dcomp()
    };
    let table = Table::of_builtin(vec![sandbox, webview2_no_software_dcomp()]);
    let resolution = table.resolve("msedgewebview2.exe", &webview2_version(Arch::X86_64), None);
    assert_eq!(resolution.arguments, ["--no-sandbox", WEBVIEW2_SWITCH]);
}

/// The version resource of Age of Empires II HD's `AoK HD.exe`, as
/// compatdb.so reads it from the shipped exe.
fn aoe2_hd_version() -> VersionInfo {
    VersionInfo {
        company: "Microsoft Corporation".into(),
        product: "age2_x1".into(),
        original_filename: "age2_x1.exe".into(),
        arch: None,
    }
}

#[test]
fn age_of_empires_ii_hd_is_dpi_unaware_and_nothing_else_changes() {
    // The fingerprinted rule beats the DPI default for the game alone;
    // every other setting stays the wildcards'.
    let table = Table::builtin();
    let mut expected = plain();
    set_by(
        &mut expected,
        Scalar::DpiAware,
        ScalarValue::Bool(false),
        &Origin::BuiltInFor("AoK HD.exe (Microsoft Corporation)".into()),
    );
    assert_eq!(
        table.resolve("AoK HD.exe", &aoe2_hd_version(), None),
        expected
    );
    // Only the company is pinned, so a build with another product name
    // still matches.
    let newer = VersionInfo {
        product: "Age of Empires II HD".into(),
        ..aoe2_hd_version()
    };
    assert_eq!(
        table.resolve("AoK HD.exe", &newer, None).dpi_aware(),
        Some(false)
    );
    // An executable of another name with the same version resource keeps
    // the default, and so does one of the same name from another company.
    assert_eq!(
        table
            .resolve("age2_x1.exe", &aoe2_hd_version(), None)
            .dpi_aware(),
        Some(true)
    );
    let other = VersionInfo {
        company: "Some Vendor".into(),
        ..aoe2_hd_version()
    };
    assert_eq!(table.resolve("AoK HD.exe", &other, None), plain());
}

#[test]
fn gta_san_andreas_keeps_wines_no_execute_and_nothing_else_changes() {
    // The game has no company or product name, so its file name alone
    // selects the rule, in any case; every other setting stays the wildcards'.
    let table = Table::builtin();
    let mut expected = plain();
    set_by(
        &mut expected,
        Scalar::ForceNx,
        ScalarValue::Bool(false),
        &Origin::BuiltInFor("gta_sa.exe".into()),
    );
    for exe in ["gta_sa.exe", "GTA_SA.EXE"] {
        assert_eq!(
            table.resolve(exe, &VersionInfo::default(), None),
            expected,
            "{exe}"
        );
    }
    // Programs with a similar name keep the default.
    for exe in ["gta_sa_launcher.exe", "sa.exe", "GTAIV.exe"] {
        assert_eq!(
            table.resolve(exe, &VersionInfo::default(), None),
            plain(),
            "{exe}"
        );
    }
}

/// The version resource of Dungeon Siege II's `DungeonSiege2.exe`, as
/// compatdb.so logs it for the Steam build.
fn dungeon_siege_2_version() -> VersionInfo {
    VersionInfo {
        company: "Gas Powered Games".into(),
        product: "Gas Powered Games Dungeon Siege II".into(),
        original_filename: "DungeonSiege2".into(),
        arch: Some(Arch::I386),
    }
}

#[test]
fn dungeon_siege_2_keeps_wines_no_execute_and_nothing_else_changes() {
    // The fingerprinted rule beats the no-execute default for the game
    // alone; every other setting stays the wildcards'.
    let table = Table::builtin();
    let mut expected = plain();
    set_by(
        &mut expected,
        Scalar::ForceNx,
        ScalarValue::Bool(false),
        &Origin::BuiltInFor(
            "DungeonSiege2.exe (Gas Powered Games, Gas Powered Games Dungeon Siege II)".into(),
        ),
    );
    assert_eq!(
        table.resolve("DungeonSiege2.exe", &dungeon_siege_2_version(), None),
        expected
    );
    // An executable of another name with the same version resource keeps
    // the default, and so does one of the same name from another company or
    // with another product.
    assert_eq!(
        table.resolve("DS2VideoConfig.exe", &dungeon_siege_2_version(), None),
        plain()
    );
    for other in [
        VersionInfo {
            company: "Some Vendor".into(),
            ..dungeon_siege_2_version()
        },
        VersionInfo {
            product: "Some Product".into(),
            ..dungeon_siege_2_version()
        },
    ] {
        assert_eq!(table.resolve("DungeonSiege2.exe", &other, None), plain());
    }
}

/// The version resource of `launcher.exe`, `superposition.exe` and the
/// top-level `Superposition.exe` of Unigine Superposition 1.1, which has no
/// original file name.
fn superposition_version() -> VersionInfo {
    VersionInfo {
        company: "UNIGINE".into(),
        product: "UNIGINE Superposition Benchmark".into(),
        original_filename: String::new(),
        arch: Some(Arch::X86_64),
    }
}

#[test]
fn superpositions_launcher_gets_amds_vendor_id_and_the_benchmark_does_not() {
    let table = Table::builtin();
    let vendor = env("DXMT_CONFIG", "dxgi.customVendorId=1002");
    let fex = "FEX_X87REDUCEDPRECISION=1";
    for (exe, entry) in [
        ("launcher.exe", vendor),
        ("superposition.exe", env("DXMT_CONFIG", "")),
        ("Superposition.exe", env("DXMT_CONFIG", "")),
    ] {
        let mut resolution = table.resolve(exe, &superposition_version(), None);
        assert_eq!(
            resolution.env,
            wildcard_env_and(std::slice::from_ref(&entry)),
            "{exe}"
        );
        // It applies whether or not the process has the variable, as the
        // benchmark has it from its launcher.
        assert_eq!(
            applied(&resolution, &["DXMT_CONFIG"]).0,
            [fex, &entry.to_string()],
            "{exe}"
        );
        // Nothing but the environment changes.
        resolution.env = plain().env;
        resolution.env_from = plain().env_from;
        assert_eq!(resolution, plain(), "{exe}");
    }
    // Another program of UNIGINE's, and one of the same name from another
    // company or with another product, gets only the `*` rules.
    assert_eq!(
        table.resolve("superposition_cli.exe", &superposition_version(), None),
        plain()
    );
    for other in [
        VersionInfo {
            company: "Some Vendor".into(),
            ..superposition_version()
        },
        VersionInfo {
            product: "Some Product".into(),
            ..superposition_version()
        },
    ] {
        for exe in ["launcher.exe", "superposition.exe"] {
            assert_eq!(table.resolve(exe, &other, None), plain(), "{exe}");
        }
    }
}

#[test]
fn superpositions_benchmark_loses_the_variable_its_launcher_was_given() -> TestResult {
    let table = Table::builtin();
    let run = |exe: &str, block: &[u16]| {
        let steps = table
            .resolve(exe, &superposition_version(), None)
            .env_steps(|name| crate::runtime::env_value(block, name).is_some());
        let entries = crate::runtime::env_to_apply(&steps, block, |_| None);
        crate::runtime::merge_env(block, &entries)
    };
    let launcher = run("launcher.exe", &utf16("A=1\0\0")).ok_or("the launcher's block")?;
    let config = |block: &[u16]| crate::runtime::env_value(block, "DXMT_CONFIG");
    assert_eq!(
        config(&launcher).as_deref(),
        Some("dxgi.customVendorId=1002")
    );
    let benchmark = run("superposition.exe", &launcher).ok_or("the benchmark's block")?;
    assert_eq!(config(&benchmark), None);
    assert_eq!(
        crate::runtime::env_value(&benchmark, "A").as_deref(),
        Some("1")
    );
    Ok(())
}

/// `text` in UTF-16, as a process's command line or environment block holds
/// it.
fn utf16(text: &str) -> Vec<u16> {
    text.encode_utf16().collect()
}

#[test]
fn half_life_2_and_team_fortress_2_get_noassert_by_their_steam_app_id() -> TestResult {
    let table = Table::builtin();
    // Their launchers have no version resource, so the processes have an
    // empty one; the app id alone matches, whatever the image name.
    for (app, exe) in [(220, "hl2.exe"), (440, "tf_win64.exe"), (440, "tf.exe")] {
        let pin = rule(&table, &format!("steam:{app}"))?;
        assert!(!pin.is_unfingerprinted(), "{exe}");
        let mut game = table.resolve(exe, &VersionInfo::default(), Some(app));
        assert_eq!(game.arguments, ["-noassert"], "{exe}");
        assert_eq!(
            game.arguments_from,
            [Origin::BuiltInFor(pin.matchers())],
            "{exe}"
        );
        // Nothing else changes for the game.
        game.arguments.clear();
        game.arguments_from.clear();
        assert_eq!(game, plain(), "{exe}");
    }
    // Another app id, no app id, and a Steam process, whose SteamAppId is
    // empty, get only the `*` rules.
    assert_eq!(crate::runtime::steam_app(&utf16("SteamAppId=\0\0")), None);
    assert_eq!(
        crate::runtime::steam_app(&utf16("SteamAppId=440\0\0")),
        Some(440)
    );
    for (exe, app) in [
        ("hl2.exe", Some(380)),
        ("hl2.exe", None),
        ("tf_win64.exe", None),
        ("steam.exe", None),
    ] {
        assert_eq!(
            table.resolve(exe, &VersionInfo::default(), app),
            plain(),
            "{exe} {app:?}"
        );
    }
    Ok(())
}

#[test]
fn noassert_is_appended_after_steams_arguments_and_never_twice() {
    let game = Table::builtin().resolve("hl2.exe", &VersionInfo::default(), Some(220));
    let steam = "\"C:\\hl2.exe\" -steam -game hl2 -novid";
    let (cmdline, appended) = crate::runtime::append_cmdline_each(&utf16(steam), &game.arguments);
    assert_eq!(appended, [true]);
    assert_eq!(
        cmdline.map(|c| String::from_utf16_lossy(&c)),
        Some(format!("{steam} -noassert"))
    );
    // A command line that already holds it, from the user's launch options,
    // stays as it is.
    let (cmdline, appended) =
        crate::runtime::append_cmdline_each(&utf16(&format!("{steam} -noassert")), &game.arguments);
    assert_eq!(appended, [false]);
    assert_eq!(cmdline, None);
}

/// The version resource of the EA app's executable `exe`, as compatdb.so
/// reads it from the shipped exe (EA app 13.847.2.6362) in an x64
/// process.
fn ea_app_version(exe: &str) -> VersionInfo {
    VersionInfo {
        company: "Electronic Arts".into(),
        product: "EA".into(),
        original_filename: exe.into(),
        arch: Some(Arch::X86_64),
    }
}

#[test]
fn the_ea_app_processes_that_load_the_overlay_disable_it() -> TestResult {
    // The executables of the EA app that name IGO64.dll, spelled out to
    // guard the list.
    assert_eq!(
        EA_OVERLAY_HOSTS,
        [
            "EADesktop.exe",
            "EASteamLauncher.exe",
            "EAEgsLauncher.exe",
            "PolicyProxy64.exe"
        ]
    );
    let table = Table::builtin();
    for exe in EA_OVERLAY_HOSTS {
        let pin = rule(&table, exe)?;
        assert_eq!(
            pin.matchers(),
            format!("{exe} (Electronic Arts, EA, {exe})"),
            "{exe}"
        );
        let host = table.resolve(exe, &ea_app_version(exe), None);
        assert_eq!(final_order(&host, "IGO64.dll"), Some(""), "{exe}");
        // IGO32.dll, which only a 32-bit process can load, keeps the
        // registry's order.
        assert_eq!(final_order(&host, "IGO32.dll"), None, "{exe}");
        // The one entry is the only change.
        let mut expected = plain();
        expected.dll_overrides.push(DllOverride::literal("igo64="));
        expected
            .dll_overrides_from
            .push(Origin::BuiltInFor(pin.matchers()));
        assert_eq!(host, expected, "{exe}");
    }
    Ok(())
}

#[test]
fn the_games_and_the_other_ea_app_processes_keep_the_overlay_dll() {
    // The override is for the processes that inject the overlay, not for
    // the games it is injected into, nor for another program of the same
    // name.
    let table = Table::builtin();
    let game = VersionInfo {
        company: "Electronic Arts".into(),
        product: "Dragon Age: Inquisition".into(),
        original_filename: "DragonAgeInquisition.exe".into(),
        arch: Some(Arch::X86_64),
    };
    let service = VersionInfo {
        product: "EA Background Service".into(),
        ..ea_app_version("EABackgroundService.exe")
    };
    let other = VersionInfo {
        company: "Some Vendor".into(),
        ..ea_app_version("EADesktop.exe")
    };
    for (exe, version) in [
        ("DragonAgeInquisition.exe", game),
        ("EABackgroundService.exe", service),
        ("EALauncher.exe", ea_app_version("EALauncher.exe")),
        ("EADesktop.exe", VersionInfo::default()),
        ("EADesktop.exe", other),
        ("EADesktop.exe", ea_app_version("EASteamLauncher.exe")),
    ] {
        let resolution = table.resolve(exe, &version, None);
        assert_eq!(final_order(&resolution, "igo64"), None, "{exe}");
        assert_eq!(
            resolution,
            table.resolve("game.exe", &version, None),
            "{exe}"
        );
    }
}

#[test]
fn a_launcher_rule_gives_one_ea_app_process_the_overlay_back() {
    // A rule for the executable folds after the fingerprinted built-in
    // one; `default` removes the built-in entry, and a later order wins.
    let version = ea_app_version("EASteamLauncher.exe");
    let table = with_lines("exe=EASteamLauncher.exe;dll_overrides=igo64=default");
    let host = table.resolve("EASteamLauncher.exe", &version, None);
    assert_eq!(final_order(&host, "igo64"), None);
    let table = with_lines("exe=EASteamLauncher.exe;dll_overrides=igo64=n");
    let host = table.resolve("EASteamLauncher.exe", &version, None);
    assert_eq!(final_order(&host, "igo64"), Some("n"));
    // A launcher's `*` rule folds before it and does not.
    let table = with_lines("exe=*;dll_overrides=igo64=n");
    let host = table.resolve("EASteamLauncher.exe", &version, None);
    assert_eq!(final_order(&host, "igo64"), Some(""));
    // The other hosts keep the built-in entry.
    let table = with_lines("exe=EASteamLauncher.exe;dll_overrides=igo64=default");
    let desktop = table.resolve("EADesktop.exe", &ea_app_version("EADesktop.exe"), None);
    assert_eq!(final_order(&desktop, "igo64"), Some(""));
}

#[test]
fn every_former_name_of_a_builtin_rule_says_what_does_it_now() -> TestResult {
    let names = [
        "dxmt",
        "mtld3d",
        "dpi-aware",
        "force-nx",
        "gcmouse",
        "opengl-egl",
        "no-mono-gecko",
        "fex-x87-reduced-precision",
        "vkd3d-proton-min-latency",
        "large-address-aware",
        "rockstar-launcher",
        "rockstar-social-club-ui",
        "steam-web-helper",
        "gta-iv",
        "nostale",
        "aoe2-hd",
    ];
    assert_eq!(former_names().collect::<Vec<_>>(), names);
    for name in names {
        let rule = former(name).ok_or(name)?;
        assert_eq!(rule.name(), name);
        assert_eq!(former(&name.to_ascii_uppercase()), Some(rule));
        assert!(!rule.instead_of_extending().is_empty(), "{name}");
        assert!(!rule.instead_of_turning_off().is_empty(), "{name}");
    }
    for other in ["world-of-warcraft", "", "dxmt "] {
        assert_eq!(former(other), None, "{other:?}");
    }
    let dxmt = former("DXMT").ok_or("dxmt")?;
    assert_eq!(
        dxmt.to_string(),
        "\"dxmt\" was the name of a built-in rule, and built-in rules can no longer be extended \
         or turned off by name"
    );
    assert_eq!(
        dxmt.instead_of_extending(),
        "Set `dxgi` in a rule for every process or for one program instead"
    );
    assert_eq!(
        dxmt.instead_of_turning_off(),
        "Set `dxgi` to `default` in a rule for every process to get upstream Wine's behaviour, \
         except where a built-in rule for one program sets it"
    );
    // A former rule for one program: a block that extended it gets an
    // `exe` with a fingerprint, and what turned it off is a rule for the
    // program that resets its keys.
    let nostale = former("nostale").ok_or("nostale")?;
    assert_eq!(
        nostale.instead_of_extending(),
        "Add an `exe` with a `company`, `product` or `original_filename` to make it a rule for \
         that program, or remove it"
    );
    assert_eq!(
        nostale.instead_of_turning_off(),
        "To undo what it set, give the program's `exe` a rule that sets those keys to `default`"
    );
    let gecko = former("no-mono-gecko").ok_or("no-mono-gecko")?;
    assert!(
        gecko
            .instead_of_extending()
            .starts_with("Set `dll_overrides`")
    );
    assert!(
        gecko
            .instead_of_turning_off()
            .contains("`mshtml=default` in a rule for every process")
    );
    assert!(
        gecko
            .instead_of_turning_off()
            .ends_with("Mono has no built-in override")
    );
    let fex = former("fex-x87-reduced-precision").ok_or("fex-x87-reduced-precision")?;
    assert!(
        fex.instead_of_extending()
            .starts_with("Set `FEX_X87REDUCEDPRECISION` in the `env`")
    );
    assert!(
        fex.instead_of_turning_off()
            .contains("`FEX_X87REDUCEDPRECISION=0`")
    );
    let laa = former("large-address-aware").ok_or("large-address-aware")?;
    assert!(
        laa.instead_of_turning_off()
            .contains("set `large_address_aware` to `true` for 4 GB")
    );
    // Each is a sentence a launcher prints after its own: it starts with a
    // capital and leaves the final period to the launcher.
    for name in names {
        let rule = former(name).ok_or(name)?;
        for sentence in [rule.instead_of_extending(), rule.instead_of_turning_off()] {
            assert!(
                sentence.starts_with(|c: char| c.is_ascii_uppercase()) && !sentence.ends_with('.'),
                "{name}: {sentence}"
            );
        }
    }
    Ok(())
}

#[test]
fn the_former_launcher_rule_leaves_nothing_to_undo() -> TestResult {
    // A block that extended the launcher's rule gets the same advice as one
    // that extended any former rule for one program. No built-in rule sets
    // anything for Launcher.exe, so there is nothing to undo.
    let launcher = former("rockstar-launcher").ok_or("rockstar-launcher")?;
    let nostale = former("nostale").ok_or("nostale")?;
    assert_eq!(
        launcher.instead_of_extending(),
        nostale.instead_of_extending()
    );
    assert_eq!(
        launcher.instead_of_turning_off(),
        "That rule no longer exists; remove this one"
    );
    assert!(rule(&Table::builtin(), "Launcher.exe").is_err());
    Ok(())
}

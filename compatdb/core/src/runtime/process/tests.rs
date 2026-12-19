use super::*;

/// What a test returns, so a missing value fails it through `?` rather
/// than a panic in the test body.
type TestResult = Result<(), Box<dyn std::error::Error>>;

fn u16s(s: &str) -> Vec<u16> {
    s.encode_utf16().collect()
}

fn env_block(entries: &[&str]) -> Vec<u16> {
    let mut out = Vec::new();
    for e in entries {
        out.extend(e.encode_utf16());
        out.push(0);
    }
    out.push(0);
    out
}

#[test]
fn the_steam_app_id_is_a_decimal_value_in_the_block() {
    assert_eq!(
        steam_app(&env_block(&["A=1", "SteamAppId=220", "B=2"])),
        Some(220)
    );
    assert_eq!(
        steam_app(&env_block(&["SteamAppId=4294967295"])),
        Some(u32::MAX)
    );
    // Windows names have no case.
    for name in ["STEAMAPPID", "steamappid", "SteamAPPID"] {
        let entry = format!("{name}=220");
        assert_eq!(steam_app(&env_block(&[&entry])), Some(220), "{name}");
    }
}

#[test]
fn a_value_that_is_no_app_id_reads_as_none() {
    assert_eq!(steam_app(&env_block(&[])), None);
    assert_eq!(steam_app(&[]), None);
    assert_eq!(steam_app(&env_block(&["PATH=C:\\windows"])), None);
    // Steam's own processes have the variable empty.
    for value in [
        "",
        "0",
        "000",
        "abc",
        "220a",
        " 220",
        "220 ",
        "+220",
        "-220",
        "2.5",
        "4294967296",
    ] {
        let entry = format!("{STEAM_APP_VAR}={value}");
        assert_eq!(steam_app(&env_block(&[&entry])), None, "{value:?}");
    }
    // Another variable that holds the name is not this one.
    let others = ["SteamGameId=220", "XSteamAppId=220", "SteamAppId2=220"];
    assert_eq!(steam_app(&env_block(&others)), None);
    // A drive entry is no variable.
    assert_eq!(steam_app(&env_block(&["=SteamAppId=220"])), None);
}

#[test]
fn only_the_process_the_app_pid_names_lingers_at_exit() {
    assert!(linger_at_exit(Some("4242"), 4242));
    assert!(linger_at_exit(Some("4294967295"), u32::MAX));
    // Every other process of the session inherits the variable.
    assert!(!linger_at_exit(Some("4242"), 4243));
    assert!(!linger_at_exit(None, 4242));
    // A value that is no decimal pid names no process.
    for value in ["", " 4242", "4242 ", "+4242", "-4242", "0x1092", "4242a"] {
        assert!(!linger_at_exit(Some(value), 4242), "{value:?}");
    }
    // Too large for a pid, which does not wrap around to 0.
    assert!(!linger_at_exit(Some("4294967296"), 0));
}

#[test]
fn append_cmdline_is_idempotent() -> TestResult {
    let base = u16s("cmd.exe");
    let appends = vec!["--in-process-gpu".to_string()];
    let once = append_cmdline(&base, &appends).ok_or("should append")?;
    assert_eq!(String::from_utf16_lossy(&once), "cmd.exe --in-process-gpu");
    assert!(append_cmdline(&once, &appends).is_none());
    Ok(())
}

#[test]
fn append_cmdline_keeps_the_existing_arguments() -> TestResult {
    // The launcher's `arguments` knob and any switches the parent passed
    // are in the command line already; appending must never drop them.
    let base = u16s("game.exe -console --width 1280");
    let out = append_cmdline(&base, &["--in-process-gpu".to_string()]).ok_or("appended")?;
    assert_eq!(
        String::from_utf16_lossy(&out),
        "game.exe -console --width 1280 --in-process-gpu"
    );
    Ok(())
}

#[test]
fn append_cmdline_applies_each_new_text_once() -> TestResult {
    let base = u16s("app.exe --foo");
    let appends = vec!["--foo".to_string(), "--bar".to_string()];
    let out = append_cmdline(&base, &appends).ok_or("should append --bar")?;
    assert_eq!(String::from_utf16_lossy(&out), "app.exe --foo --bar");
    // Each text says whether it went in, for the log.
    let (out, appended) = append_cmdline_each(&base, &appends);
    assert_eq!(appended, [false, true]);
    assert!(out.is_some());
    let (out, appended) = append_cmdline_each(&base, &["--foo".to_string()]);
    assert_eq!((out, appended), (None, vec![false]));
    Ok(())
}

#[test]
fn a_repeated_value_is_appended_every_time() -> TestResult {
    let appends = [
        "+com_skipBootSequence",
        "1",
        "+r_SSDO",
        "0",
        "+r_clusteredDeferredRendering",
        "0",
        "+r_imageAtlasMaxAniso",
        "1",
    ];
    let (out, appended) = append_cmdline_each(&u16s("game.exe"), &appends);
    assert_eq!(
        String::from_utf16_lossy(&out.ok_or("appended")?),
        format!("game.exe {}", appends.join(" "))
    );
    assert_eq!(appended, [true; 8]);
    Ok(())
}

#[test]
fn text_inside_a_longer_argument_is_not_held() -> TestResult {
    for (base, text) in [
        ("game.exe -windowed2", "-windowed"),
        ("app.exe --lang=en", "en"),
        ("\"C:\\Games\\Foo -windowed\\foo.exe\"", "-windowed"),
    ] {
        let out = append_cmdline(&u16s(base), &[text]).ok_or(base)?;
        assert_eq!(String::from_utf16_lossy(&out), format!("{base} {text}"));
    }
    Ok(())
}

#[test]
fn an_entry_of_several_arguments_is_held_only_in_that_order() {
    let entry = ["-availablevidmem 2048.0"];
    for base in [
        "GTAIV.exe -availablevidmem 2048.0",
        "GTAIV.exe -a -availablevidmem   2048.0 -b",
        "GTAIV.exe \"-availablevidmem\" 2048.0",
    ] {
        assert_eq!(append_cmdline(&u16s(base), &entry), None, "{base}");
    }
    for base in [
        "GTAIV.exe 2048.0 -availablevidmem",
        "GTAIV.exe -availablevidmem 1024 2048.0",
        "GTAIV.exe \"-availablevidmem 2048.0\"",
    ] {
        assert!(append_cmdline(&u16s(base), &entry).is_some(), "{base}");
    }
}

#[test]
fn a_chromium_child_keeps_the_switches_it_inherited() {
    let child = "\"C:\\Program Files (x86)\\Steam\\bin\\cef\\steamwebhelper.exe\" \
                 --type=gpu-process --in-process-gpu --lang=en-US";
    assert_eq!(append_cmdline(&u16s(child), &["--in-process-gpu"]), None);
}

/// [`append_cmdline_each`] on `base` with `appends`, the command line as a
/// string.
fn append_str(base: &str, appends: &[&str]) -> (Option<String>, Vec<bool>) {
    let (out, appended) = append_cmdline_each(&u16s(base), appends);
    (out.map(|c| String::from_utf16_lossy(&c)), appended)
}

/// The arguments of `cmdline` after the program name, without their
/// indexes.
fn args_of(cmdline: &[u16]) -> Vec<Vec<u16>> {
    args_after_program(cmdline)
        .into_iter()
        .map(|(_, arg)| arg)
        .collect()
}

const WEBVIEW2: &str = "msedgewebview2.exe --embedded-browser-webview=1";

#[test]
fn a_feature_list_switch_keeps_the_list_the_program_passed() {
    // A Tauri app passes its own list; a second switch as text would undo
    // it, since Chromium reads the last occurrence. The new name goes
    // first, since Chromium keeps the first entry for a feature.
    let base = format!("{WEBVIEW2} --disable-features=msWebOOUI,msPdfOOUI --no-first-run");
    assert_eq!(
        append_str(&base, &["--disable-features=ForceSW"]),
        (
            Some(format!(
                "{base} --disable-features=ForceSW,msWebOOUI,msPdfOOUI"
            )),
            vec![true]
        )
    );
    // Without a list on the command line the switch goes in as it is.
    assert_eq!(
        append_str(WEBVIEW2, &["--disable-features=ForceSW"]),
        (
            Some(format!("{WEBVIEW2} --disable-features=ForceSW")),
            vec![true]
        )
    );
    // --enable-features is merged the same way, and apart from it.
    let base = format!("{WEBVIEW2} --enable-features=A --disable-features=B");
    assert_eq!(
        append_str(&base, &["--enable-features=C"]),
        (Some(format!("{base} --enable-features=C,A")), vec![true])
    );
}

#[test]
fn a_feature_list_that_names_every_feature_holds_the_switch() {
    for base in [
        "app.exe --disable-features=A,ForceSW,B",
        "app.exe --disable-features=ForceSW",
        // A child that got the list from its parent, the name with a trial,
        // with blanks or empty entries.
        "app.exe --type=gpu-process \"--disable-features=A, ForceSW<Study\"",
        "app.exe --disable-features=,ForceSW<Study.Group,",
        // Switch names have no case on Windows, and take any of the
        // prefixes.
        "app.exe --Disable-Features=ForceSW",
        "app.exe -disable-features=ForceSW",
        "app.exe /disable-features=ForceSW",
    ] {
        assert_eq!(
            append_str(base, &["--disable-features=ForceSW"]),
            (None, vec![false]),
            "{base}"
        );
    }
    // Feature names have case.
    assert!(
        append_str(
            "app.exe --disable-features=forcesw",
            &["--disable-features=ForceSW"]
        )
        .0
        .is_some()
    );
}

#[test]
fn a_default_state_entry_does_not_name_the_feature() {
    // `*ForceSW` asks for ForceSW's default state; the rule's entry goes
    // ahead of it, so Chromium registers the rule's.
    let base = "app.exe --disable-features=*ForceSW,A";
    assert_eq!(
        append_str(base, &["--disable-features=ForceSW"]),
        (
            Some(format!("{base} --disable-features=ForceSW,*ForceSW,A")),
            vec![true]
        )
    );
}

#[test]
fn only_enable_features_takes_parameters() {
    // `--enable-features` splits parameters off at `:`.
    assert_eq!(
        append_str(
            "app.exe --enable-features=ForceSW:p/1",
            &["--enable-features=ForceSW"]
        ),
        (None, vec![false])
    );
    // `--disable-features` does not: `ForceSW:p/1` names no feature
    // ForceSW.
    let base = "app.exe --disable-features=ForceSW:p/1";
    assert_eq!(
        append_str(base, &["--disable-features=ForceSW"]),
        (
            Some(format!("{base} --disable-features=ForceSW,ForceSW:p/1")),
            vec![true]
        )
    );
}

#[test]
fn only_the_last_occurrence_of_a_feature_list_counts() {
    // Chromium reads the last one: the feature in an earlier list is not
    // disabled.
    let base = "app.exe --disable-features=ForceSW --disable-features=A";
    assert_eq!(
        append_str(base, &["--disable-features=ForceSW"]),
        (
            Some(format!("{base} --disable-features=ForceSW,A")),
            vec![true]
        )
    );
    let base = "app.exe --disable-features=A --disable-features=ForceSW";
    assert_eq!(
        append_str(base, &["--disable-features=ForceSW"]),
        (None, vec![false])
    );
}

#[test]
fn texts_go_in_before_the_end_of_the_switches() {
    // Switches end at `--`: what follows is an argument, and the merged
    // switch goes in before it.
    assert_eq!(
        append_str(
            "app.exe --disable-features=A -- --disable-features=ForceSW",
            &["--disable-features=ForceSW"]
        ),
        (
            Some(
                "app.exe --disable-features=A --disable-features=ForceSW,A -- \
                 --disable-features=ForceSW"
                    .into()
            ),
            vec![true]
        )
    );
    // Other texts too, in order, and only the first `--` counts.
    assert_eq!(
        append_str("app.exe -a   -- f.txt -- g", &["--x", "--y 1"]),
        (
            Some("app.exe -a --x --y 1 -- f.txt -- g".into()),
            vec![true, true]
        )
    );
    assert_eq!(
        append_str("\"C:\\a b\\app.exe\" --", &["--x"]),
        (Some("\"C:\\a b\\app.exe\" --x --".into()), vec![true])
    );
    // A `--` inside a quoted argument or as part of one is no end.
    assert_eq!(
        append_str("app.exe \"-- x\" a--", &["--x"]),
        (Some("app.exe \"-- x\" a-- --x".into()), vec![true])
    );
}

#[test]
fn feature_list_texts_add_to_each_other() {
    // Two rules that each disable a feature: the second adds to the list
    // the first appended, and a name both give is added once.
    let base = "app.exe --disable-features=A";
    assert_eq!(
        append_str(
            base,
            &[
                "--disable-features=B",
                "--disable-features=C,B",
                "--disable-features=A"
            ]
        ),
        (
            Some(format!(
                "{base} --disable-features=B,A --disable-features=C,B,A"
            )),
            vec![true, true, false]
        )
    );
}

#[test]
fn a_crashpad_handler_gets_no_text() {
    let handler = "\"C:\\Program Files (x86)\\Microsoft\\EdgeWebView\\Application\\\
                   159.0.4402.72\\msedgewebview2.exe\" --type=crashpad-handler \
                   --user-data-dir=C:\\x /prefetch:4 \
                   --monitor-self-annotation=ptype=crashpad-handler";
    assert!(is_crashpad_handler(&u16s(handler)));
    assert_eq!(
        append_str(
            handler,
            &["--no-sandbox", "--disable-features=ForceSW", "plain"]
        ),
        (None, vec![false; 3])
    );
    // Any prefix and case of the switch name.
    for line in [
        "app.exe /type=crashpad-handler",
        "app.exe --TYPE=crashpad-handler",
    ] {
        assert!(is_crashpad_handler(&u16s(line)), "{line}");
    }
    // Other children, the last `--type` deciding, switches after `--`, and
    // the value in another switch are no handler.
    for line in [
        "app.exe --type=gpu-process",
        "app.exe --type=crashpad-handler --type=renderer",
        "app.exe -- --type=crashpad-handler",
        "app.exe --monitor-self-annotation=ptype=crashpad-handler",
        "app.exe --type=Crashpad-Handler",
        "app.exe",
    ] {
        assert!(!is_crashpad_handler(&u16s(line)), "{line}");
        assert_eq!(append_str(line, &["--x"]).1, [true], "{line}");
    }
}

#[test]
fn a_feature_list_switch_without_a_name_or_among_other_arguments_is_text() {
    // No name to add: nothing goes in.
    for text in [
        "--disable-features=",
        "--disable-features",
        "--disable-features=,",
    ] {
        assert_eq!(
            append_str("app.exe --disable-features=A", &[text]),
            (None, vec![false]),
            "{text}"
        );
    }
    // An entry of several arguments is text, held only as a whole.
    let base = "app.exe --disable-features=A";
    assert_eq!(
        append_str(base, &["--disable-features=B --x"]),
        (Some(format!("{base} --disable-features=B --x")), vec![true])
    );
    // Another switch whose name starts the same is text too.
    assert_eq!(
        append_str(base, &["--disable-features-x=B"]),
        (Some(format!("{base} --disable-features-x=B")), vec![true])
    );
}

#[test]
fn a_merged_list_is_quoted_back_into_one_argument() -> TestResult {
    // The program's list had a blank inside an entry; the appended switch
    // must split back into one argument with the same list.
    let base = "app.exe \"--disable-features=A B,C\"";
    let (out, appended) = append_str(base, &["--disable-features=D"]);
    let out = out.ok_or("appended")?;
    assert_eq!(appended, [true]);
    assert_eq!(out, format!("{base} \"--disable-features=D,A B,C\""));
    let args = args_of(&u16s(&out));
    assert_eq!(args.last(), Some(&u16s("--disable-features=D,A B,C")));
    for arg in [r#"a"b"#, r"a\b", r#"a\"b"#, r"a b\", "", "plain"] {
        let line: Vec<u16> = u16s("x.exe ")
            .into_iter()
            .chain(quote_arg(&u16s(arg)))
            .collect();
        assert_eq!(args_of(&line), [u16s(arg)], "{arg:?}");
    }
    Ok(())
}

#[test]
fn the_command_line_splits_as_the_c_runtime_splits_it() {
    let split = |line: &str| -> Vec<String> {
        args_of(&u16s(line))
            .iter()
            .map(|arg| String::from_utf16_lossy(arg))
            .collect()
    };
    // The program name takes no escapes: its trailing backslash does not
    // quote the closing quote.
    assert_eq!(split("\"C:\\Games\\\" -a\t \"b c\""), ["-a", "b c"]);
    assert_eq!(split("game.exe"), [] as [&str; 0]);
    assert_eq!(split("game.exe   "), [] as [&str; 0]);
    assert_eq!(split("game.exe \"\""), [""]);
    assert_eq!(split(r#"game.exe "a \"b\" c""#), [r#"a "b" c"#]);
    assert_eq!(split(r#"game.exe a\\\\"b c" d\e"#), [r"a\\b c", r"d\e"]);
    assert_eq!(split(r#"game.exe a\\\"b"#), [r#"a\"b"#]);
    assert_eq!(split(r#"game.exe "a""b" c"#), [r#"a"b"#, "c"]);
}

#[test]
fn merge_env_replaces_appends_and_removes() -> TestResult {
    let block = env_block(&["PATH=C:\\windows", "FOO=old", "=C:=C:\\cur"]);
    let out = merge_env(
        &block,
        &[
            EnvEntry::literal("foo", "new"),   // case-insensitive replace
            EnvEntry::literal("BAR", "added"), // append
            EnvEntry::literal("PATH", ""),     // remove
        ],
    )
    .ok_or("changed")?;
    let segs = split_env(&out);
    let text: Vec<String> = segs.iter().map(|s| String::from_utf16_lossy(s)).collect();
    assert_eq!(text, vec!["foo=new", "=C:=C:\\cur", "BAR=added"]);
    // Terminated with a double NUL.
    assert_eq!(out.last(), Some(&0));
    Ok(())
}

/// The value of `FEX_X87REDUCEDPRECISION` in the block of a child whose
/// block is `block` and whose unix environment gives `unix` for it, after
/// the built-in rules and `rules` are applied, as `compatdb.so` applies them.
fn x87_in_child_block(block: &[&str], unix: Option<&str>, rules: &str) -> Option<String> {
    let name = "FEX_X87REDUCEDPRECISION";
    let block = env_block(block);
    let unix = |variable: &str| unix.filter(|_| variable == name).map(str::to_owned);
    let (table, _) = crate::Table::parse_lenient(rules);
    let resolution = table.preview("child.exe", &crate::VersionInfo::default());
    let has = |variable: &str| env_value(&block, variable).or_else(|| unix(variable));
    let steps = resolution.env_steps(|variable| has(variable).is_some());
    let entries = env_to_apply(&steps, &block, unix);
    let merged = merge_env(&block, &entries).unwrap_or(block);
    env_value(&merged, name)
}

#[test]
fn a_default_left_alone_for_a_unix_value_puts_that_value_into_the_block() {
    // A child that a program started with a block of its own, without the
    // variable, has the program's unix environment: the value compatdb.so
    // set there, or one exported where Wine started.
    let block = ["OTHER=x"];
    for unix in ["1", "0"] {
        assert_eq!(
            x87_in_child_block(&block, Some(unix), "").as_deref(),
            Some(unix)
        );
    }
    // A value in the block stays as it is.
    assert_eq!(
        x87_in_child_block(&["FEX_X87REDUCEDPRECISION=0"], Some("1"), "").as_deref(),
        Some("0")
    );
    // Nowhere, the default applies.
    assert_eq!(x87_in_child_block(&block, None, "").as_deref(), Some("1"));
    // An empty unix value stays out of the block.
    assert_eq!(x87_in_child_block(&block, Some(""), ""), None);
    // A later entry for the variable still wins.
    let game = "exe=child.exe;env=FEX_X87REDUCEDPRECISION=";
    assert_eq!(x87_in_child_block(&block, Some("1"), game), None);
    let game = "exe=child.exe;env=FEX_X87REDUCEDPRECISION=2";
    assert_eq!(
        x87_in_child_block(&block, Some("1"), game).as_deref(),
        Some("2")
    );
}

#[test]
fn merge_env_reports_no_change() {
    let block = env_block(&["FOO=bar"]);
    assert!(merge_env(&block, &[EnvEntry::literal("FOO", "bar")]).is_none());
    assert!(merge_env(&block, &[EnvEntry::literal("MISSING", "")]).is_none());
}

#[test]
fn basename_handles_both_separators_and_none() {
    assert_eq!(basename_of(&u16s("C:\\a\\b\\Foo.exe")), "Foo.exe");
    assert_eq!(basename_of(&u16s("/a/b/Bar.exe")), "Bar.exe");
    assert_eq!(basename_of(&u16s("Baz.exe")), "Baz.exe");
}

#[test]
fn a_64_bit_process_loads_aarch64_builtins() {
    assert_eq!(Arch::X86_64.pe_dir(), "aarch64-windows");
    assert_eq!(Arch::Aarch64.pe_dir(), "aarch64-windows");
    assert_eq!(Arch::I386.pe_dir(), "i386-windows");
}

#[test]
fn the_process_arch_comes_from_wow64_and_the_main_image() {
    const AMD64: u16 = 0x8664;
    for machine in [None, Some(AMD64), Some(IMAGE_FILE_MACHINE_ARM64)] {
        assert_eq!(Arch::of_process(true, machine), Arch::I386);
    }
    assert_eq!(
        Arch::of_process(false, Some(IMAGE_FILE_MACHINE_ARM64)),
        Arch::Aarch64
    );
    // An x64 program under emulation, an ARM64EC one and an unreadable
    // header all stay x86_64.
    for machine in [None, Some(AMD64), Some(0)] {
        assert_eq!(Arch::of_process(false, machine), Arch::X86_64);
    }
}

#[test]
fn arch_reads_its_words_in_any_case_and_prints_them_in_lowercase() {
    for (text, arch) in [
        ("aarch64", Arch::Aarch64),
        ("AArch64", Arch::Aarch64),
        ("x86_64", Arch::X86_64),
        ("X86_64", Arch::X86_64),
        ("i386", Arch::I386),
        ("I386", Arch::I386),
    ] {
        assert_eq!(text.parse(), Ok(arch), "{text}");
        assert_eq!(arch.to_string(), text.to_ascii_lowercase(), "{text}");
        assert_eq!(arch.as_str(), arch.to_string(), "{text}");
    }
    // Other names of the same architectures, and `default`, are no value.
    for bad in ["arm64", "arm64ec", "amd64", "x64", "x86", "default", ""] {
        assert_eq!(
            bad.parse::<Arch>(),
            Err(FieldError::BadValue {
                key: Key::Arch,
                value: bad.into(),
                expected: &["aarch64", "x86_64", "i386"],
            }),
            "{bad}"
        );
    }
    assert_eq!(
        "arm64".parse::<Arch>().map_err(|error| error.to_string()),
        Err("unknown arch value \"arm64\"".to_string())
    );
}

#[test]
fn every_arch_a_process_can_have_has_a_word() {
    for arch in [
        Arch::of_process(true, None),
        Arch::of_process(false, Some(IMAGE_FILE_MACHINE_ARM64)),
        Arch::of_process(false, None),
    ] {
        assert!(Arch::ALL.contains(&arch), "{arch}");
        assert_eq!(arch.as_str().parse(), Ok(arch));
    }
    assert_eq!(Arch::ALL.len(), 3);
}

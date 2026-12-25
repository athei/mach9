use std::{collections::BTreeMap, path::PathBuf};

use super::*;

fn caller(names: &[&str]) -> Vec<(OsString, OsString)> {
    names
        .iter()
        .map(|name| (OsString::from(name), OsString::from("caller")))
        .collect()
}

fn value<'e>(env: &'e [(OsString, OsString)], name: &str) -> Option<&'e OsStr> {
    let mut values = env.iter().filter(|(n, _)| n == name).map(|(_, v)| v);
    let found = values.next().map(OsString::as_os_str);
    assert!(values.next().is_none(), "{name} is set twice");
    found
}

#[test]
fn the_caller_s_wine_and_graphics_variables_are_removed() {
    let removed = [
        "WINEPREFIX",
        "WINEDEBUG",
        "WINEDLLOVERRIDES",
        "WINEMSYNC",
        "WINE_COMPATDB",
        "WINE_D3D_CONFIG",
        "WINETEST_DEBUG",
        "WINETEST_REPORT_FLAKY",
        "WINETEST_PLATFORM",
        "WINETEST_COLOR",
        "FEX_HARDWARE_TSO",
        "VK_ICD_FILENAMES",
        "VKD3D_CONFIG",
        "MESA_DEBUG",
        "MTL_HUD_ENABLED",
        "MTLD3D_CONFIG",
        "METAL_DEVICE_WRAPPER_TYPE",
        "DXMT_LOG_LEVEL",
        "DXMT_SHADER_CACHE_PATH",
        "MULLION_SHADER_CACHE",
        "MULLION_SHADER_CACHE_PATH",
        "MULLION_METAL_CACHE_LIMIT",
        "GST_DEBUG",
        "ZINK_DEBUG",
        "WT_ONLY",
        "WT_SKIP",
        "WT_LIST",
        "GALLIUM_DRIVER",
        "LIBGL_ALWAYS_SOFTWARE",
        "EGL_PLATFORM",
        "MVK_CONFIG_LOG_LEVEL",
        "NIR_DEBUG",
        "DYLD_FALLBACK_LIBRARY_PATH",
        "DYLD_INSERT_LIBRARIES",
        "kk_expose_device_local_only_memory_type",
        "vs_position_always_invariant",
        "force_vk_vendor",
        "vk_wsi_force_bgra8_unorm_first",
        "vk_x11_strict_image_count",
        "adaptive_sync",
    ];
    let kept = [
        "PATH",
        "HOME",
        "TMPDIR",
        "LANG",
        "VULKAN_SDK",
        "XWINE",
        "KK_X",
    ];
    let names: Vec<&str> = removed.iter().chain(&kept).copied().collect();
    let env = wine_env(
        caller(&names),
        &PathBuf::from("/s/prefix"),
        &PathBuf::from("/s/work"),
        None,
    );
    for name in removed {
        assert_ne!(value(&env, name), Some(OsStr::new("caller")), "{name}");
    }
    for name in [
        "WINEDLLOVERRIDES",
        "WINETEST_DEBUG",
        "WINETEST_REPORT_FLAKY",
        "WINETEST_PLATFORM",
    ] {
        assert_eq!(value(&env, name), None, "{name}");
    }
    for name in kept {
        assert_eq!(value(&env, name), Some(OsStr::new("caller")), "{name}");
    }
}

#[test]
fn the_runner_s_settings_are_set_once() {
    let env = wine_env(
        caller(&["WINEPREFIX", "PATH"]),
        &PathBuf::from("/s/prefix"),
        &PathBuf::from("/s/work"),
        None,
    );
    for (name, expected) in [
        ("WINEPREFIX", "/s/prefix"),
        ("WINEDEBUG", "fixme-all,+seh,+loaddll"),
        ("WINETEST_NO_MT_D3D", "1"),
        ("WINETEST_TIME", "1"),
        ("VKD3D_SHADER_CACHE_PATH", "/s/work"),
        ("DXMT_SHADER_CACHE_PATH", "/s/work"),
        ("MULLION_SHADER_CACHE_PATH", "/s/work"),
        ("MULLION_METAL_CACHE_LIMIT", "0"),
        ("MESA_SHADER_CACHE_DIR", "/s/work/mesa-shader-cache"),
    ] {
        assert_eq!(value(&env, name), Some(OsStr::new(expected)), "{name}");
    }
    assert_eq!(value(&env, "WT_ONLY"), None);
    // compatdb's built-in rules decide the DLL overrides, as they do for a
    // game.
    assert_eq!(value(&env, "WINEDLLOVERRIDES"), None);
    assert_eq!(env.len(), 10);
}

#[test]
fn without_channels_the_environment_is_the_default_one() {
    let env = wine_env(
        caller(&["WINEDEBUG", "PATH", "HOME"]),
        &PathBuf::from("/s/prefix"),
        &PathBuf::from("/s/work"),
        None,
    );
    let expected: Vec<(OsString, OsString)> = [
        ("PATH", "caller"),
        ("HOME", "caller"),
        ("WINEPREFIX", "/s/prefix"),
        ("WINEDEBUG", DEFAULT_WINEDEBUG),
        ("WINETEST_NO_MT_D3D", "1"),
        ("WINETEST_TIME", "1"),
        ("VKD3D_SHADER_CACHE_PATH", "/s/work"),
        ("DXMT_SHADER_CACHE_PATH", "/s/work"),
        ("MULLION_SHADER_CACHE_PATH", "/s/work"),
        ("MULLION_METAL_CACHE_LIMIT", "0"),
        ("MESA_SHADER_CACHE_DIR", "/s/work/mesa-shader-cache"),
    ]
    .iter()
    .map(|(name, value)| (OsString::from(name), OsString::from(value)))
    .collect();
    assert_eq!(env, expected);
}

/// Wine's `err` class stays on for every channel, and the `seh` channel
/// traces each exception, so a test that fails once has its `err:` lines
/// and the `trace:seh:dispatch_exception` line of a fault.
#[test]
fn the_default_keeps_the_err_class_and_traces_exceptions() {
    let options: Vec<&str> = DEFAULT_WINEDEBUG.split(',').collect();
    assert!(options.contains(&"+seh"), "{DEFAULT_WINEDEBUG}");
    for off in ["-all", "err-all"] {
        assert!(!options.contains(&off), "{DEFAULT_WINEDEBUG} has {off}");
    }
    assert_eq!(check_winedebug(DEFAULT_WINEDEBUG), Ok(()));
}

#[test]
fn channels_follow_the_default_in_winedebug() {
    let caller_env = caller(&["WINEDEBUG", "PATH"]);
    let prefix = PathBuf::from("/s/prefix");
    let work = PathBuf::from("/s/work");
    let untraced = wine_env(caller_env.clone(), &prefix, &work, None);
    let traced = wine_env(caller_env, &prefix, &work, Some("+win,+event"));
    assert_eq!(
        value(&traced, "WINEDEBUG"),
        Some(OsStr::new("fixme-all,+seh,+loaddll,+win,+event"))
    );
    let rest = |env: &[(OsString, OsString)]| -> Vec<(OsString, OsString)> {
        env.iter()
            .filter(|(name, _)| name != "WINEDEBUG")
            .cloned()
            .collect()
    };
    assert_eq!(rest(&traced), rest(&untraced));
    assert_eq!(traced.len(), untraced.len());
}

#[test]
fn channels_are_one_word() {
    for channels in [
        "+win",
        "+win,+event,+macdrv",
        "warn+all,-heap",
        "+timestamp,+pid,+win",
    ] {
        assert_eq!(check_winedebug(channels), Ok(()), "{channels}");
    }
    assert_eq!(
        check_winedebug(""),
        Err(String::from("--winedebug names no channel"))
    );
    for channels in ["+win +event", "+win\n+event", "+win\t", "+win\u{7}"] {
        let error = check_winedebug(channels).unwrap_err();
        assert!(
            error.ends_with("has white space or a control character"),
            "{error}"
        );
    }
}

#[test]
fn deqp_processes_get_only_the_named_driver() {
    let env = deqp_env(
        caller(&[
            "VK_ICD_FILENAMES",
            "VK_ADD_DRIVER_FILES",
            "VK_DRIVER_FILES",
            "VK_INSTANCE_LAYERS",
            "MESA_KK_DEBUG",
            "kk_expose_device_local_only_memory_type",
            "DYLD_LIBRARY_PATH",
            "PATH",
        ]),
        &PathBuf::from("/m/share/vulkan/icd.d"),
        &PathBuf::from("/s/work"),
        &Setting::default(),
    );
    for (name, expected) in [
        ("VK_DRIVER_FILES", "/m/share/vulkan/icd.d"),
        ("VK_LOADER_LAYERS_DISABLE", "~all~"),
        ("MESA_SHADER_CACHE_DIR", "/s/work/mesa-shader-cache"),
        ("PATH", "caller"),
    ] {
        assert_eq!(value(&env, name), Some(OsStr::new(expected)), "{name}");
    }
    for name in [
        "VK_ICD_FILENAMES",
        "VK_ADD_DRIVER_FILES",
        "VK_INSTANCE_LAYERS",
        "MESA_KK_DEBUG",
        "kk_expose_device_local_only_memory_type",
        "DYLD_LIBRARY_PATH",
    ] {
        assert_eq!(value(&env, name), None, "{name}");
    }
    assert_eq!(env.len(), 4);
}

#[test]
fn a_group_s_kk_debug_replaces_the_caller_s() {
    let env = deqp_env(
        caller(&["MESA_KK_DEBUG", "MESA_KK_EXPERIMENTAL", "PATH"]),
        &PathBuf::from("/m/share/vulkan/icd.d"),
        &PathBuf::from("/s/work"),
        &Setting {
            kk_debug: Some(String::from("force_icb,msl")),
            driconf: BTreeMap::new(),
        },
    );
    assert_eq!(
        value(&env, "MESA_KK_DEBUG"),
        Some(OsStr::new("force_icb,msl"))
    );
    assert_eq!(value(&env, "MESA_KK_EXPERIMENTAL"), None);
    assert_eq!(value(&env, "PATH"), Some(OsStr::new("caller")));
    assert_eq!(env.len(), 5);
}

#[test]
fn a_group_s_driconf_options_replace_the_caller_s() {
    let env = deqp_env(
        caller(&["kk_a", "kk_b", "force_x", "PATH"]),
        &PathBuf::from("/m/share/vulkan/icd.d"),
        &PathBuf::from("/s/work"),
        &Setting {
            kk_debug: None,
            driconf: BTreeMap::from([
                (String::from("kk_a"), String::from("true")),
                (String::from("force_x"), String::from("1")),
            ]),
        },
    );
    assert_eq!(value(&env, "kk_a"), Some(OsStr::new("true")));
    assert_eq!(value(&env, "force_x"), Some(OsStr::new("1")));
    assert_eq!(value(&env, "kk_b"), None);
    assert_eq!(value(&env, "MESA_KK_DEBUG"), None);
    assert_eq!(value(&env, "PATH"), Some(OsStr::new("caller")));
    assert_eq!(env.len(), 6);
}

#[test]
fn the_dxgi_rule_gives_every_process_the_tree() {
    let (name, value) = dxgi_rule(Dxgi::DxmtMullion);
    assert_eq!(name, "WINE_COMPATDB");
    assert_eq!(value, "exe=*;dxgi=dxmt-mullion");
    let table: Table = value.to_str().unwrap().parse().unwrap();
    let got = table.preview("d3d11_test.exe", &compatdb_core::VersionInfo::default());
    assert_eq!(got.dxgi(), Some(Dxgi::DxmtMullion));
}

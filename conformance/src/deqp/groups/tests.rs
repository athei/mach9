use super::*;

#[test]
fn glob_matches_runs_of_any_characters() {
    assert!(glob("dEQP-VK.draw.*", "dEQP-VK.draw.renderpass.simple"));
    assert!(glob("dEQP-VK.draw.*", "dEQP-VK.draw."));
    assert!(!glob("dEQP-VK.draw.*", "dEQP-VK.drawx"));
    assert!(glob(
        "dEQP-VK.query_pool.*occlusion*",
        "dEQP-VK.query_pool.occlusion_query.x"
    ));
    assert!(glob(
        "dEQP-VK.query_pool.*occlusion*",
        "dEQP-VK.query_pool.a.b_occlusion"
    ));
    assert!(!glob(
        "dEQP-VK.query_pool.*occlusion*",
        "dEQP-VK.query_pool.statistics"
    ));
    assert!(glob("dEQP-VK.a.b", "dEQP-VK.a.b"));
    assert!(!glob("dEQP-VK.a.b", "dEQP-VK.a.bc"));
    assert!(glob("*ab*b", "xabyb"));
    assert!(!glob("*ab*b", "xab"));
    assert!(glob("*", ""));
    assert!(glob("a*a", "aa"));
    assert!(!glob("a*a", "a"));
}

#[test]
fn the_committed_groups_parse_and_name_their_issues() {
    let groups = Groups::builtin().unwrap();
    let names: Vec<&str> = groups.groups.iter().map(|g| g.name.as_str()).collect();
    assert_eq!(
        names,
        [
            "draw",
            "draw-icb",
            "robust-buffer-access",
            "robust-buffer-access-forced",
            "synchronization",
            "synchronization2",
            "memory-model",
            "image-atomic64",
            "query",
            "aliasing",
            "occlusion",
            "timestamp",
            "sample-shading",
            "msaa-resolve",
            "sync-render-passes",
            "msl-text",
            "unroll",
            "compile-required",
            "scratch",
            "sparse-read",
            "memory",
            "memory-device-local-only",
            "image-copy",
            "fill-update-buffer",
            "sparse-block-shape",
            "reconvergence",
            "mip-selection",
            "sampler-minmax",
            "subgroup-scans",
            "unused-attachments",
            "depth-bias",
            "image",
            "image-robustness",
            "multi-renderpass",
            "postponed-commands"
        ]
    );
    for group in &groups.groups {
        assert!(!group.issues.is_empty(), "{}", group.name);
    }
}

#[test]
fn select_takes_the_matching_cases_in_order_and_every_nth() {
    let groups = Groups::parse(
        "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.a.*\", \"dEQP-VK.c.x\"]\nfraction = 2\n",
    )
    .unwrap();
    let mustpass = [
        "dEQP-VK.a.1",
        "dEQP-VK.b.1",
        "dEQP-VK.a.2",
        "dEQP-VK.c.x",
        "dEQP-VK.a.3",
    ];
    assert_eq!(
        groups.groups[0].select(&mustpass),
        ["dEQP-VK.a.1", "dEQP-VK.c.x"]
    );
}

#[test]
fn exclude_leaves_out_matching_cases() {
    let groups = Groups::parse(
        "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.a.*\"]\nexclude = [\"dEQP-VK.a.*.rgen\"]\n",
    )
    .unwrap();
    let mustpass = [
        "dEQP-VK.a.x.comp",
        "dEQP-VK.a.x.rgen",
        "dEQP-VK.a.y.rgen_compute",
    ];
    assert_eq!(
        groups.groups[0].select(&mustpass),
        ["dEQP-VK.a.x.comp", "dEQP-VK.a.y.rgen_compute"]
    );
    let e =
        Groups::parse("[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.a.*\"]\nexclude = [\"rgen\"]\n")
            .err()
            .unwrap();
    assert!(e.contains("each of `exclude` is a pattern"), "{e}");
}

#[test]
fn memory_model_runs_the_u64_atomic_rmw_fragment_cases() {
    let groups = Groups::builtin().unwrap();
    let group = groups.select(&[String::from("memory-model")]).unwrap()[0];
    for case in [
        "dEQP-VK.memory_model.write_after_read.ext.u64.coherent.atomic_atomic.atomicrmw.\
         subgroup.payload_local.buffer.guard_local.buffer.frag",
        "dEQP-VK.memory_model.message_passing.ext.u64.noncoherent.atomic_atomic.atomicrmw.\
         queuefamily.payload_local.physbuffer.guard_local.image.frag",
    ] {
        assert!(group.matches(case), "{case}");
    }
}

#[test]
fn bad_groups_are_refused() {
    for (text, error) in [
        ("[[group]]\nname = \"g\"\n", "missing `cases`"),
        ("[[group]]\nname = \"g\"\ncases = []\n", "`cases` is empty"),
        (
            "[[group]]\nname = \"g\"\ncases = [\"draw.*\"]\n",
            "starts with `dEQP-VK.`",
        ),
        (
            "[[group]]\nname = \"g h\"\ncases = [\"dEQP-VK.*\"]\n",
            "a `name` of letters",
        ),
        (
            "[[group]]\nname = \"triage\"\ncases = [\"dEQP-VK.*\"]\n",
            "taken by a file of the expected results",
        ),
        (
            "[[group]]\nname = \"validation\"\ncases = [\"dEQP-VK.*\"]\n",
            "taken by a file of the expected results",
        ),
        (
            "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.*\"]\nfraction = 0\n",
            "`fraction` must be a positive integer",
        ),
        (
            "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.*\"]\nissues = [0]\n",
            "issue numbers",
        ),
        (
            "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.*\"]\nlist = 1\n",
            "unknown key `list`",
        ),
        ("groups = 1\n", "unknown key `groups`"),
        (
            "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.*\"]\n[[group]]\nname = \"g\"\ncases = \
             [\"dEQP-VK.*\"]\n",
            "group g twice",
        ),
    ] {
        let e = Groups::parse(text).err().unwrap();
        assert!(e.contains(error), "{text:?}: {e}");
    }
}

#[test]
fn kk_debug_is_a_list_of_debug_names() {
    let parse = |value: &str| {
        Groups::parse(&format!(
            "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.*\"]\nkk_debug = {value}\n"
        ))
    };
    assert_eq!(
        parse("\"force_icb\"").unwrap().groups[0]
            .setting
            .kk_debug
            .as_deref(),
        Some("force_icb")
    );
    assert_eq!(
        parse("\"force_icb,msl\"").unwrap().groups[0]
            .setting
            .kk_debug
            .as_deref(),
        Some("force_icb,msl")
    );
    for bad in [
        "\"\"",
        "\"force_icb,\"",
        "\",msl\"",
        "\"force icb\"",
        "\"FORCE_ICB\"",
        "\"msl;x=1\"",
        "1",
        "[\"msl\"]",
    ] {
        let e = parse(bad).err().unwrap();
        assert!(
            e.contains("`kk_debug` is a comma-separated list"),
            "{bad}: {e}"
        );
    }
    let groups = Groups::parse("[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.*\"]\n").unwrap();
    assert_eq!(groups.groups[0].setting, Setting::default());
    assert!(groups.groups[0].setting.is_default());
}

#[test]
fn driconf_maps_option_names_to_values() {
    let parse = |value: &str| {
        Groups::parse(&format!(
            "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.*\"]\ndriconf = {value}\n"
        ))
    };
    let groups = parse("{ kk_b = true, kk_a = \"0x8086\", kk_c = -1, kk_d = \"1.5\" }").unwrap();
    let setting = &groups.groups[0].setting;
    assert_eq!(setting.kk_debug, None);
    assert!(!setting.is_default());
    assert_eq!(
        setting.driconf.iter().collect::<Vec<_>>(),
        [
            (&String::from("kk_a"), &String::from("0x8086")),
            (&String::from("kk_b"), &String::from("true")),
            (&String::from("kk_c"), &String::from("-1")),
            (&String::from("kk_d"), &String::from("1.5")),
        ]
    );
    // A table of its own works as the inline one does.
    let groups = Groups::parse(
        "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.*\"]\n[group.driconf]\nkk_a = false\n",
    )
    .unwrap();
    assert_eq!(
        groups.groups[0]
            .setting
            .driconf
            .get("kk_a")
            .map(String::as_str),
        Some("false")
    );
    for (bad, error) in [
        ("{ Kk_a = true }", "is not a name of lowercase letters"),
        ("{ 1kk = true }", "is not a name of lowercase letters"),
        ("{ \"kk a\" = true }", "is not a name of lowercase letters"),
        (
            "{ \"MESA_KK_DEBUG\" = \"msl\" }",
            "is not a name of lowercase letters",
        ),
        ("{ kk_a = \"\" }", "takes a string of letters"),
        ("{ kk_a = \"a b\" }", "takes a string of letters"),
        ("{ kk_a = \"a+b\" }", "takes a string of letters"),
        ("{ kk_a = \"a=b\" }", "takes a string of letters"),
        ("{ kk_a = 1.5 }", "takes a string of letters"),
        ("{ kk_a = [1] }", "takes a string of letters"),
        ("{}", "`driconf` is empty"),
        ("\"kk_a=true\"", "`driconf` must be a table"),
    ] {
        let e = parse(bad).err().unwrap();
        assert!(e.contains(error), "{bad}: {e}");
    }
}

#[test]
fn a_setting_names_its_variables_and_its_directory() {
    assert_eq!(Setting::default().env(), []);
    assert_eq!(Setting::default().describe(), "");
    assert_eq!(Setting::default().dir_name(), None);
    let icb = Setting {
        kk_debug: Some(String::from("force_icb,msl")),
        driconf: BTreeMap::new(),
    };
    assert_eq!(icb.describe(), "MESA_KK_DEBUG=force_icb,msl");
    assert_eq!(icb.dir_name().as_deref(), Some("kk_debug-force_icb+msl"));
    let both = Setting {
        kk_debug: Some(String::from("force_icb")),
        driconf: BTreeMap::from([
            (String::from("kk_b"), String::from("1")),
            (String::from("kk_a"), String::from("true")),
        ]),
    };
    assert_eq!(
        both.env(),
        [
            (String::from("MESA_KK_DEBUG"), String::from("force_icb")),
            (String::from("kk_a"), String::from("true")),
            (String::from("kk_b"), String::from("1")),
        ]
    );
    assert_eq!(
        both.describe(),
        "MESA_KK_DEBUG=force_icb, kk_a=true, kk_b=1"
    );
    assert_eq!(
        both.dir_name().as_deref(),
        Some("kk_debug-force_icb+kk_a=true+kk_b=1")
    );
}

#[test]
fn draw_icb_runs_the_cases_of_draw_with_force_icb() {
    let groups = Groups::builtin().unwrap();
    let draw = groups.select(&[String::from("draw")]).unwrap()[0];
    let icb = groups.select(&[String::from("draw-icb")]).unwrap()[0];
    assert_eq!(icb.cases, draw.cases);
    assert_eq!(icb.exclude, draw.exclude);
    assert_eq!(icb.fraction, draw.fraction);
    assert!(draw.setting.is_default());
    assert_eq!(icb.setting.kk_debug.as_deref(), Some("force_icb"));
    assert!(icb.setting.driconf.is_empty());
}

#[test]
fn sync_render_passes_runs_msaa_resolve_and_aliasing_with_the_option() {
    let groups = Groups::builtin().unwrap();
    let select = |name: &str| groups.select(&[String::from(name)]).unwrap()[0];
    let resolve = select("msaa-resolve");
    let aliasing = select("aliasing");
    let sync = select("sync-render-passes");
    assert_eq!(sync.cases, [&resolve.cases[..], &aliasing.cases].concat());
    assert_eq!(sync.exclude, [] as [String; 0]);
    assert_eq!(sync.fraction, resolve.fraction);
    assert_eq!(sync.setting.kk_debug, None);
    assert_eq!(
        sync.setting.driconf.iter().collect::<Vec<_>>(),
        [(
            &String::from("kk_sync_render_passes"),
            &String::from("true")
        )]
    );
}

#[test]
fn memory_device_local_only_runs_the_cases_of_memory_with_the_option() {
    let groups = Groups::builtin().unwrap();
    let memory = groups.select(&[String::from("memory")]).unwrap()[0];
    let dlo = groups
        .select(&[String::from("memory-device-local-only")])
        .unwrap()[0];
    assert_eq!(dlo.cases, memory.cases);
    assert_eq!(dlo.exclude, memory.exclude);
    assert_eq!(dlo.fraction, memory.fraction);
    assert!(memory.setting.is_default());
    assert_eq!(dlo.setting.kk_debug, None);
    assert_eq!(
        dlo.setting.driconf.iter().collect::<Vec<_>>(),
        [(
            &String::from("kk_expose_device_local_only_memory_type"),
            &String::from("true")
        )]
    );
    for case in [
        "dEQP-VK.memory.allocation.basic.percent_1.forward.count_12",
        "dEQP-VK.memory.requirements.memory_property_flags.check_all",
        "dEQP-VK.memory.mapping.suballocation.full.variable.implicit_unmap",
        "dEQP-VK.api.info.get_physical_device_properties2.memory_properties.basic",
        "dEQP-VK.api.buffer_memory_requirements.create_no_flags.ext_mem_flags_excluded.method1.\
         other_usage_bits",
        "dEQP-VK.image.host_image_copy.properties.properties",
        "dEQP-VK.image.host_image_copy.identical_memory_layout.linear.b8g8r8a8_sint",
        "dEQP-VK.memory.external_memory_host.simple_allocation.minImportedHostPointerAlignment_x1",
    ] {
        assert!(memory.matches(case), "{case}");
    }
    assert!(
        memory.matches("dEQP-VK.memory.binding.maintenance6.priority.regular.dedicated.buffer_33")
    );
    assert!(!memory.matches("dEQP-VK.memory.binding.priority.aliasing.suballocated.buffer_33"));
    assert!(!memory.matches(
        "dEQP-VK.image.host_image_copy.draw_r16_unorm_r16_unorm.barrier_transition_host_copy.\
         image_to_memory.general_general.color_attachment_optimal.linear.0_16_64.16x16"
    ));
}

#[test]
fn select_names_groups_or_takes_all() {
    let groups = Groups::builtin().unwrap();
    assert_eq!(groups.select(&[]).unwrap().len(), groups.groups.len());
    let one = groups.select(&[String::from("draw")]).unwrap();
    assert_eq!(one.len(), 1);
    let e = groups.select(&[String::from("nope")]).err().unwrap();
    assert!(e.contains("unknown deqp-vk group \"nope\""), "{e}");
}

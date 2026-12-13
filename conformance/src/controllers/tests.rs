use super::*;

/// Entries of `ioreg -r -c IOHIDDevice -d1 -w0 -l` on a Mac without a
/// controller, cut to the properties the parser reads and a few others: a
/// keyboard and trackpad, a mouse whose pairs include usage 0 and 128 of the
/// generic desktop page, and a device without a product string.
const NO_CONTROLLER: &str = r#"+-o AppleHIDTransportHIDDevice  <class AppleHIDTransportHIDDevice, id 0x10000103b, registered, matched, active, busy 0 (139 ms), retain 10>
    {
      "PrimaryUsagePage" = 1
      "Product" = "Apple Internal Keyboard / Trackpad"
      "DeviceUsagePairs" = ({"DeviceUsagePage"=1,"DeviceUsage"=2},{"DeviceUsagePage"=1,"DeviceUsage"=1},{"DeviceUsagePage"=13,"DeviceUsage"=5},{"DeviceUsagePage"=65280,"DeviceUsage"=12})
      "PrimaryUsage" = 2
    }

+-o AppleUserUSBHostHIDDevice  <class AppleUserHIDDevice, id 0x100001693, registered, matched, active, busy 0 (8 ms), retain 16>
    {
      "PrimaryUsagePage" = 1
      "Product" = "Razer Naga V2 Pro"
      "DeviceUsagePairs" = ({"DeviceUsagePage"=1,"DeviceUsage"=6},{"DeviceUsagePage"=1,"DeviceUsage"=2},{"DeviceUsagePage"=1,"DeviceUsage"=1},{"DeviceUsagePage"=12,"DeviceUsage"=1},{"DeviceUsagePage"=1,"DeviceUsage"=128},{"DeviceUsagePage"=1,"DeviceUsage"=0})
      "PrimaryUsage" = 6
    }

+-o IOHIDUserDevice  <class IOHIDUserDevice, id 0x1000019cd, registered, matched, active, busy 0 (7 ms), retain 8>
    {
      "Product" =
      "DeviceUsagePairs" = ({"DeviceUsagePage"=65280,"DeviceUsage"=18})
      "PrimaryUsage" = 18
      "PrimaryUsagePage" = 65280
    }

"#;

/// A `DualSense Wireless Controller` over Bluetooth, written in the same
/// format: a gamepad by its pairs and its primary usage.
const DUALSENSE: &str = r#"+-o AppleUserHIDDevice  <class AppleUserHIDDevice, id 0x100002000, registered, matched, active, busy 0 (5 ms), retain 12>
    {
      "Transport" = "Bluetooth"
      "PrimaryUsagePage" = 1
      "Product" = "DualSense Wireless Controller"
      "DeviceUsagePairs" = ({"DeviceUsagePage"=1,"DeviceUsage"=5})
      "VendorID" = 1356
      "ProductID" = 3302
      "PrimaryUsage" = 5
    }

"#;

fn controller(product: &str, ids: Option<(u32, u32)>, usage: &'static str) -> Controller {
    Controller {
        product: product.to_owned(),
        vendor_id: ids.map(|(vendor, _)| vendor),
        product_id: ids.map(|(_, product)| product),
        usage,
    }
}

/// An entry of a device with no product string whose only properties are
/// `pairs` and the primary usage.
fn device(pairs: &str, primary: (u32, u32)) -> String {
    format!(
        "+-o IOHIDUserDevice  <class IOHIDUserDevice, id 0x1, registered>\n    {{\n      \
         \"DeviceUsagePairs\" = ({pairs})\n      \"PrimaryUsagePage\" = {}\n      \
         \"PrimaryUsage\" = {}\n    }}\n",
        primary.0, primary.1
    )
}

#[test]
fn keyboards_mice_and_vendor_devices_are_no_controllers() {
    assert_eq!(parse_ioreg(NO_CONTROLLER), []);
    assert_eq!(parse_ioreg(""), []);
}

#[test]
fn a_gamepad_is_found_among_other_devices_with_its_name_and_ids() {
    let dump = format!("{NO_CONTROLLER}{DUALSENSE}");
    assert_eq!(
        parse_ioreg(&dump),
        [controller(
            "DualSense Wireless Controller",
            Some((0x054c, 0x0ce6)),
            "gamepad"
        )]
    );
    let first = format!("{DUALSENSE}{NO_CONTROLLER}");
    assert_eq!(parse_ioreg(&first).len(), 1);
}

#[test]
fn a_device_with_several_interfaces_is_named_once() {
    let twice = format!("{DUALSENSE}{NO_CONTROLLER}{DUALSENSE}");
    assert_eq!(parse_ioreg(&twice).len(), 1);
    let usb = DUALSENSE.replace("\"ProductID\" = 3302", "\"ProductID\" = 3570");
    assert_eq!(parse_ioreg(&format!("{DUALSENSE}{usb}")).len(), 2);
}

#[test]
fn joysticks_and_multi_axis_controllers_count_too() {
    assert_eq!(
        parse_ioreg(&device(r#"{"DeviceUsagePage"=1,"DeviceUsage"=4}"#, (1, 4))),
        [controller("", None, "joystick")]
    );
    assert_eq!(
        parse_ioreg(&device(r#"{"DeviceUsagePage"=1,"DeviceUsage"=8}"#, (1, 8))),
        [controller("", None, "multi-axis controller")]
    );
}

#[test]
fn any_usage_pair_or_the_primary_usage_makes_a_controller() {
    let second_pair = device(
        r#"{"DeviceUsagePage"=1,"DeviceUsage"=2},{"DeviceUsagePage"=1,"DeviceUsage"=5}"#,
        (1, 2),
    );
    assert_eq!(parse_ioreg(&second_pair)[0].usage, "gamepad");
    let primary_only = device(r#"{"DeviceUsagePage"=1,"DeviceUsage"=2}"#, (1, 4));
    assert_eq!(parse_ioreg(&primary_only)[0].usage, "joystick");
}

#[test]
fn a_controller_usage_on_another_page_is_none() {
    let consumer = device(r#"{"DeviceUsagePage"=12,"DeviceUsage"=5}"#, (12, 4));
    assert_eq!(parse_ioreg(&consumer), []);
}

#[test]
fn nested_entry_lines_start_entries_too() {
    let nested = format!("  | {}", DUALSENSE.replace('\n', "\n  | "));
    assert_eq!(parse_ioreg(&format!("{NO_CONTROLLER}{nested}")).len(), 1);
}

#[test]
fn a_controller_names_its_product_usage_and_ids() {
    assert_eq!(
        controller(
            "DualSense Wireless Controller",
            Some((0x054c, 0x0ce6)),
            "gamepad"
        )
        .to_string(),
        "\"DualSense Wireless Controller\" (gamepad), vendor 054c product 0ce6"
    );
    assert_eq!(
        controller("", None, "joystick").to_string(),
        "a HID joystick"
    );
}

#[test]
fn no_controller_lets_the_exe_run() {
    assert_eq!(refusal("dinput", Ok(Vec::new())), Ok(()));
}

#[test]
fn a_controller_refuses_the_exe_and_is_named() {
    let error = refusal("dinput", Ok(parse_ioreg(DUALSENSE))).unwrap_err();
    assert!(
        error.starts_with(
            "dinput's tests need no game controller attached, and macOS lists one: \
             \"DualSense Wireless Controller\" (gamepad), vendor 054c product 0ce6;"
        ),
        "{error}"
    );
    assert!(error.contains("run the same command again"), "{error}");
    let two = vec![
        controller("", None, "joystick"),
        controller("Pad", Some((1, 2)), "gamepad"),
    ];
    let error = refusal("dinput", Ok(two)).unwrap_err();
    assert!(
        error.contains(
            "macOS lists 2: a HID joystick; \"Pad\" (gamepad), vendor 0001 product 0002;"
        ),
        "{error}"
    );
}

#[test]
fn a_list_that_cannot_be_read_refuses_the_exe() {
    let error = refusal("dinput", Err(String::from("ioreg failed"))).unwrap_err();
    assert_eq!(
        error,
        "cannot tell whether a game controller is attached, which dinput's tests need: ioreg \
         failed"
    );
}

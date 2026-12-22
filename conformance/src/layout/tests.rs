use std::os::unix::fs::PermissionsExt as _;

use super::*;
use crate::scratch::Scratch;

#[test]
fn the_root_is_wine_build_root_or_the_checkout_s_parent() {
    let manifest = Path::new("/Users/me/wine/scripts/conformance");
    assert_eq!(root(None, manifest), Path::new("/Users/me/wine"));
    assert_eq!(
        root(Some(OsStr::new("")), manifest),
        Path::new("/Users/me/wine")
    );
    assert_eq!(
        root(Some(OsStr::new("/elsewhere")), manifest),
        Path::new("/elsewhere")
    );
    let root = Path::new("/r");
    assert_eq!(default_bundle(root), Path::new("/r/dist/wine"));
    assert_eq!(default_state(root), Path::new("/r/build/conformance"));
}

#[test]
fn a_bundle_needs_its_tests() {
    let dir = Scratch::new("layout", "bundle");
    let error = Bundle::open(&dir).err().unwrap_or_default();
    assert!(error.contains("bin/wine is missing"), "{error}");
    fs::create_dir_all(dir.join("bin")).unwrap();
    fs::create_dir_all(dir.join("lib/wine/tests")).unwrap();
    for file in ["bin/wine", "bin/wineserver", "lib/wine/tests/VERSION"] {
        fs::write(dir.join(file), "").unwrap();
    }
    let error = Bundle::open(&dir).err().unwrap_or_default();
    assert!(error.contains("COMPONENTS is missing"), "{error}");
    fs::write(dir.join("lib/wine/tests/COMPONENTS"), "").unwrap();
    let bundle = Bundle::open(&dir).unwrap();
    assert_eq!(bundle.app, dir.join("wine.app"));
    assert_eq!(
        bundle.test_exe(PeDir::I386, "d3d8"),
        dir.join("lib/wine/tests/i386-windows/d3d8_test.exe")
    );
}

#[test]
fn vkd3d_proton_s_tests_need_their_commit() {
    let dir = Scratch::new("layout", "vkd3d-proton-tests");
    let error = Vkd3dProtonTests::open(&dir).err().unwrap_or_default();
    assert!(error.contains("build-vkd3d-proton-tests.sh"), "{error}");
    fs::write(dir.join("COMMIT"), "\n").unwrap();
    let error = Vkd3dProtonTests::open(&dir).err().unwrap_or_default();
    assert!(error.contains("is empty"), "{error}");
    fs::write(dir.join("COMMIT"), "1c2521d9\n").unwrap();
    let tests = Vkd3dProtonTests::open(&dir).unwrap();
    assert_eq!(tests.commit, "1c2521d9");
    assert_eq!(
        tests.test_exe(PeDir::X86_64),
        dir.join("x86_64-windows/vkd3d-proton_test.exe")
    );
}

#[test]
fn a_directory_is_claimed_only_when_missing_empty_or_marked_so() {
    let dir = Scratch::new("layout", "claim");
    let tree = dir.join("state");
    claim_dir(&tree, STATE_TREE).unwrap();
    assert_eq!(
        fs::read_to_string(tree.join(TREE_MARKER)).unwrap(),
        "conformance\n"
    );
    fs::write(tree.join("kept"), "").unwrap();
    claim_dir(&tree, STATE_TREE).unwrap();
    assert!(tree.join("kept").exists());

    let error = claim_dir(&tree, PREFIX_TREE).err().unwrap_or_default();
    assert!(error.contains("is the tree 'conformance', not"), "{error}");

    let foreign = dir.join("foreign");
    fs::create_dir_all(&foreign).unwrap();
    claim_dir(&foreign, STATE_TREE).unwrap();
    fs::remove_file(foreign.join(TREE_MARKER)).unwrap();
    fs::write(foreign.join("data"), "").unwrap();
    let error = claim_dir(&foreign, STATE_TREE).err().unwrap_or_default();
    assert!(error.contains("has no .wine-build-tree"), "{error}");
    let error = fresh_dir(&foreign, STATE_TREE).err().unwrap_or_default();
    assert!(error.contains("has no .wine-build-tree"), "{error}");
    assert!(
        foreign.join("data").exists(),
        "an unmarked tree was deleted"
    );
}

#[test]
fn a_fresh_directory_replaces_only_its_own_tree() {
    let dir = Scratch::new("layout", "fresh");
    let prefix = dir.join("prefix");
    fresh_dir(&prefix, PREFIX_TREE).unwrap();
    fs::write(prefix.join("system.reg"), "").unwrap();
    fresh_dir(&prefix, PREFIX_TREE).unwrap();
    assert!(!prefix.join("system.reg").exists());
    assert!(prefix.join(TREE_MARKER).exists());
    let error = fresh_dir(&prefix, WORK_TREE).err().unwrap_or_default();
    assert!(error.contains("not 'conformance-work'"), "{error}");
}

/// The names in `dir`, sorted.
fn names(dir: &Path) -> Vec<String> {
    let mut names: Vec<String> = fs::read_dir(dir)
        .unwrap()
        .map(|entry| entry.unwrap().file_name().into_string().unwrap())
        .collect();
    names.sort();
    names
}

/// A tree that holds nothing but `.DS_Store` files, as Finder leaves one
/// whose delete was interrupted, and empty subdirectories (`users` once its
/// file is gone) is empty: it is taken and emptied. A file of any other name
/// in it keeps it from being taken.
#[test]
fn a_tree_of_ds_store_files_alone_is_empty() {
    let dir = Scratch::new("layout", "ds-store");
    let prefix = dir.join("prefix");
    fs::create_dir_all(prefix.join("drive_c/users")).unwrap();
    for file in [".DS_Store", "drive_c/.DS_Store", "drive_c/users/data"] {
        fs::write(prefix.join(file), "").unwrap();
    }
    let error = fresh_dir(&prefix, PREFIX_TREE).err().unwrap_or_default();
    assert!(error.contains("has no .wine-build-tree"), "{error}");
    assert!(prefix.join("drive_c/users/data").exists());

    fs::remove_file(prefix.join("drive_c/users/data")).unwrap();
    fresh_dir(&prefix, PREFIX_TREE).unwrap();
    assert_eq!(names(&prefix), [TREE_MARKER]);
}

/// A delete that fails part way keeps the tree's marker, so the next
/// invocation takes the tree as its own and empties it. An error a
/// `.DS_Store` cannot cause, here permission denied, ends the delete in the
/// first pass and names the entry.
#[test]
fn a_failed_delete_keeps_the_marker() {
    let dir = Scratch::new("layout", "failed");
    let prefix = dir.join("prefix");
    fresh_dir(&prefix, PREFIX_TREE).unwrap();
    let locked = prefix.join("drive_c/windows");
    fs::create_dir_all(&locked).unwrap();
    fs::write(locked.join("win.ini"), "").unwrap();
    fs::write(prefix.join("system.reg"), "").unwrap();
    fs::set_permissions(&locked, fs::Permissions::from_mode(0o555)).unwrap();
    let error = fresh_dir(&prefix, PREFIX_TREE).err().unwrap_or_default();
    fs::set_permissions(&locked, fs::Permissions::from_mode(0o755)).unwrap();
    let entry = format!("{}: ", prefix.join("drive_c").display());
    assert!(error.contains("cannot delete"), "{error}");
    assert!(error.contains(&entry), "{error}");
    assert!(error.contains("Permission denied"), "{error}");
    assert!(prefix.join(TREE_MARKER).is_file());

    fresh_dir(&prefix, PREFIX_TREE).unwrap();
    assert_eq!(names(&prefix), [TREE_MARKER]);
}

/// Only "Directory not empty", which a `.DS_Store` can cause, is tried
/// again: an entry that stays so ends the delete after the last pass, any
/// other error in the first. Both name the entry.
#[test]
fn only_a_directory_not_empty_is_tried_again() {
    let dir = Scratch::new("layout", "busy");
    let prefix = dir.join("prefix");
    fresh_dir(&prefix, PREFIX_TREE).unwrap();
    fs::create_dir_all(prefix.join("drive_c")).unwrap();
    let entry = format!("{}: ", prefix.join("drive_c").display());
    for (kind, passes) in [
        (io::ErrorKind::DirectoryNotEmpty, EMPTY_PASSES),
        (io::ErrorKind::PermissionDenied, 1),
    ] {
        let mut calls = 0;
        let error = empty_tree(&prefix, |_| {
            calls += 1;
            Err(kind.into())
        })
        .unwrap_err();
        assert_eq!(calls, passes, "{kind:?}");
        assert_eq!(error.kind(), kind);
        assert!(error.to_string().starts_with(&entry), "{error}");
    }
}

/// A delete removes symbolic links, at the top of the tree and inside it,
/// and never what they point to.
#[test]
fn a_delete_never_follows_a_symbolic_link() {
    let dir = Scratch::new("layout", "links");
    let outside = dir.join("outside");
    fs::create_dir_all(&outside).unwrap();
    fs::write(outside.join("kept"), "").unwrap();
    let prefix = dir.join("prefix");
    fresh_dir(&prefix, PREFIX_TREE).unwrap();
    fs::create_dir_all(prefix.join("dosdevices")).unwrap();
    std::os::unix::fs::symlink(&outside, prefix.join("link")).unwrap();
    std::os::unix::fs::symlink(&outside, prefix.join("dosdevices/z:")).unwrap();
    fresh_dir(&prefix, PREFIX_TREE).unwrap();
    assert_eq!(names(&prefix), [TREE_MARKER]);
    assert_eq!(names(&outside), ["kept"]);
}

/// A symbolic link counts as content, even to a directory of `.DS_Store`
/// files alone: an unmarked tree that holds one is refused and left as it
/// is.
#[test]
fn a_symbolic_link_keeps_an_unmarked_tree_from_being_taken() {
    let dir = Scratch::new("layout", "link-only");
    let target = dir.join("target");
    fs::create_dir_all(&target).unwrap();
    fs::write(target.join(DS_STORE), "").unwrap();
    let prefix = dir.join("prefix");
    fs::create_dir_all(&prefix).unwrap();
    std::os::unix::fs::symlink(&target, prefix.join("link")).unwrap();
    let error = fresh_dir(&prefix, PREFIX_TREE).err().unwrap_or_default();
    assert!(error.contains("has no .wine-build-tree"), "{error}");
    assert_eq!(names(&prefix), ["link"]);
    assert_eq!(names(&target), [DS_STORE]);
}

/// A `.DS_Store` that appears while the tree is emptied, in a directory
/// being deleted and in the tree itself, goes in a later pass. The first
/// pass fails on it with "Directory not empty", as a Finder window makes
/// `remove_dir_all` fail.
#[test]
fn a_ds_store_written_during_the_delete_goes_in_a_later_pass() {
    let dir = Scratch::new("layout", "latecomer");
    let prefix = dir.join("prefix");
    fresh_dir(&prefix, PREFIX_TREE).unwrap();
    fs::create_dir_all(prefix.join("drive_c/windows")).unwrap();
    fs::write(prefix.join("system.reg"), "").unwrap();
    let mut raced = 0;
    empty_tree(&prefix, |path| {
        if path.ends_with("drive_c") && raced == 0 {
            raced += 1;
            fs::remove_dir_all(path.join("windows"))?;
            fs::write(path.join(DS_STORE), "")?;
            fs::write(prefix.join(DS_STORE), "")?;
            let error = fs::remove_dir(path).unwrap_err();
            assert_eq!(error.kind(), io::ErrorKind::DirectoryNotEmpty);
            return Err(error);
        }
        remove_entry(path)
    })
    .unwrap();
    assert_eq!(raced, 1);
    assert_eq!(names(&prefix), [TREE_MARKER]);
}

/// A symbolic link in place of an inner tree is refused, and its target is
/// neither marked nor emptied.
#[test]
fn an_inner_tree_is_never_a_symbolic_link() {
    let dir = Scratch::new("layout", "link");
    let target = dir.join("target");
    fs::create_dir_all(&target).unwrap();
    let link = dir.join("prefix");
    std::os::unix::fs::symlink(&target, &link).unwrap();
    for result in [
        fresh_dir(&link, PREFIX_TREE),
        claim_inner(&link, BASELINE_RAW_TREE),
    ] {
        let error = result.err().unwrap_or_default();
        assert!(error.contains("is a symbolic link"), "{error}");
    }
    assert!(!target.join(TREE_MARKER).exists());
    claim_dir(&link, STATE_TREE).unwrap();
}

#[test]
fn a_state_directory_has_one_user_at_a_time() {
    let dir = Scratch::new("layout", "lock");
    let state = State::claim(&dir.join("state")).unwrap();
    let error = State::claim(&dir.join("state")).err().unwrap_or_default();
    assert!(error.contains("another conformance run uses"), "{error}");
    drop(state);
    let state = State::claim(&dir.join("state")).unwrap();
    assert_eq!(state.prefix(), state.dir.join("prefix"));
    assert_eq!(
        state.baseline_raw("d3d12"),
        state.dir.join("baseline-raw/d3d12")
    );
}

/// A copy of the lock's descriptor, as a child spawned by another thread
/// holds until its exec, does not keep the state claimed once the claim is
/// dropped.
#[test]
fn a_dropped_claim_frees_the_state_while_a_copy_of_its_descriptor_is_open() {
    let dir = Scratch::new("layout", "descriptor");
    let state = State::claim(&dir.join("state")).unwrap();
    let copy = state.lock.try_clone().unwrap();
    drop(state);
    let again = State::claim(&dir.join("state"));
    drop(copy);
    assert!(again.is_ok(), "{:?}", again.err());
}

#[test]
fn run_ids_are_utc_times() {
    let at = |seconds| run_id(UNIX_EPOCH + std::time::Duration::from_secs(seconds));
    assert_eq!(at(0), "19700101-000000");
    assert_eq!(at(951_782_400), "20000229-000000");
    assert_eq!(at(1_793_069_563), "20261027-025243");
    assert!(is_run_id(&at(1_793_069_563)));
    for bad in [
        "",
        "20261027025243",
        "20261027-02524",
        "2026102-7025243",
        "../27-025243",
    ] {
        assert!(!is_run_id(bad), "{bad}");
    }
}

#[test]
fn logs_are_named_by_their_key() {
    assert_eq!(
        log_file(&Key::Function(String::from("d3d10:test_a"))),
        "d3d10:test_a.log"
    );
    assert_eq!(log_file(&Key::Whole), "whole.log");
}

#[test]
fn a_digest_names_the_content() {
    let dir = Scratch::new("layout", "digest");
    let file = dir.join("a.exe");
    fs::write(&file, "a").unwrap();
    assert_eq!(file_digest(&file).unwrap(), "fnv1a64:af63dc4c8601ec8c:1");
    fs::write(&file, "").unwrap();
    assert_eq!(file_digest(&file).unwrap(), "fnv1a64:cbf29ce484222325:0");
    assert!(file_digest(&dir.join("missing")).is_err());
}

/// The tests run from copies in the working directory, so what a test
/// process writes beside its executable stays out of the bundle.
#[test]
fn tests_run_from_copies_in_the_working_directory() {
    let dir = Scratch::new("layout", "copy");
    let state = State::claim(&dir.join("state")).unwrap();
    let source = dir.join("d3d11_test.exe");
    let copy = state.test_copy("d3d11", PeDir::I386, &source);
    assert_eq!(
        copy,
        dir.join("state/work/tests/d3d11/i386-windows/d3d11_test.exe")
    );
    fs::write(&source, "one").unwrap();
    fresh_dir(&state.work(), WORK_TREE).unwrap();
    place_test_copy(&source, &copy).unwrap();
    assert_eq!(fs::read_to_string(&copy).unwrap(), "one");
    // A copy in place stays: the bundle does not change during a run.
    fs::write(&source, "two").unwrap();
    place_test_copy(&source, &copy).unwrap();
    assert_eq!(fs::read_to_string(&copy).unwrap(), "one");
    // A fresh working directory gets a new copy.
    fresh_dir(&state.work(), WORK_TREE).unwrap();
    place_test_copy(&source, &copy).unwrap();
    assert_eq!(fs::read_to_string(&copy).unwrap(), "two");
    assert!(place_test_copy(&dir.join("missing.exe"), &dir.join("out/x.exe")).is_err());
}

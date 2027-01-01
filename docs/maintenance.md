# Maintenance

Relocation, the Direct3D trees, floors, pins, CI, and what to check when
something upstream changes.

## Relocation

The bundle runs from any path through dyld alone. There is no `DYLD_*`
variable; the loader app is the only entry point
([loader app](internals.md#loader-app)).

- `build-wine.sh` patches the `SONAME_LIB*` defines of the bundled
  libraries to `@loader_path/../../external/<lib>`, stops on a define the
  allowlist does not account for, and re-patches when `config.status`
  regenerates `config.h` (its soname step).
- Step 3 of [`bundle-wine.sh`](../bin/bundle-wine.sh) copies those
  libraries and their Homebrew closure, `@rpath/` dependencies included,
  into `lib/external/`, rewrites their install names to `@loader_path/`,
  drops `LC_RPATH` entries outside the bundle and re-signs them ad hoc.
- The Vulkan loader, KosmicKrisp, EGL and the gallium library come from
  `MESA_DIST`, not from Homebrew ([Vulkan](internals.md#vulkan)).
- `winegstreamer.so` links GStreamer by the install names
  `GSTREAMER_DIST` gives it. Wine links its modules without room for
  `install_name_tool` to rewrite them, so the step stops on any other name
  ([GStreamer](internals.md#gstreamer)).
- Step 5 fails on a reference to `LEAK_PREFIXES`, a leftover `@rpath/`
  dependency or a dylib that does not `dlopen`, so a missed dependency
  fails the bundle step instead of Wine silently running without it.

## Direct3D trees

Each tree under `lib/wine/dxgi/`, `lib/wine/d3d12/`, `lib/wine/d3d9/` and
`lib/wine/d3d8/` holds one implementation; `DXGI_IMPLS`, `D3D12_IMPLS`,
`D3D9_IMPLS` and `D3D8_IMPLS` in [`profile.sh`](../bin/lib/profile.sh) list
them, and Step 4 of [`bundle-wine.sh`](../bin/bundle-wine.sh) fills them. The
`d3d8` trees have only `i386-windows`, the `d3d12` tree no `i386-windows`.

- The key `dxgi` picks the `dxgi` and the `d3d12` tree of a process. Its
  values are `DXGI_VALUES` in `profile.sh`, and `dxgi_trees` in
  `bundle-wine.sh` names the trees of each, as `dxgi_trees` in
  [`runtime.rs`](../compatdb/core/src/runtime.rs) prepends them.

- Every module a family's trees supply is replaced in the default
  `<arch>-windows/` directory by a fake-module marker, which wineboot
  turns into the prefix's placeholder. Only the marker's machine matters.
- Every 64-bit marker is hybrid (ARM64 with ARM64EC metadata), since
  compatdb.so gives x64 and native ARM64 processes either tree and a
  native ARM64 process rejects an AMD64 placeholder
  ([limitations](internals.md#limitations)). So every 64-bit tree DLL has
  to be ARM64X (`check_trees_arm64x`); Step 4's comment has the details.
- Nothing in any `aarch64-windows` directory may be code an x64 process
  would load but not run natively (`check_pe64_native` in `profile.sh`).
  A new plain ARM64 DLL with code that no x64 process loads goes into
  `PE64_WOW64_HOST` with the reason.

What the bundle step checks is in
[internals.md](internals.md#what-the-bundle-step-checks).

## macOS floors

| Setting | Defined in | Applies to | Constraint |
|---------|------------|------------|------------|
| `MACOS_FLOOR` | [`profile.sh`](../bin/lib/profile.sh) | Exported as `MACOSX_DEPLOYMENT_TARGET` for everything the scripts build except KosmicKrisp's build tools, and the floor every Mach-O in the bundle is checked against | The loader's 8 GB `__PAGEZERO` needs it: an older macOS maps the dyld shared cache inside that zero page, and the loader does not start. Equals the `.cargo/config.toml` row |
| `MACOSX_DEPLOYMENT_TARGET` | [`.cargo/config.toml`](../.cargo/config.toml) | Every crate built by a plain `cargo build` in the repository; the scripts override it for `compatdb.so` | Same as `MACOS_FLOOR` |
| `LSMinimumSystemVersion` | [`launcher/app/Info.plist`](../launcher/app/Info.plist), [`launcher/docktile/Info.plist`](../launcher/docktile/Info.plist) | Mach9.app and its Dock tile plug-in | Same as `MACOS_FLOOR` |

- Without the pin, clang takes the deployment target from the build host.
- Only the minimum is fixed. The SDK is whatever the build host has, at
  least the floor.
- A changed pin reaches Wine on the next `build-wine.sh --clean`.
- A `MACOSX_DEPLOYMENT_TARGET` in the environment may raise `MACOS_FLOOR`
  but not lower it, and overrides the `.cargo/config.toml` value.
- A newer SDK can declare functions macOS has only above the floor. Wine
  then calls them weak-imported, and on an older macOS the call jumps to
  address 0; `minos` does not show this. `FLOOR_NEWER_FUNCS` in
  `profile.sh` lists such functions and hides them from configure while
  the floor is below their version. A change needs a clean Wine build
  (`build-wine.sh --clean`); until then the bundle step fails on a module
  that imports one. `build-gstreamer.sh` handles the same list.
- After a new SDK, search a clean build's log for the compiler warning
  `'<function>' is only available on macOS <version> or newer`.
- A CI or release build builds a bundled Homebrew formula whose bottle is
  above the floor from source, and passes `--strict-floor`. A local bundle
  can exceed the floor through Homebrew's libraries and only warns
  ([Homebrew libraries and the floor](internals.md#homebrew-libraries-and-the-floor)).

## Pinned inputs

What is pinned, and where, is in [internals.md](internals.md#pinned-inputs).
The forks and the sources built from source move to their upstream as
follows; the sections of the [upgrade checklist](#upgrade-checklist) say
how:

| Pin | Moves to |
|-----|----------|
| Wine | Upstream master ([Wine](#wine)) |
| FEX | The newest release tag, `FEX-YYMM` or a point release `FEX-YYMM.N` ([FEX](#fex)) |
| vkd3d-proton | The newest release tag ([DXMT and vkd3d-proton](#dxmt-and-vkd3d-proton)) |
| DXMT | Upstream main ([DXMT and vkd3d-proton](#dxmt-and-vkd3d-proton)) |
| Mullion | Upstream main ([Mullion](#mullion)) |
| Mesa | Upstream main ([Mesa](#mesa-and-the-vulkan-loader)) |
| GStreamer | The newest stable release tag, whose minor version is even ([GStreamer](#gstreamer)) |
| FFmpeg | The release branch of GStreamer's meson port for the newest FFmpeg release gst-libav builds against ([GStreamer](#gstreamer)) |

- `bundle-wine.sh` downloads each artifact in
  [`redist.env`](../pins/redist.env) into `CACHE_DIR` and reuses it while
  its checksum matches; a fresh download that does not match is an error.
  To update one, change both its URL and its SHA-256.
- [`bin/ci/llvm-mingw.sh`](../bin/ci/llvm-mingw.sh) does the same for the
  llvm-mingw of a CI build; to update it, change `LLVM_MINGW_VERSION` and
  `LLVM_MINGW_SHA256` in `redist.env`.
- [`fetch-sparkle.sh`](../launcher/scripts/fetch-sparkle.sh) downloads the
  Sparkle of Mach9.app and refuses a tarball whose checksum does not match;
  to update it, change `SPARKLE_VERSION` and `SPARKLE_SHA256` in
  `redist.env`.
- The script that builds a source pinned by tag and commit fails when the
  tag is not at the commit.
- Microsoft's root and disallowed lists are not pinned; every bundle
  fetches them ([trusted roots](internals.md#trusted-roots)). What is
  pinned is `ANCHORS` in
  [`fetch-trust-lists.pl`](../bin/fetch-trust-lists.pl), the Microsoft
  roots their signer must chain to. When Microsoft moves the lists to a
  new root, the bundle stops with "its signer does not chain to a
  Microsoft root"; add the new root's SHA-1 and SHA-256 from Microsoft's
  PKI repository.
- A `*-src.ref` or `*_REF` that names an annotated tag stands for the
  commit the tag points to, not for the tag object (`src_ref_commit` in
  [`profile.sh`](../bin/lib/profile.sh)). After a change to that function,
  check it on an annotated tag of upstream FEX from the repository root:

  ```bash
  SCRIPT_DIR=bin bash -c '. bin/lib/profile.sh; src_ref_commit FEX-2511 https://github.com/FEX-Emu/FEX'
  git ls-remote https://github.com/FEX-Emu/FEX 'refs/tags/FEX-2511^{}'
  ```

  The first command prints the commit of the second one's line.

## Releases

A `vX.Y.Z` tag makes [`release.yml`](../.github/workflows/release.yml)
build the engine bundle and Mach9.app from one commit and attach both to a
draft release of the tag; `vX.Y.Z-rc.N` does the same for a
[release candidate](#release-candidates), without an appcast and deltas.
Its steps call the build and bundle scripts, the scripts in
[`bin/ci/`](../bin/ci) and those in
[`launcher/scripts/`](../launcher/scripts), each of which says in its
header what it does. The `arm64-*` releases are earlier ones of the engine
alone, and the `cx-*` releases the frozen x86_64 Wine this repository
built before, which runs under Rosetta.

| Trigger | What the run does |
|---------|-------------------|
| `v[0-9]*` tag | Builds the engine and the app, notarizes the app, staples its ticket to the runtime-only bundle's `wine.app`, notarizes the full bundle's `wine.app`, builds the app's appcast unless the tag is a release candidate's, and attaches everything to a draft release; never cancelled |
| Push to `main` that changes a file the build or the app reads, the schedule | Builds and bundles, assembles and signs the app and its DMG, runs the `codesign-bundle.sh notarize --dry-run` pre-flight on both bundles' `wine.app` and `package.sh --notes-only`, saves its caches when on `main`, publishes nothing |
| By hand, on `main` only | A [test build](#test-builds): as on `main`, and also notarizes the app, staples its ticket to the runtime-only bundle's `wine.app`, notarizes the full bundle's `wine.app` and uploads the app's DMG as an artifact of the run |
| Pull request to `main` (no `paths` filter, since its check is required) | As on `main`, in the environment `pull-request` after the owner approves it ([signing identity](#signing-identity)); saves no cache |

- Every run is on a hosted runner of the floor's major macOS version,
  from the branch [`wine-src.ref`](../pins/wine-src.ref) names, with
  `--strict-floor` and `--symbols`. The header and step comments of
  `release.yml` have the details.
- A tag run stamps the tag's version into the app. Every other run stamps
  the latest published release's, with its own commit in the
  `CFBundleShortVersionString`, `X.Y.Z-<commit>`
  ([`version.sh`](../launcher/scripts/version.sh) `--test-build`).
- A run builds and bundles the commit each fork branch named at its step
  "Resolve the fork refs" ([pinned inputs](internals.md#pinned-inputs));
  a push to a fork after that step is built by the next run.
- A pull request from a fork gets no secrets and fails at its first step;
  push the branch to this repository instead.
- A release's notes on GitHub are its [release notes](#release-notes),
  then one bullet per source it was built from (`package.sh`). Add what
  else the release page should say by hand, as short bullets, before
  publishing the draft.
- [`pages.yml`](../.github/workflows/pages.yml) deploys the GitHub Pages
  site at `mach9.app` ([updates in the field](#updates-in-the-field)),
  which also serves the [spec](https://mach9.app/compatdb_core/) and the
  landing page from [`site/`](../site). Its header says what the site
  holds and when it runs.
- [`compatdb.yml`](../.github/workflows/compatdb.yml) checks the
  formatting of the compatdb crates and tests, lints and builds the
  rustdoc of `compatdb-core` on Linux in minutes; its header says when it
  runs.
- [`launcher.yml`](../.github/workflows/launcher.yml) checks the
  formatting and lints and tests the launcher crates on macOS in minutes,
  and runs `test-appcast.sh`, `test-make-dmg.sh`, `test-codesign-bundle.sh`
  and `test-leftovers.sh`; its header says when it runs. A change to the
  launcher on `main` also runs `release.yml`, which assembles the app.
  [`test-leftovers.sh`](../launcher/scripts/test-leftovers.sh) checks that
  no macOS helper of an ended game stays. Its parts with a helper that macOS
  really leaves behind need the engine and a Metal 4 GPU, so they run
  locally only: `launcher/scripts/test-leftovers.sh --engine dist/wine`,
  after a change to
  [`leftovers.rs`](../launcher/app/src/leftovers.rs) or to the log pump, and
  on a new macOS.
- [`conformance.yml`](../.github/workflows/conformance.yml) checks the
  formatting and lints, tests and builds the rustdoc of the `conformance`
  crate on macOS; its header says when it runs. The graphics tests
  themselves run locally only
  ([conformance runner](internals.md#conformance-runner)).
- [`windows.yml`](../.github/workflows/windows.yml) measures on Windows
  what tests of ours expect
  ([measurements on Windows](internals.md#measurements-on-windows)); its
  header says when it runs.

### Cutting a release

A release is a pushed annotated tag and nothing else: the tag is the
version, its message the notes, and no file in the repository names
either.

1. Compare the speed of a full bundle of the commit to release, in
   `dist/wine`, with the last release: `bench/engine.sh`
   ([engine comparison](internals.md#engine-comparison)). It takes a few
   minutes on an idle Mac. Fix a workload that is slower than its limit, or
   name the reason in the release notes.
2. Write the [release notes](#release-notes) to a file outside the
   checkout.
3. Tag the commit to release, usually the tip of `main`:
   `git tag -a --cleanup=verbatim -F notes.md vX.Y.Z <commit>`.
   Optionally tag a [release candidate](#release-candidates) first.
4. Check the notes the run will read:
   `bin/ci/tag-notes.sh --local vX.Y.Z`.
5. Push the tag: `git push origin vX.Y.Z`.
6. Once the draft exists, tag the forks with `bin/tag-forks.sh vX.Y.Z`
   ([fork tags](#fork-tags)).
7. Check the draft, add to its notes, and publish it with "Set as the
   latest release" checked. Publishing runs `pages.yml`, and only then
   do the copies in the field and the download link see it
   ([updates in the field](#updates-in-the-field)).

A pushed tag with wrong notes, or one the run refuses for its notes, is
tagged again and force-pushed, after deleting its draft
([release notes](#release-notes)).

Only a `v*` release that carries `appcast.xml` and `Mach9.dmg` may be
marked Latest, so never a release candidate. With one without them, the
download link gets a 404, `pages.yml` fails and leaves the previous site
deployed, and the next tag run's preflight fails. With one that is no `v*`
release, every other run of `release.yml` (`main`, pull requests, the
schedule and test builds) fails too, at `version.sh --test-build`, which
takes its version.

A tag run fails before the expensive build when:

- the tag is neither `vX.Y.Z` nor `vX.Y.Z-rc.N`;
- another `v*` draft exists;
- the tag is lightweight or its message is empty
  ([`tag-notes.sh`](../bin/ci/tag-notes.sh));
- `appcast.sh --preflight` refuses, for a release candidate as for a
  release: the version is not above the latest appcast's, that appcast
  lists a candidate, `SPARKLE_ED_KEY` is not the key the app ships with,
  or the app's `LSMinimumSystemVersion` is missing or not a dotted
  version.

After the build, a tag run:

1. checks, signs, notarizes and staples the app;
2. staples the app's ticket to the runtime-only bundle's `wine.app`, which
   the app holds byte for byte;
3. notarizes and staples the full bundle's `wine.app`, which has a seal of
   its own ([loader app](internals.md#loader-app));
4. packs the tarballs ([`package.sh`](../bin/ci/package.sh)) and frees disk
   space;
5. packs the app's DMG and, unless it is a release candidate, builds the
   appcast with the deltas into this release
   ([`make-release.sh`](../launcher/scripts/make-release.sh),
   [`appcast.sh`](../launcher/scripts/appcast.sh)).

The draft of a release holds the following, that of a release candidate
the same without the deltas and `appcast.xml`:

- the engine's tarballs, named after the tag: the runtime-only bundle,
  the full bundle as `-dev`, and the symbols;
- `Mach9.dmg`, the name the download link asks
  `releases/latest/download` for;
- the deltas from earlier releases into this one;
- `appcast.xml`, which lists this release and the earlier ones, each
  pointing at `Mach9.dmg` in its own release;
- `sources.txt`, the sources of the notes with their full commits
  ([`package.sh`](../bin/ci/package.sh)).

The appcast is built on the one of the latest published release, so
drafts have to be published in the order they were made, and a draft
blocks the next tag run until it is published or deleted. Tag runs wait
for each other, so a second tag pushed during a run meets its draft. To
re-run a failed tag run that already created its draft, delete that draft
first.

- `appcast.sh` makes deltas from the newest releases only, up to its cap
  `MAXIMUM_DELTAS` ([`appcast.sh`](../launcher/scripts/appcast.sh)); a
  copy on an older release updates with the whole DMG. It downloads the
  DMG of each of them, and `generate_appcast` unpacks each and diffs it
  against the new app. Disk use and time grow with the cap; the log shows
  `df -h` before and after.
- A release that rebuilds Wine changes most files of the bundle, so its
  deltas are much larger than those of a release that changes only the
  launcher. `generate_appcast` leaves out a delta it cannot make and one
  larger than 7/8 of the new DMG, and a copy on that release downloads the
  whole DMG.
- `generate_appcast` makes deltas into the newest release of each floor,
  so after a change of `LSMinimumSystemVersion` it would also diff the
  delta sources against the newest release of the old floor, as long as
  that release is a delta source. `appcast.sh` writes `generate_appcast`'s
  ignore marker for every delta between two delta sources first, so it
  makes only the deltas into the new release. Every earlier release keeps
  its item as the latest appcast has it, so a Mac below a raised floor
  keeps that release, with its published deltas, as its newest update.
  `--preflight` prints how the floor compares with the newest release's.
- Only the tag run of a release builds an appcast with the release key and
  the published DMGs. At the first release after a floor change, check:
  - the preflight log line that reports the raise;
  - that the log of "Release Mach9.app" has no warning that
    `generate_appcast` made a delta into an earlier release;
  - before publishing the draft, that the previous release's item in the
    draft's `appcast.xml` is the same as in the live appcast;
  - that the new item carries the new `sparkle:minimumSystemVersion`;
  - that the draft's assets hold no delta into the previous release.
- [`test-appcast.sh`](../launcher/scripts/test-appcast.sh) runs
  `appcast.sh` across a raised, an unchanged and a lowered floor, offline
  and with a throwaway key, on more earlier releases than the cap, and
  checks which DMGs `generate_appcast` reads and which deltas it makes.
  It also runs `make-release.sh` on a release candidate and then on the
  release it leads to, which must not count the candidate.
  `launcher.yml` runs it on a change under `launcher/` or to
  `pins/redist.env`.

### Release notes

A release's notes are the message of its annotated tag; no file in the
repository holds them. The tag run reads them with
[`tag-notes.sh`](../bin/ci/tag-notes.sh), `appcast.sh` embeds them in the
appcast, and the app's update window shows them. Sparkle renders the
Markdown, so headings and lists work. The draft's body starts with the
same text.

- Keep them short and written for users.
- Write one paragraph or one bullet per line, with headings and blank
  lines as usual, and no hard wrap: GitHub renders a single newline in the
  release body as a line break.
- Tag with `--cleanup=verbatim`. git's default cleanup drops every line
  that starts with `#`, the headings among them.
- A release candidate's notes are its own tag's message; give it the
  notes of the release it leads to. Only its release page shows them.
- Anything longer, for people reading the release page, goes into the
  draft by hand, after the components the release was built from.
- Check a tag's notes before pushing it:
  `bin/ci/tag-notes.sh --local vX.Y.Z`.
- Only the new release's notes are read. The appcast keeps the notes of
  the earlier releases it lists, and `appcast.sh` carries them over. The
  GitHub releases have them too.

A pushed tag that is lightweight, has an empty message or has wrong notes
is replaced, as long as its release is not published:

1. Cancel the tag's run if it is still going, then delete its draft, if
   it made one.
2. Tag again over it:
   `git tag -f -a --cleanup=verbatim -F notes.md vX.Y.Z <commit>`.
3. Force-push the tag: `git push -f origin vX.Y.Z`. The push starts a new
   tag run.

Editing the draft's body is not enough for wrong notes: the draft's
`appcast.xml` embeds them, and the update window shows those.

### Fork tags

A release is built from the tips of the fork branches, and they are
force-pushed at every rebase. Only a tag keeps such a commit fetchable.
[`tag-forks.sh`](../bin/tag-forks.sh) tags each fork as `mach9-<tag>` at
the commit the draft's `sources.txt` names in full; its header has the
details.

- A fork is a source in a repository of this repository's owner. The
  sources pinned in [`redist.env`](../pins/redist.env) get no tag.
- It pushes each tag from the fork's checkout beside this one (`src`,
  `src-*`), with the owner's credentials. The tag run cannot: its token
  writes to this repository only. It could run the script after "Create
  draft release" with a token in the environment `release` that may write
  the contents of the fork repositories.
- Run it before the next rebase of a fork: a commit that neither the fork
  nor a checkout still has cannot be tagged.
- A second run changes nothing. `bin/tag-forks.sh --check <tag>` checks a
  release at any time and exits non-zero when a fork has no tag or has it
  at another commit.
- The tags are lightweight. `build-vkd3d-proton.sh` keeps them out of its
  clone, with a negative refspec that needs git 2.29 or later, since
  vkd3d-proton's version is its `git describe --tags`.

When it fails:

- `sources.txt` cannot be downloaded: download it from the draft's page
  and pass it with `--sources <file>`.
- The release tag is not at the record's Mach9 commit: the draft is not
  of this tag's commit. Delete the draft and run the tag run again.
- A push is refused: the checkout's origin needs the owner's credentials
  for the fork.
- A tag at another commit is never moved. One left from an earlier draft
  of the same tag, deleted and built again, names a commit no published
  release names: delete it in the fork
  (`git -C <checkout> push origin :refs/tags/mach9-<tag>`) and run the
  script again.
- A commit no repository has any more: the draft names a source nobody can
  get. Delete the draft, re-run the tag run, which builds the current tips,
  and tag the new draft.
- No checkout of a fork: clone it beside this checkout as `src-<name>`, or
  pass `--checkout <dir>`.

### Release candidates

A tag `vX.Y.Z-rc.N` runs the steps of a release on the commit it tags,
notarization included, but builds no appcast and no deltas. Its draft is a
prerelease with `Mach9.dmg`, the engine's tarballs and `sources.txt`.

- No copy is ever offered a candidate, one of an earlier candidate
  included. Testers download its `Mach9.dmg` from its release page.
- Publish the draft as a prerelease. It is then never Latest, so
  `pages.yml`, the download link and the test builds pass over it.
- A copy of the candidate polls the same feed as every other copy and is
  offered X.Y.Z once that is Latest: its `CFBundleVersion`, `X.Y.ZrcN`,
  sorts above every earlier release and below X.Y.Z (`bundle_version` in
  [`lib.sh`](../launcher/scripts/lib.sh)). There is no delta from a
  candidate, so it downloads the whole DMG.
- The appcast of X.Y.Z is built on the latest release's, so a candidate is
  neither listed in it nor counted as a delta source. `appcast.sh` refuses
  a candidate, and a latest appcast that lists one.
- A local build after the candidate's tag carries the candidate's version
  ([building](building.md#mach9app)) and is offered X.Y.Z too.
- Its DMG and source notice are published like a release's, so tag its
  forks before publishing its draft too: `bin/tag-forks.sh vX.Y.Z-rc.N`
  gives them the tag `mach9-vX.Y.Z-rc.N` ([fork tags](#fork-tags)).
- A candidate does not rehearse the update to X.Y.Z. `test-appcast.sh`
  checks how the appcast and the deltas are built, with stand-in apps;
  nothing installs an update before X.Y.Z is out.

### Test builds

Every manual run of `release.yml` is a test build: a notarized Mach9.app
for testers, built from the pins, at the tips of the branches they name.
To test a Wine or other fork change, merge it to its fork branch first,
then:

```bash
gh workflow run release.yml --repo athei/mach9 --ref main
```

- A manual run on a tag or another branch is refused; a release comes
  from pushing its tag.
- The run notarizes and staples both Wine bundles' `wine.app` as a
  release does, so a release is not the first run to submit them.
- The run signs, notarizes and staples the app and uploads its DMG,
  `Mach9-<version>.dmg`, as an artifact of the run, which expires after a
  short time. Its job summary links the DMG and names the sources the
  bundle was built from (`package.sh`). It builds no appcast, deltas or
  release.
- The app's `CFBundleShortVersionString` is the version of the latest
  published release, X.Y.Z, and the commit of this repository,
  `X.Y.Z-<commit>` (`version.sh --test-build`). Its `CFBundleVersion` is
  X.Y.Z's, so Sparkle offers it no update until the next release, and
  then that release.
- Its first update may try the delta from X.Y.Z, whose `CFBundleVersion`
  it shares, fail the delta's check of the installed app, and download
  the whole DMG instead.
- It is the same app as a release, with the same bundle id and settings:
  installing it replaces the installed Mach9.
- It saves caches as a push to `main` does. It runs in a concurrency
  group of its own, so builds of `main` neither cancel it nor wait for
  it.

### Updates in the field

Every copy polls the `SUFeedURL` of its
[`Info.plist`](../launcher/app/Info.plist), for good. Every release after
0.2.0-rc.2 polls the appcast on `mach9.app`, this repository's GitHub
Pages site, which [`pages.yml`](../.github/workflows/pages.yml) deploys;
its header says what the site holds and when it runs.

- The site needs the custom domain `mach9.app` and enforced HTTPS in the
  repository's Pages settings, the domain verified on the GitHub account,
  and the apex records of
  [GitHub's apex domain setup](https://docs.github.com/en/pages/configuring-a-custom-domain-for-your-github-pages-site/managing-a-custom-domain-for-your-github-pages-site#configuring-an-apex-domain)
  in the DNS of `mach9.app` at Gandi LiveDNS. No host of `mach9.app` is a
  web forward.
- Check what the copies see: `curl -sI https://mach9.app/appcast.xml`
  for the status, `curl -s https://mach9.app/appcast.xml | head` for the
  content. Pages' CDN caches the file for a few minutes (its
  `cache-control` header), so a new deployment takes that long to show.
- Marking another release Latest by hand starts no deployment. Redeploy
  then, or whenever the site is wrong:
  `gh workflow run pages.yml --repo athei/mach9`.
- `sparkle.mach9.app`, `updates.mach9.app` and `docs.mach9.app` no longer
  exist. 0.1.0 and 0.2.0-rc.1 poll `updates.mach9.app` and 0.2.0-rc.2
  polls `sparkle.mach9.app`, so Check for Updates shows them an error and
  their background checks fail silently. Their users update by
  downloading the DMG ([app docs](app.md#updates)).
- Never serve an appcast at `updates.mach9.app` again: 0.1.0 and
  0.2.0-rc.1 hang as soon as they show the update window, also on the
  background check before each game launch.
- The config files an earlier Mach9 wrote link to the `compatdb-core`
  docs on `docs.mach9.app`, which are dead; the same pages are on
  `mach9.app`.
- The download link points at GitHub directly,
  `https://github.com/athei/mach9/releases/latest/download/Mach9.dmg`.
  In the appcasts `appcast.sh` builds, from 0.2.0 on, every DMG and delta
  URL points at a release download on GitHub. From the release after
  0.2.0 on, every DMG URL points at the `Mach9.dmg` of its release.
  0.1.0 and 0.2.0 also carry the same DMG as `Mach9-X.Y.Z.dmg`, which the
  `v0.2.0` appcast points at. The `v0.1.0` appcast's DMG URL is on
  `updates.mach9.app`; no copy downloads it, since every copy that polls
  `mach9.app` is newer than 0.1.0.
- A copy installs an update only when it is signed with the EdDSA key
  whose public half is `SUPublicEDKey`, by the Developer ID team the copy
  was signed by, for the bundle id `app.mach9`, with a higher
  `CFBundleVersion`. `appcast.sh` checks the key and the version;
  `codesign-bundle.sh` signs with the identity of the
  [signing identity](#signing-identity) secrets.
- The EdDSA key pair was generated once. Without its private half no copy
  ever accepts another update, so keep a backup of it off the Mac it lives
  on. It lives in that Mac's login keychain, and Sparkle's tools come from
  [`fetch-sparkle.sh`](../launcher/scripts/fetch-sparkle.sh). Export it to
  a file outside the checkout, copy that to the backup, and delete it:

  ```bash
  target/launcher/sparkle/bin/generate_keys -x ~/sparkle-key.txt   # export
  target/launcher/sparkle/bin/generate_keys -f ~/sparkle-key.txt   # import
  rm ~/sparkle-key.txt
  ```

- An update window without notes means the release's appcast item has no
  `<description>`; `appcast.sh` carries each one over from the previous
  appcast.
- How the launcher runs the check is in the header of
  [`update.rs`](../launcher/app/src/update.rs); each skipped check logs
  `update check skipped: <reason>` in `gamelauncher.log`.

### Homebrew formulae

`release.yml` bundles the newest versions Homebrew has, not the ones the
runner image came with. The steps are the local action
[`.github/actions/brew`](../.github/actions/brew/action.yml); the header of
[`brew.sh`](../bin/ci/brew.sh) describes the manifest, the keg cache and
the check.

- A formula without a bottle for the runner's macOS stops the run, since
  building it from source would take hours.
- A formula of `BUNDLED_FORMULAE` or their runtime closure with a dylib
  above `MACOS_FLOOR` is built from source, and the keg cache keeps the
  result ([Homebrew libraries and the floor](internals.md#homebrew-libraries-and-the-floor)).
  The step prints those dylibs before the build.
- The step fails when a formula of the manifest is not installed and
  linked at its version, `brew outdated` names one, or a dylib of the
  bundled formulae is still above the floor.
- [`brew-cache.yml`](../.github/workflows/brew-cache.yml) keeps the keg
  cache current from `main`, so a release build usually downloads little.
- [`test-brew.sh`](../bin/ci/test-brew.sh) runs `brew.sh` against a fake
  Homebrew prefix, without touching the real one; `release.yml` runs it
  before the Homebrew step. Run it after a change to `brew.sh`.

### Other caches

| Cache | Key |
|-------|-----|
| Each staged directory | Runner image and the hash of its `KEY` ([commands](internals.md#commands)), saved under the `KEY` the build wrote |
| ccache directory | Runner image, run ID and attempt; every run restores the newest by prefix |
| DXMT's LLVM 15, Mullion's LLVM 23 | One cache each: its LLVM pin, the floor, the Xcode version and the runner image |
| Pinned downloads | The `redist.env` lines that `pins-key.sh` hashes for it in `release.yml`; `cache/trust-lists` is left out |
| Trust list downloads (`cache/trust-lists`) | `share/wine/TRUST_LISTS` of the bundle, the sequence numbers of the lists; a run restores the newest entry |
| cargo's registry | `Cargo.lock` |
| Sparkle | The `redist.env` lines that `pins-key.sh` hashes for it, and `fetch-sparkle.sh` |
| Xcode choice | Runner image, its version, and the hashes of `host.sh` and `profile.sh`; `brew-cache.yml` shares it |

Only runs on `main` save caches, the Homebrew kegs included. Every run can
read what `main` saved, so a tag build builds only what changed since the
last run on `main`. A cache saved on a tag or another branch would serve
only later runs on that ref, so runs on tags, pull requests and other
branches read `main`'s caches and write none.

- The two LLVM keys do not change with how
  [`llvm.sh`](../bin/lib/llvm.sh) builds LLVM, except for the `noassert` in
  Mullion's, which stands for its LLVM without assertions. To rebuild one
  after such a change, delete the `dxmt-llvm15-*` or `mullion-llvm23-*` caches
  (`gh cache list --key dxmt-llvm15-`, then `gh cache delete <id>`) or
  change the pin. A cache saved before `ensure_llvm15` kept LLVM's licence
  in it makes every run that builds DXMT fetch the licence alone; deleting
  it saves that.
- A new download pinned in `redist.env` that `bundle-wine.sh` or
  `bin/ci/llvm-mingw.sh` keeps in `CACHE_DIR` needs its prefix added to the
  `pins-key.sh` call for the downloads cache in `release.yml`. Sparkle is
  not in that cache; it has its own key.
- A new commit on a branch a pin names, such as the Wine branch, starts no
  run. The next push to `main` that starts a run, the next scheduled run
  or a [test build](#test-builds) builds it and saves the caches;
  otherwise the tag run builds it, from `main`'s caches. A test build
  before the tag gives the tag run current caches.
- GitHub evicts caches no run used for a week, which the scheduled runs
  prevent, and disables the scheduled workflows of a public repository
  after 60 days without activity. Re-enable `release.yml` and
  `brew-cache.yml` in the Actions tab then.

After a run on `main` saves the ccache directory, the Homebrew kegs, the
pinned downloads or the cargo registry, the `prune` job of the workflow
deletes the caches of `main` the new one replaces with
[`prune-caches.sh`](../bin/ci/prune-caches.sh): the other caches of the
same family of keys created before the run started. The families are the
prefixes the build jobs pass to it as outputs.

- Each pruned family keeps one cache, and also one a run at the same time
  saved after this run started, such as `brew-cache.yml` next to
  `release.yml`.
- A cache whose save failed prunes nothing, and a failed prune only warns.
- The `prune` job alone may write actions. The build jobs run third-party
  code (Wine, Mesa, FEX, bottles, crates) and cannot delete caches.
- The other caches are small, and pruning them would make runs on another
  runner image, unrebased pull requests and tags on older commits build
  again; GitHub's eviction removes them.

### Signing identity

`release.yml` signs the loader and the app with the identity of the
[provisioning profile](internals.md#loader-app)'s team, from the secrets of
the GitHub environment `release`, or of `pull-request` on a pull request.
`bin/ci/keychain.sh` imports it into a keychain of its own for the bundle
step and the app's signature, and deletes that keychain at the end of the
job. It has to be the
Developer ID Application certificate of the team that signed the releases
in the field ([updates in the field](#updates-in-the-field)).

- Create the environment `release` and limit its deployments to the tag
  pattern `v*` and the branch `main`. A pull request that edits the
  job's `environment` line to name `release` then gets no secrets.
- Create the environment `pull-request` with the owner as its required
  reviewer, so each pull request run waits for approval. It holds a copy
  of the same two secrets.
- Export the identity: in Keychain Access, under My Certificates, select
  the "Developer ID Application" certificate of the profile's team (one
  the profile lists) with its private key, choose File > Export Items, and
  save it as a `.p12` file with a password.
- Store it in both environments and delete the file:

  ```bash
  base64 -i identity.p12 | gh secret set MACOS_SIGNING_P12 --env release
  gh secret set MACOS_SIGNING_P12_PASSWORD --env release
  base64 -i identity.p12 | gh secret set MACOS_SIGNING_P12 --env pull-request
  gh secret set MACOS_SIGNING_P12_PASSWORD --env pull-request
  rm identity.p12
  ```

  The commands that set the password ask for it.
- Repeat this when the certificate is renewed or the profile is replaced
  with one that lists another certificate.

### Notarization and update keys

A tag run also needs these secrets in the environment `release`, a
[test build](#test-builds) the `NOTARY_` ones, and no other run needs
any:

| Secret | What it holds |
|--------|---------------|
| `NOTARY_API_KEY` | An App Store Connect API key's `.p8` file, base64 |
| `NOTARY_KEY_ID` | That key's ID |
| `NOTARY_ISSUER` | The issuer ID of the account's API keys |
| `SPARKLE_ED_KEY` | Sparkle's private EdDSA key, as `generate_keys -x` exports it |

- Create the API key in App Store Connect, Users and Access,
  Integrations, App Store Connect API, Team Keys, with the Developer role.
  The page shows the issuer ID; the `.p8` file downloads once.
  `codesign-bundle.sh notarize` passes it to `notarytool`.
- Store them, with the exported key outside the checkout, and delete both
  files once the secrets are set:

  ```bash
  base64 -i ~/Downloads/AuthKey_<key id>.p8 | gh secret set NOTARY_API_KEY --env release
  gh secret set NOTARY_KEY_ID --env release
  gh secret set NOTARY_ISSUER --env release
  target/launcher/sparkle/bin/generate_keys -x ~/sparkle-key.txt
  gh secret set SPARKLE_ED_KEY --env release < ~/sparkle-key.txt
  rm ~/Downloads/AuthKey_<key id>.p8 ~/sparkle-key.txt
  ```

- `SPARKLE_ED_KEY` is the key pair the releases in the field were signed
  with, never a new one ([updates in the field](#updates-in-the-field)).
  The tag run refuses a key whose public half is not `SUPublicEDKey`.

## Wine-side contract

The scripts and `compatdb.so` rely on these parts of the
[`arm64-patched`](https://github.com/athei/wine/tree/arm64-patched) branch
of athei/wine.

ntdll dlopens `<ntdll_dir>/compatdb.so` in every process before any PE
code runs, and exports for it:

| Export | What happens with the value |
|--------|-----------------------------|
| `prepend_dll_path` | The Direct3D trees |
| `add_load_order_override` | `dll_overrides` |
| `set_compat_dpi_awareness` | Stored; win32u reads it through `ntdll_get_compat_dpi_awareness` when it first sets the process awareness |
| `set_compat_large_address_aware` | ntdll raises a 32-bit process's address limit after the library returns |
| `set_compat_gcmouse` | Stored; winemac reads it through `ntdll_get_compat_gcmouse` with its settings ([`Rule::gcmouse`][gcmouse]) |
| `set_compat_emulate_modeset` | Stored; win32u reads it through `ntdll_get_compat_emulate_modeset` in `sysparams_init`, after the registry's `EmulateModeset`, and takes it instead when it is set ([`Rule::emulate_modeset`][emulate_modeset]) |
| `set_compat_force_nx` | Stored; after the library returns, ntdll turns no-execute permanently on through the DEP mitigation option when it is 1 ([`Rule::force_nx`][force_nx]) |
| `set_compat_opengl` | Stored; winemac reads it through `ntdll_get_compat_opengl` when the process first uses OpenGL ([`Rule::opengl`][opengl]) |
| `set_compat_capture` | Stored; win32u reads it through `ntdll_get_compat_capture` when it loads the Vulkan loader, and samples the capture chord per present while it is set ([`Rule::vulkan_capture`][vulkan_capture], [`Rule::metal_capture`][metal_capture]) |
| `set_compat_nvext` | Stored; win32u reads it through `ntdll_get_compat_nvext` in `write_gpu_to_registry`, each time the process rebuilds its display devices, and at 1 writes `DriverVersion` `35.0.15.6094` and `ProviderName` `NVIDIA` into each adapter's class key ([DLSS and NVAPI](compatdb.md#dlss-and-nvapi)) |
| `set_compat_linger_at_exit` | Stored; when the process terminates itself, ntdll asks the wineserver with its `linger_at_exit` request whether to keep the unix process until no other user process runs ([linger at exit](compatdb.md#linger-at-exit)) |
| `ntdll_get_unix_file_name` | Not a hook: the unix path of the executable, for the `captures` folder |

On an ntdll without one of them, compatdb.so logs that and skips the
setting; the bundle step checks the `force_nx`, `opengl`,
`emulate_modeset`, `capture`, `linger_at_exit` and `nvext` hooks
([what the bundle step checks](internals.md#what-the-bundle-step-checks)).

- winemac exports `macdrv_functions`, the window, Metal and monitor
  helpers DXMT's `winemetal.so` uses. Its `get_win_data(hwnd)` entry only
  finds windows the calling process created.
- winemac exports `macdrv_create_remote_metal_layer` and
  `macdrv_release_remote_metal_layer`, which `winemetal.so` looks up with
  `dlsym`. For a window of another process, or a child in a toplevel of
  another process, they hand out a `CAMetalLayer` that the toplevel's
  process shows in the window, as winemac does for OpenGL and Vulkan.
- ntdll sets `VK_DRIVER_FILES` ([Vulkan](internals.md#vulkan)) and the
  GStreamer variables ([GStreamer](internals.md#gstreamer)) unless the
  caller chose them; the bundle step checks both.
- `wine.inf` aliases Segoe MDL2 Assets and Segoe Fluent Icons to the
  [icon font](internals.md#icon-font); the bundle step checks both.
- The WMA decoder DMO's stream info and input status calls return `S_OK`;
  `smoke/wmadec.c` checks them.
- vcruntime140 carries msvcp140's version; `smoke/vcruntime.c` checks it.
  A Wine sync that changes msvcp140's version changes "vcruntime140: Add a
  version resource." to match.
- gdi32 exports `D3DKMTSetProcessSchedulingPriorityClass`, which Steam calls
  when it stops a game; `smoke/d3dkmtprio.c` checks it. "win32u: Add
  NtGdiDdDDISetProcessSchedulingPriorityClass stub." is Wine
  [!12800](https://gitlab.winehq.org/wine/wine/-/merge_requests/12800); a
  Wine sync whose base contains it drops the commit.
- ntdll redirects the exports of Valve's steamclient and overlay DLLs to
  `lsteamclient.dll` when that DLL loads through the DLL search path. The
  bundle ships none; `smoke/steamclient.c` checks the redirect with stub
  DLLs.
- The wineserver runs CrossOver's msync and prints the lines the smoke
  test looks for ([runtime](internals.md#runtime)).
- The loader checks for its entitlement and re-execs itself with 4K pages
  ([loader app](internals.md#loader-app)).
- In x86_64 programs, ntdll reads the CPU's counter for
  `NtQueryPerformanceCounter` instead of making a system call. It uses the
  system call when a check at process start finds that the counter and
  macOS's clock differ; `WINEDEBUG=+seh` says which of the two it uses, and
  `smoke/ntdll.c` checks it. It also uses it depending on two fields of
  macOS's commpage, whose addresses are fixed but not documented:

  | Address | xnu's name | System call when |
  |---------|------------|------------------|
  | `0xfffffc091`, a byte | `_COMM_PAGE_CONT_HWCLOCK` | 0: the clock is not the counter, as in a virtual machine |
  | `0xfffffc0a8`, 8 bytes | `_COMM_PAGE_CONT_HW_TIMEBASE` | not 0: the Mac hibernated, which stops the counter |

  With each new major macOS, check in
  `lldb --batch -o "disassemble -n mach_continuous_time" /usr/bin/true`
  that the function still branches on the byte and, when it is not 0, adds
  the 8 bytes to the counter it reads.
- `include/wine/test.h` has `winetest_selected()`, which reads `WT_LIST`,
  `WT_ONLY` and `WT_SKIP` and prints the `wt-list` and `wt-run` lines the
  [conformance runner](internals.md#conformance-runner) reads. The
  graphics tests' sources call it from the blocks
  `conformance wine-macros` generates; `build-wine.sh` checks them
  ([Wine](#wine)).

[gcmouse]: https://mach9.app/compatdb_core/struct.Rule.html#method.gcmouse
[emulate_modeset]: https://mach9.app/compatdb_core/struct.Rule.html#method.emulate_modeset
[force_nx]: https://mach9.app/compatdb_core/struct.Rule.html#method.force_nx
[opengl]: https://mach9.app/compatdb_core/struct.Rule.html#method.opengl
[vulkan_capture]: https://mach9.app/compatdb_core/struct.Rule.html#method.vulkan_capture
[metal_capture]: https://mach9.app/compatdb_core/struct.Rule.html#method.metal_capture

## Upgrade checklist

- A component script stops when a licence text its list names is gone from
  the new tree, `bundle-wine.sh` when a Homebrew keg has none, and
  `rust-licenses.sh` when a crate publishes none. A library a component
  starts to link statically needs its text added to the list and to
  `DIST_LICENSES` in `bundle-wine.sh`; a change to compatdb's crates
  changes `COMPATDB_CRATES` there ([licences](internals.md#licences)).
- A new component the bundle ships under a GNU licence needs a section in
  the source notice: a git source gets its licence texts in its
  `GIT_SOURCES` line in [`sources.sh`](../bin/lib/sources.sh), a new
  GStreamer wrap a line in `NOTICE_WRAPS` in `bundle-wine.sh` and a copy in
  `build-gstreamer.sh`'s dist. A Homebrew keg needs nothing: the bundle
  step names every keg whose licence names a GNU licence, with the patches
  its SBOM lists, and stops when a keg does not name its source.
- Each file in [`licenses/`](../licenses) names its source and version in
  its header. Refresh a file when its source moves. `KEG_PINNED_LICENSES` in
  `bundle-wine.sh` lists the files that belong to a Homebrew keg; the bundle
  step warns when the keg's version differs. The mingw-w64 texts are not
  pinned: they come from llvm-mingw's install (`MINGW_LICENSES` in
  `bundle-wine.sh`), so an llvm-mingw bump needs a change only when the
  preflight no longer finds them.
- `macdrv_functions` is a private contract with no version field. winemac
  asserts the layout of its function table and window data (in
  [`dlls/winemac.drv/window.c`](https://github.com/athei/wine/blob/arm64-patched/dlls/winemac.drv/window.c));
  a mismatch with a newer DXMT is a crash inside DXMT, not an error
  message. Check it on every DXMT bump.
- A builtin only loads if its placeholder exists in the prefix. wineboot
  stamps placeholders for `lib/wine/<arch>-windows`, whose markers cover
  every DLL the trees supply, so a new prefix is complete.
  - A builtin name added later (a development install of mtld3d into
    `lib/wine/d3d9/mtld3d/`, or a mod) needs `wineboot -u` only if the
    name is new. A bundle redeploy wipes `lib/wine`, so reinstall it after
    one.
  - Modules a new bundle adds reach an existing prefix without
    `wineboot -u`: `make install` gives `wine.inf` a new modification
    time, and the first process of every session reinstalls it when that
    time differs from the prefix's `.update-timestamp`. Only a prefix whose
    `.update-timestamp` says `disable` needs `wineboot -u`.

### Wine

Our series on
[`arm64-patched`](https://github.com/athei/wine/tree/arm64-patched)
follows upstream master, not a tag. To move it to a newer master:

1. Rebase onto upstream master without "tests: Make the test functions of
   the graphics tests selectable.": drop it, so no generated file
   conflicts. "include: Add winetest_selected() to run single test
   functions." is rebased like the other commits. Drop the commits
   upstream has merged.
2. In this repository, run
   `cargo run -p conformance -- wine-macros --write <wine-src>`. It
   writes nothing, and the `--check` of `build-wine.sh` stops, while:
   - a `START_TEST` body has a call it cannot place;
   - a `START_TEST` of a `SOURCES` file is neither a unit nor `unlisted`
     in the config (a new upstream unit);
   - the config names a unit, an `unlisted` name, a setup call or a helper
     the sources no longer have.
3. Add, fix or remove that unit's entry in
   [`wine-tests.toml`](../conformance/wine-tests.toml) (its header says
   how), or its name in the executable's `unlisted` when it is not to run,
   and run `--write` again.
4. Commit the result on top of the Wine series with the dropped commit's
   message, and the config change in this repository.
5. Run `build-wine.sh` and a full bundle step: the runner needs the full
   bundle's `lib/wine/tests`.
6. Run all suites with the
   [conformance runner](internals.md#conformance-runner), explain every
   regression, and record all suites.
7. Push Wine, then this repository's config change and baselines:
   `release.yml` checks the tip of the Wine branch with this repository's
   crate, so a run between the two pushes fails.

When the new base moves `WINE_MONO_VERSION` in
`dlls/mscoree/mscoree_private.h`, the bundle step stops in its preflight:
pin that Wine Mono release in [`redist.env`](../pins/redist.env) (its
comment says how) and take
[`licenses/wine-mono.txt`](../licenses/wine-mono.txt) from its source
tarball ([Wine Mono](internals.md#wine-mono)). Rebuild that file from the
new tarball's copies of the files its section headers name, plus any
licence file the new `COPYING` names, and keep its first line's format
(`share/wine/mono/wine-mono-<version> is Wine Mono <version> of`), which
the preflight checks.

### Mesa and the Vulkan loader

Mesa is our fork at the ref in [`mesa-src.ref`](../pins/mesa-src.ref)
([Vulkan](internals.md#vulkan)). It stays on upstream main, not on a
release. To move it to a newer Mesa main:

- Rebase the topic series onto the new upstream main with `git rerere`
  enabled, so a conflict resolved once is resolved again next time.
- Drop the commits upstream has merged, such as those of an upstream merge
  request carried under its original author, and resolve what their
  upstream form changes in the commits on top.
- Check that device-generated commands, transform feedback and sparse
  resources are still advertised without `MESA_KK_EXPERIMENTAL` (in
  `kk_get_device_extensions` and the sparse features of the physical
  device). An upstream change that puts one behind an experimental flag
  turns it off silently; the Vulkan smoke test only notices transform
  feedback.
- Check that the stage 1 targets and options and the stage 2 options in
  [`build-mesa.sh`](../bin/build-mesa.sh), the disabled optional
  dependencies included, still exist under those names. Disable a new
  optional dependency from the stage 2 meson log there too. A program the
  log finds ("Program ... found: YES") must be the native file's, the
  Python environment's or the system's, never Homebrew's.
- `libEGL.1.dylib` and exactly one `libgallium-*.dylib` must still be
  installed, and Zink must still load the Vulkan loader by `@rpath`; the
  script checks both.
- Keep a copy of `MESA_DIST`, rebuild with `build-mesa.sh`, and compare
  `vulkaninfo` for the old and the new driver, each with `VK_DRIVER_FILES`
  naming its own manifest and no `MESA_KK_EXPERIMENTAL`. Extensions,
  features and limits that disappear are a regression to explain before
  the bundle takes the new driver.
- After the bundle step, run the suites that reach Mesa with the
  [conformance runner](internals.md#conformance-runner): those whose
  `expect` in [`wine-tests.toml`](../conformance/wine-tests.toml) sets
  `opengl` or `wined3d`, `vulkan-1`, `d3d12`, and `dxgi`, whose `d3d12:`
  keys run vkd3d-proton on KosmicKrisp. Explain every regression before
  the bundle takes the new driver, and record the suites again once the
  differences are understood.
- Run the [deqp-vk suite](internals.md#deqp-vk-suite) on the new driver,
  `cargo run -p conformance -- deqp-vk run`, with `--vulkan` naming its
  `MESA_DIST` before the bundle step or the bundle after it. A change to a
  KosmicKrisp path a group covers needs that group before and after; an
  issue that needs other cases adds a group to
  [`deqp-vk.toml`](../conformance/deqp-vk.toml). Explain every regression,
  and record the groups again (`deqp-vk record`) once the differences are
  understood.
- Compare the [frame rates](#frame-rates) of the old and the new bundle.
- Push the branch to athei/mesa before building without `MESA_REPO`
  pointing at the local clone; the default builds what the remote has.
- The Vulkan loader and headers are pinned together, from one Vulkan SDK
  release, in [`redist.env`](../pins/redist.env). Bump both tags and
  commits together, and the [validation layers](#vulkan-validation-layers)
  and [GFXReconstruct](#gfxreconstruct) with them.
- A Wine build tree configured without Vulkan has no `SONAME_LIBVULKAN`,
  and one configured before EGL was built has no `SONAME_LIBEGL`;
  `build-wine.sh` stops and asks for `--clean`.

### VK-GL-CTS

VK-GL-CTS, which builds the `deqp-vk` of the
[deqp-vk suite](internals.md#deqp-vk-suite), is pinned by tag and commit
in [`redist.env`](../pins/redist.env).

- Follow the Vulkan CTS release Mesa's CI builds `deqp-vk` from
  (`DEQP_VK_VERSION` in Mesa's `.gitlab-ci/container/build-deqp.sh`), and
  bump tag and commit together.
- Rebuild with `build-vk-gl-cts.sh`, and record every group again
  (`deqp-vk record`) on a driver that did not change since its last
  record, so the differences are the CTS's alone.
- Check that each pattern and `exclude` of
  [`deqp-vk.toml`](../conformance/deqp-vk.toml) still selects what its
  comment says, against the new `mustpass.txt`.

### Vulkan validation layers

Khronos' validation layers, which checks of the bundle step run under
([what the bundle step checks](internals.md#what-the-bundle-step-checks)),
as do the conformance runner's
[`--validation`](internals.md#validation-layers) runs, are pinned by tag
and commit in [`redist.env`](../pins/redist.env), at the SDK release of
the Vulkan loader.

- Bump tag and commit together with the loader's and the headers'.
  `build-vulkan-validation-layers.sh` stops when the Vulkan-Headers of the
  tag's `scripts/known_good.json` are not the pinned ones.
- Rebuild with `build-vulkan-validation-layers.sh` and run a full bundle
  step. A new release can report what the old one did not: explain every
  new validation error before the bundle step takes it.
- Then run the suites and the deqp-vk groups that reach Vulkan with
  `--validation`. A new message is one the new release reports or the old
  one reported under another ID: explain it, file its cause, and name it
  in `validation.txt`; remove the lines the output lists as not seen.
- After a change to Mesa, vkd3d-proton or the Wine Vulkan and OpenGL code,
  run the suites and groups of the routine set it reaches with
  `--validation` besides the plain run
  ([validation layers](internals.md#validation-layers)).

### GFXReconstruct

GFXReconstruct, whose capture layer the bundle carries for
[`vulkan_capture`](internals.md#vulkan-capture), is pinned by tag and
commit in [`redist.env`](../pins/redist.env), at the SDK release of the
Vulkan loader.

- Bump tag and commit together with the loader's and the headers'.
  `build-gfxreconstruct.sh` stops when the tag's Vulkan-Headers submodule
  is not the pinned commit.
- [`gfxreconstruct-macos-exports.patch`](../pins/gfxreconstruct-macos-exports.patch)
  exports `GFXRSetTrimmingState` and `GFXRGetCaptureMode` from the macOS
  layer, which win32u calls. The script stops when the patch no longer
  applies: drop it once the tag exports both itself, which the stage step
  checks, else update it.
- win32u owns the frame count, so the layer's own frame limit
  (`GFXRECON_CAPTURE_TRIGGER_FRAMES`) stays unset: with it, an external
  trigger starts one capture per process until upstream PR
  [#3391](https://github.com/LunarG/gfxreconstruct/pull/3391) is in the tag.
- After a bump, record a capture of a windowed Vulkan program and replay
  it with [`bench/gfxr-replay.sh`](../bench/gfxr-replay.sh), once timed and
  once with `--screenshots`, and check that the images show its frames.
  Run `gfxrecon-convert` and `gfxrecon-extract` from the dist on the same
  capture with the options [Vulkan capture](internals.md#vulkan-capture)
  names, and update that section when one changed.

### FEX

FEX is our fork at the ref in [`fex-src.ref`](../pins/fex-src.ref)
([FEX](internals.md#fex)). It moves from one upstream release tag
(`FEX-YYMM`, or a point release `FEX-YYMM.N`) to the newest one. To move
FEX to a newer tag:

- Rebase our commits onto the new tag with `git rerere` enabled, as for
  Mesa, and drop the ones upstream has merged.
- Only our "DiskCache: Bump version" commit raises `FormatVersion` in
  `FEXCore/Source/Interface/Core/DiskCache.h` and `BinaryCacheVersion` in
  the InstructionCountCI JSON files; all other commits leave them at
  upstream's value. Keep that commit last in the series and set the
  version above both the new upstream value and our previous one, as its
  message describes. New commits that change code generation need no
  bump of their own.
- FEX depends on these parts of Wine's layout and interfaces. Recheck
  them when either side changes:
  - the low reserved area the loader's `__PAGEZERO` gives Wine, and the
    reserved areas Wine grows from it upwards and from its top-down start
    downwards (`alloc_reserved_area` in `dlls/ntdll/unix/virtual.c`);
  - the address requirements of `NtAllocateVirtualMemoryEx` and
    `NtMapViewOfSectionEx`;
  - ntdll's `__wine_syscall_dispatcher` and
    `__wine_unix_call_dispatcher_arm64ec`;
  - the `BTCpuProcessTerm` calls of wow64 and the `ProcessTerm` calls of
    ARM64EC ntdll;
  - the memory syscall wrappers of wow64 and ARM64EC ntdll, which pass
    the syscall locals for the out-params and write them after FEX's
    hooks, where FEX handles a write to a page it write-protected;
  - FEX's `__wine_fix_memory_info` export, which they call after each
    `MemoryBasicInformation` query a process makes of its own memory so
    that a page FEX write-protected reports the guest's protection, and
    once without a query at process start. Either side works without the
    other: a FEX without the export gets no call, and a FEX that got no
    call at start keeps the pages it write-protected writable when the
    guest makes them read-only. On ARM64EC the export also reports FEX's
    own memory as reserved, since FEX decommits parts of it at any time;
  - FEX's `__wine_notify_memory_write` export, which they call around
    `NtWriteVirtualMemory` into the current process, so that the write
    of the wineserver gets through a page FEX write-protected;
  - the flag `PAGE_WINE_TRAP_WRITES` (0x01000000) that FEX adds to the
    protection when it write-protects a page (`include/winternl.h` in
    Wine, `Source/Windows/include/winternl.h` in FEX). For such a page
    the unix side of ntdll writes the data of a read or receive, and lets
    its own stores through, then queues `CrossProcessMemoryWrite` on the
    process's cross-process work list. For a write of another process,
    which the wineserver makes, the writer asks the process with
    `APC_VIRTUAL_WRITE` which pages its program can write, and after the
    write has it queue the same work. Queries and protects of another
    process report the protection the program gave such a page
    (`get_page_trap`), so that a protect back to it leaves the page
    writable. FEX relies on that: a page another process makes read-only is
    read-only for its program. The wow64 and ARM64EC wrappers take the flag
    out of the program's calls. Either side works without the other, but
    then system calls that write into such a page fail, and the page is
    read-only after a patcher in another process puts back the protection
    it found.
    Recheck that every new helper that lets the kernel write guest memory
    goes through `check_write_access` or a buffer of its own, as `read`
    and `recvmsg` lose the data when they fail with `EFAULT`;
  - the cross-process work list, on which Wine queues the allocations,
    frees, protects and instruction cache flushes another process makes
    in this one, the protects around a WriteProcessMemory included. The
    process gives its section to the wineserver, and
    `RtlOpenCrossProcessEmulatorWorkConnection` gets it there for a
    handle with `PROCESS_VM_OPERATION` or `PROCESS_VM_WRITE`
    (`ProcessWineCrossProcessWorkSection`), so every emulated caller
    with the rights Windows asks for the call reaches it. A native
    ARM64 caller queues only the work of kernelbase's
    WriteProcessMemory and FlushInstructionCache. Its allocations, frees
    and protects run in the process they change, whose ntdll queues them
    (`virtual_enter_foreign_call`) when the range has committed pages
    that are executable and not writable, as pages with a write trap
    are: FEX can have compiled code from those. An allocation or protect
    that takes write or execute access away, or adds a guard, is queued
    for executable pages that are writable too. FEX keeps a page in its
    `RWXIntervals` after a store made it lift the trap, and would make
    the page writable again at the next store that faults. A free of
    pages that are all writable is not queued, as ntdll:wow64 checks for
    a native caller. The calls of an emulated
    process on such a range are queued there once more. An unmap by any
    other process queues nothing, as ntdll:wow64 checks. The process
    remembers the last view with such pages (`remember_unmapped_code`),
    and queues its free when `create_view` or a replaced placeholder in
    `map_view` puts something new there, or when the next such view is
    unmapped. Recheck that when Wine gets another way to put memory at an
    address. When the list is full, Wine drops the queued work and asks for
    the heavy flush. FEX then drops all code and asks Wine again about every
    page (`InvalidationTracker::HandleLostWork`), through a handle for the
    pages it may have write-protected: Wine gives such a query the
    protection the program gave a page, also when the handle is for the
    process itself. FEX processes the list when it compiles and on every way from
    native code into x86 code: `enter_jit` in
    `Source/Windows/ARM64EC/Module.S`, which reads the first word of
    `work_list` directly, and in the WOW64 module `BTCpuSimulateImpl`,
    `HandleSyscallImpl` and, when a suspended thread goes on,
    `HandleSuspendInterrupt`. The dispatcher runs a block it finds in the
    lookup cache without a compile, so a new way to the top of its loop
    after which a thread must see such work has to process the list itself.
    A system APC can run in a signal that interrupts x86 code, and no such
    way follows before the program sees its result. `queue_emulator_work`
    then sets the thread's `SuspendDoorbell`, without a suspend, and
    `signal_set_full_context` clears it again. FEX has to keep checking the
    doorbell at every block entry and back-edge, and to process the list
    before the thread goes on. Only the thread's own doorbell is set. One that
    polls for a read of another thread gets the new code once it executes a
    serializing instruction, as on x86: FEX processes the list at CPUID, IRET
    and SERIALIZE, through `SyscallHandler::PreCompile`.
    FEX's declarations of the list and of `CHPEV2_PROCESS_INFO` are in
    `Source/Windows/include/winternl.h`;
  - the Wine class `MemoryWineSharedWrite` (1100) of
    `NtQueryVirtualMemory`, which says whether another mapping can write
    the view at an address of the current process, now or later. Wine sets
    `VPROT_SHARED_WRITE` per view in `virtual_map_section`
    (`dlls/ntdll/unix/virtual.c`) when the section's file is open for
    writing, which the server does for every section without a file. For a
    view of the latter, `get_shared_write` asks the server
    (`is_view_shared_write` in `server/mapping.c`), which answers no once
    the section object is gone and no other view of these pages is left,
    and then clears the flag. FEX asks once per region and keeps the
    answer until the region is unmapped, so a no must never become a yes.
    Recheck that when Wine gets a new way to map a section, to make a
    handle from a view, or to write a view that was not mapped with write
    access, and that `map_view` still tells the server which views
    `map_file_into_view` maps with private pages. FEX's copy of the value is in
    `Source/Windows/include/winternl.h`. FEX checks the code of such a
    view instead of write-protecting it (`InvalidationTracker`), until
    the program flushes the instruction cache on any such view. A Wine
    without the class answers `STATUS_INVALID_INFO_CLASS` and FEX runs
    that code unchecked, so code written through another view runs stale
    again; a renumbered class does the same, or answers another class's
    question;
  - the order of kernelbase's `WriteProcessMemory` into the current
    process: the `NtWriteVirtualMemory`, whose wrapper calls
    `__wine_notify_memory_write` with the written range, then
    `NtFlushInstructionCache` of the same range on the same thread. FEX
    takes a flush of the range it was last notified of as that call's,
    not as the flush of a view's writer. A flush in between, or one of
    another range, would make FEX stop checking every view of a process
    whose writers never flush;
  - the slots of the 64-bit TEB below `WOW64_TLS_MAX_NUMBER` that FEX's
    WOW64 module keeps its state in (`TLS::Slot` in
    `Source/Windows/WOW64/Module.cpp`), which no Wine code may write:
    wow64 uses its `WOW64_TLS_*` slots, and 64-bit ntdll keeps errno in
    `NTDLL_TLS_ERRNO` (`dlls/ntdll/ntdll_misc.h`);
  - the Cpsr bits of an ARM64EC context that carry PF, AF and DF
    (`eflags_to_cpsr` in `dlls/ntdll/unwind.h`), which FEX writes and
    reads in `Source/Windows/ARM64EC/Module.cpp`. The unix side keeps
    them in the contexts it stores and out of the hardware state
    (`cpsr_x64_only_mask` in `dlls/ntdll/unix/unix_private.h`). An
    upstream Wine drops them with `cpsr_user_mask` in
    `NtSetContextThread` on the own thread, which `NtContinue` uses, and
    in `context_to_server`, so x86_64 code loses those flags when its
    context is continued, set or passed to the server.
- `Source/Windows/Common/CRT/ThreadHeaps.c` includes `rpmalloc.c` and uses
  its internals to hand the heap of a terminated thread on. The build stops
  when that file changes. Check then that `heap_t` still has a `finalize`
  field nothing uses, that `heap_release` only moves the heap between the
  lists, that other threads free into a heap without reading its owner for
  anything but themselves, and that FEX calls no function of rpmalloc that
  the file does not wrap. Then update the hash in `CMakeLists.txt`.
- `ContextImpl::IsCodeValidationRead` takes a load followed by a plain
  CRC32 for a full SMC check, which only `DEF_OP(ValidateCode)` emits.
  Check that `git grep -n 'crc32[bhwx](' FEXCore/Source` still finds
  only the lines of that function.
- llvm-mingw can give a local of a `preserve_all` function the stack slot
  its prologue saves a callee-saved register to
  ([llvm/llvm-project#242966](https://github.com/llvm/llvm-project/issues/242966)).
  "FEXCore: Keep locals out of the preserve_all frames of eight F80
  fallbacks" makes the handlers that hit it wrappers without locals
  around a normal-ABI `Impl`. Drop the commit once llvm-mingw has the
  fix. The `x87_callee_saved` case of `smoke/fex.c` fails when a handler
  it calls is hit again, and Step 4d's `check_fex_save_slots` fails when
  any function of the FEX DLLs is. An assertion build of FEX has more such
  handlers and fails the check, so bundles take a release build.
- Push the branch to athei/FEX before building without `FEX_REPO`
  pointing at the local clone; the default builds what the remote has.
- After the bundle step, run all suites with the
  [conformance runner](internals.md#conformance-runner), since every test
  is x86 code FEX runs. Explain every regression before the bundle takes
  the new build, and record the suites again once the differences are
  understood.

### GStreamer

GStreamer, with glib and FFmpeg, is pinned in
[`redist.env`](../pins/redist.env) ([GStreamer](internals.md#gstreamer)).
GStreamer moves from one stable release tag to the newest one; a stable
release has an even minor version. FFmpeg moves on its own, to the newest
`meson-X.Y` release branch of GStreamer's meson port of FFmpeg, not to
the branch the tag's `subprojects/FFmpeg.wrap` names. On a bump of
either:

- Pin branch and commit of the FFmpeg port together. When gst-libav does
  not build against the newest FFmpeg release, take the newest branch it
  builds against.
- Check that every meson option the script sets still exists: the
  monorepo's and each module's `meson.options`, and FFmpeg's
  `meson_options.txt`. The script catches a missing decoder, parser or
  filter and a changed plugin set, but meson accepts an option that
  disappeared from a module silently.
- Disable in the script a new optional dependency the meson log shows
  that auto_features does not turn off, and add to its lists a new decoder
  an existing one builds on (FFmpeg's `configure`, `*_select`).
- A module whose `config.h` names a function of `FLOOR_NEWER_FUNCS` under
  another define than `HAVE_<FUNCTION>` fails the build with the
  availability error; turn that define off as well.
- Rebuild with `build-gstreamer.sh` and run a full bundle step; its smoke
  test creates the elements `winegstreamer` needs and decodes WMA.
- A Wine build tree configured without GStreamer has an empty
  `GSTREAMER_LIBS` in its `Makefile`; `build-wine.sh` stops and asks for
  `--clean`.
- `build-wine.sh` relinks `winegstreamer` whenever the dist's `KEY`
  changes, and the bundle step refuses a `winegstreamer.so` built against
  another dist.

### DXMT and vkd3d-proton

Both are forks at the refs in [`dxmt-src.ref`](../pins/dxmt-src.ref) and
[`vkd3d-proton-src.ref`](../pins/vkd3d-proton-src.ref)
([DXMT](internals.md#dxmt), [vkd3d-proton](internals.md#vkd3d-proton)),
upgraded together when the swapchain interface between them changes.

- DXMT stays on upstream main; vkd3d-proton moves from one release tag
  to the newest one. To move either, rebase our commits onto the new main
  or tag with `git rerere` enabled, as for Mesa, and drop the ones
  upstream has merged.
- DXMT carries its own copy of vkd3d-proton's
  `include/vkd3d_swapchain_factory.idl`, through which its `dxgi.dll`
  presents vkd3d-proton's swapchains. An upstream change to that file has
  to go into DXMT's copy in the same upgrade; neither build notices a
  mismatch, which shows as a crash or a failed swapchain at run time.
- DXMT: check `macdrv_functions` ([upgrade checklist](#upgrade-checklist)),
  that `enable_d3d12` still exists in its `meson.options`, and that the
  LLVM version in [`redist.env`](../pins/redist.env) is still the one
  DXMT's airconv wants.
- vkd3d-proton: check that `build-arm64x.txt`, `build-win64.txt` and the
  `enable_tests` option still exist, that the submodules still build with
  llvm-mingw, and that the DLLs still export what `build-vkd3d-proton.sh`
  checks. A new tool its build runs belongs in
  [`brew-formulae`](../pins/brew-formulae).
- `build-vkd3d-proton.sh` stops when a patch in
  [`vkd3d-proton-patches`](../pins/vkd3d-proton-patches) no longer applies
  to its submodule or the submodule already has the change. Delete a patch
  whose fault upstream has fixed, and make the others again with
  `git format-patch --zero-commit --no-signature` on the submodule's new
  commit. The table in [vkd3d-proton](internals.md#vkd3d-proton) lists them
  with the smoke checks that fail without them.
- Push the branch to athei/dxmt or athei/vkd3d-proton before building
  without `DXMT_REPO` or `VKD3D_PROTON_REPO` pointing at the local clone;
  the default builds what the remote has.
- Run a full bundle step: its smoke test runs the programs in `smoke/`
  that use DXMT ([what the bundle step
  checks](internals.md#what-the-bundle-step-checks)).
- Then run the suites whose `expect` in
  [`wine-tests.toml`](../conformance/wine-tests.toml) names the `dxmt`
  tree with the [conformance runner](internals.md#conformance-runner).
  Explain every regression before the bundle takes the new build, and
  record the suites again once the differences are understood.
- A change to another value of `dxgi` is checked the same way with
  `--dxgi <impl>`, against `conformance/baselines/<impl>/`. For Mullion:
  `cargo run -p conformance -- run --dxgi dxmt-mullion all`, and
  `record --dxgi dxmt-mullion all` once the differences are understood.
  `compare --dxgi dxmt-vkd3d dxmt-mullion` then lists the tests that pass on
  one and not on the other.
- A change to DXMT's DXGI or shared fences also reaches Mullion's D3D12: run
  `run --dxgi dxmt-mullion all` for it too.
- A vkd3d-proton upgrade also moves the
  [vkd3d-proton suite](internals.md#vkd3d-proton-suite): rebuild its
  x86_64 program with `build-vkd3d-proton-tests.sh`, run
  `cargo run -p conformance -- run vkd3d-proton`, and record it again on
  each tree (`record vkd3d-proton`,
  `record --dxgi dxmt-mullion vkd3d-proton`):
  the baselines name the commit of the program, so the new tests need a
  new record.
- Compare the [frame rates](#frame-rates) of the old and the new bundle.

### Mullion

A fork at the ref in [`mullion-src.ref`](../pins/mullion-src.ref)
([Mullion](internals.md#mullion)), branch `macos-patched` of athei/mullion:
an upstream commit of dttdrv/mullion plus our commits.

- To move forward, rebase our commits onto upstream main with
  `git rerere` enabled and drop the ones upstream has merged. Keep each
  general fix a commit of its own that applies to upstream main, so that
  it can go upstream later.
- Check that `enable_d3d12`, `enable_d3d9`, `enable_nvngx` and
  `enable_nvapi` still exist in its `meson.options`, and that `nvngx.dll`
  still has the NGX entry points [`smoke/nvext.c`](../smoke/nvext.c) checks.
- Check which LLVM and Clang its `meson.build` and
  `src/airconv/darwin/meson.build` take. `LLVM23_GIT_*` in
  [`redist.env`](../pins/redist.env) follows `LLVM_VERSION` in its
  `.github/workflows/ci.yml`. A new major version also needs an llvm-mingw
  release with that Clang, in `redist.env` and on every Mac that builds,
  and new names in [`llvm.sh`](../bin/lib/llvm.sh). DXMT's LLVM 15 does not
  move with it.
- Our commit that draws into the windows of another process resolves
  `macdrv_create_remote_metal_layer` from winemac.drv at run time; check it
  against our Wine as for DXMT's `macdrv_functions`.
- `src/dxgi/d3d12_contract.hpp` holds the interfaces between Mullion's
  D3D12 and DXMT's `dxgi.dll` and `d3d11.dll`. Change it in both forks
  together, with a new ID for an interface whose methods change; the bundle
  step refuses two builds with different ones.
- Run a full bundle step, whose smoke test runs the D3D12 programs with
  `dxgi=dxmt-mullion` too, then the conformance suites with
  `--dxgi dxmt-mullion`, and record its baselines again once the differences
  are understood. Rebuild Mullion's own tests for the new commit first
  (`build-mullion-tests.sh`): the
  [Mullion suite](internals.md#mullion-suite) refuses tests of another
  commit than the bundle's Mullion.
- Upstream may pin other shader compilers in `tests/compilers.py`;
  the runner downloads them into `cache/mullion-compilers` on the next
  run.
- Then compare the [frame rates](#frame-rates) of the old and the new bundle.

### Frame rates

[`bench/d3d.sh`](../bench/d3d.sh) runs one program in turns on two sides, `a`
and `b`, and prints per side the average frame rate, the slowest 1 % and the
GPU time per frame. The last column has the median ratio: each round gives one
ratio, `b` divided by `a`. Its header describes the options.

The comparisons are about D3D12, the only API in which `dxmt-vkd3d` and
`dxmt-mullion` differ. Make them at each update of Mullion, vkd3d-proton or
Mesa (KosmicKrisp), and after each change that is meant to make one of them
faster:

| Comparison | Options | Programs |
|------------|---------|----------|
| old bundle against new | `--old <old bundle> --old-prefix <its prefix> --trees <tree>,<tree>`, with `dxmt-mullion` for a Mullion update and `dxmt-vkd3d` for one of vkd3d-proton or Mesa | those of the table below for this tree |
| the two trees of the new bundle | `--trees dxmt-vkd3d,dxmt-mullion` | those that run on both |
| noise | the same tree twice, `--trees <tree>,<tree>`, on the new bundle | each program |

A DXMT update needs the first comparison on `dxmt-vkd3d` with GravityMark's
D3D11, which only checks that D3D11 did not get slower. DXMT's `dxgi.dll`
presents the frames of D3D12 too, so add one D3D12 program when it changed.

Run them on AC power and with no build beside them:

1. `--rounds 6`, or 5 for Black Myth: Wukong, whose starts take about five
   minutes each. Fewer than 5 rounds count for nothing.
2. Make two noise comparisons with as many rounds, each with an `--out` of its
   own, or one for Black Myth: Wukong. The noise is the largest distance of
   their median ratios from 1.
3. When a call's lines show more than two cores for "others", repeat it with
   `--drop` and its rounds.
4. Check that every line has the size of the program's window. `d3d.sh` gives
   no table when the sizes differ.

Judge the average and the slowest 1 % each by its median ratio. The slowest 1 %
has two, the main one from the presents of the frames and one from their times on
the display. When both do not give the same result by this table, there is no
verdict: report both ratios as "bases disagree". `--record` writes that too.

| Median ratio | Result |
|--------------|--------|
| at most 5 % from 1 | no difference that counts |
| more than 5 % from 1, and more than the noise | a difference: the slower tree gets an issue, and so does a new bundle that is slower than the old one |
| more than 5 % from 1, but within the noise | add two rounds to all comparisons, up to 10; then report it as undecided |

Report the first run on each tree apart when its cache was empty.

#### The GPU's performance state

macOS lowers the GPU's clock when the machine gets hot, within the first two or
three runs. `d3d.sh` therefore records the GPU's performance states beside every
run ([`bench/gpu-state.c`](../bench/gpu-state.c)). A run's line has the mean, such
as "state P9.7", and the table the median per side. A higher number is a higher
clock. With vkd3d-proton, a frame of Godot's demo took the GPU of an M5 Max
12.8 ms at P12.1, and 15.4 to 15.6 ms at P8.1 to P8.7.

- Two sides with the same GPU load should have about the same state. When they
  do not, the GPU time per frame does not compare: a faster clock makes it
  shorter.
- A side whose GPU is partly idle stays cooler and gets a higher state. Its GPU
  time then looks better than its frame rate.
- Frame rates of two sessions compare only at the same state. The median ratio
  of one call does not need that, because the runs of a round are neighbours.
- The thermal level that macOS reports is no substitute: at one level the mean
  state was between P8.1 and P10.3.

#### Recording

A comparison of the two trees goes into `bench/results.tsv` once the rule above
asks for no more rounds. Repeat its call with all its rounds and these options:

- `--record <repository>/bench/results.tsv`, with the full path, because the
  programs start in directories of their own
- `--name` and `--api` from the table of programs below
- `--noise` with the `--out` of each noise comparison of `dxmt-vkd3d`

It starts no program and adds one line per tree, with the medians, the Mac, its
macOS and the bundle's commits. Commit the file with the update or the change.
No line is written by hand. One bundle has one comparison per program, Mac and
macOS: to record a longer or a repeated one, first remove the two old lines.
The table of an old bundle against a new one is not recorded: put it into the
pull request.

When a program fails twice on `dxmt-vkd3d`, `dxmt-mullion` is recorded alone:

- `bench/d3d.pl record-alone <table> <name> <api> <rounds> <out> "no result, GPU hang"`
  needs the comparison's directory with all runs of `dxmt-mullion`, at least 5.
  The text says how `dxmt-vkd3d` failed.
- The line of `dxmt-vkd3d` has 0 rounds and that text in place of its average.
  Neither line has a ratio or a noise.

This prints a program's lines with the change from each to the next:

    bench/d3d.pl history bench/results.tsv Godot

- A change counts by the same rule as above, with the larger noise of the two
  lines.
- Lines of two Macs do not compare, the ratios included: the GPU can limit one
  tree and the processor the other.
- After another macOS only the ratios compare, and only while the default
  tree has the same commits: `dxmt`, `mesa` and `vkd3d-proton` for D3D12.

#### Old bundles

Keep the old bundle and its prefix for the comparison, or build it again. The
full commits are in the table: set `MULLION_REF=<commit>` for both
`bin/build-mullion.sh` and `bin/bundle-wine.sh`, and `MESA_REF`, `DXMT_REF`,
`VKD3D_PROTON_REF` and `FEX_REF` the same way for the other forks. To see the
effect of one fork, keep today's Wine and the other forks.

A Mullion commit without `src/dxgi/d3d12_contract.hpp` does not build with
today's scripts: check out the parent of the oldest commit that
`git log -S d3d12_contract.hpp -- bin/build-mullion.sh` names, and build the
bundle there, with `MULLION_REF` and the others set as above. When that file
differs between Mullion and DXMT, the bundle step refuses the pair: take DXMT
back with Mullion.

A bundle without `lib/wine/d3d12/mullion` calls its trees `dxmt` and `mullion`:
compare it with `--trees mullion,dxmt-mullion` or `--trees dxmt,dxmt-vkd3d`. For
D3D12, `--record` writes the new names for it too, so `history` connects the
lines. Its `mullion` also had Mullion's own `dxgi.dll`, so the first line of a
bundle with `dxmt-mullion` shows that change besides the pins'.

Wine's column ends in `-g<short commit>`.
`gh api repos/athei/wine/commits/<short commit> --jq .sha` prints the full one:
fetch it, check it out in `WINE_SRC` and run `bin/build-wine.sh`.

#### Programs

| Program (`--name`) | API (`--api`) | Trees | Where from | Settings |
|---------|-----|-------|------------|----------|
| Black Myth: Wukong Benchmark Tool 1.0.3.14649 (`Black Myth: Wukong Benchmark Tool 1.0.3.14649`) | D3D12 | both | Steam, app 3132990, build 15365379, free; needs Steam and an account whose library has it | `--exe b1-Win64-Shipping.exe --part 142 --skip 4 --seconds 130 --limit 2400`; in the program: 3456x2234 borderless, preset Low, super resolution FSR at 100, and frame generation, ray tracing, vsync and the frame limit off |
| Godot 4.8 with its third-person shooter demo (`Godot 4.8 tps-demo`) | D3D12 | both | godotengine.org, the editor and the export templates; github.com/godotengine/tps-demo at `a82f154` | exported as below: `--seconds 19 -- tps-demo.exe --rendering-driver d3d12 --audio-driver Dummy --windowed --resolution 1600x900` |
| GravityMark 1.89 (`GravityMark 1.89`) | D3D12 | `dxmt-mullion` alone, old bundle against new: it needs feature level 12_1, which `dxmt-vkd3d` does not have | gravitymark.tellusim.com, free for evaluation only | `--skip 25 --seconds 20 --limit 75 -- GravityMark.exe -d3d12 -temporal 1 -width 3840 -height 2160 -fullscreen 0 -vsync 0 -benchmark 1 -count 1 -close 1` |
| GravityMark 1.89 (`GravityMark 1.89`) | D3D11 | `dxmt-vkd3d` alone, old bundle against new, for a DXMT update | as above | as above, with `-d3d11` |

Results compare only between the same files. Another version, or other
settings, is another program: give it a `--name` of its own.

| File | SHA-256 |
|------|---------|
| `Godot_v4.8-stable_win64.exe` | `8c7728414c31641c0ce9411dc0e00f2f06915890d7fbf94e63b6592379ee491c` |
| `windows_release_x86_64.exe` of `Godot_v4.8-stable_export_templates.tpz` | `582330ed96d4981bc408e6db5cf2c46033c5e46c43254f229a6ab1ee1711f9eb` |
| `tps-demo.pck`, the export that was measured | `cf04929b4d74e6358594f2038c5bfb99ce628bfb1849ade3a46c48d1fca3ca4b` |
| `GravityMark_1.89.msi` | `38e32b475cf93eca2085334f7421fc738fb605c5b37f35e90e06d73a54169c8f` |
| `GravityMark.exe` | `a712e4a20dfe45446715810b817c4513c7e22827a00e7c57a65f5483c8789f1c` |

- [`bench/tps-demo.sh`](../bench/tps-demo.sh) exports Godot's demo with the
  release template and the camera run of
  [`tps-demo.gd`](../bench/tps-demo.gd). Godot's own download is the editor,
  built with debug checks ("(DEBUG)" in the window title), so do not measure
  that. Another export is another program with a `--name` of its own, unless
  its `tps-demo.pck` has the checksum above.
- No vsync, upscaler, frame generation or frame limit, and the same
  resolution on both sides. Black Myth: Wukong runs FSR, at the full
  resolution.
- Black Myth: Wukong runs from Steam only, in the installed Mach9.app and its
  prefix. `d3d.sh` therefore gets a stand-in directory as its bundle, which
  depends on the machine and is not in the repository:
  - `bin/wine` is a script. It lets Mach9.app start Steam with the program,
    confirms the benchmark in the program's menu, and closes both at its end.
    For `--part` it prints the times of the first and the last frame from the
    file the program keeps of each benchmark
    (`AppData/Local/Temp/b1/BenchMarkHistory/Tool`).
  - `bin/wineserver` starts the one of the engine in Mach9.app.
  - `lib` is a link to that engine's, which has to be the bundle to measure.
- There is one Mach9.app, so `--old` cannot compare two bundles with Black
  Myth: Wukong. Compare the trees on each bundle and read the change from
  `d3d.pl history`.
- Steam updates Black Myth: Wukong by itself. Compare the build in
  `steamapps/appmanifest_3132990.acf` with the table before a comparison.
- `d3d.sh` prints the slowest 1 % as invalid when the program runs faster
  than the display refreshes. Raise the resolution then.
- A comparison has no slowest 1 % when macOS's list of the shown frames lacks two
  or more frames of a run. The run's line says how many at least. Report the
  average then. `bench/results.tsv` has `invalid` for the ratio and for the own
  slowest 1 % of the tree with such a run. Each run still prints its own.
- A run fails when macOS has no counters for more than 0.5 % of its frames, or of
  its time when its list has no frames there either. The same call makes it
  again.

What they do not cover:

- Godot's demo compiles its shaders before the measured part and streams
  nothing, unlike a large game.
- Black Myth: Wukong is measured at its lowest preset, without ray tracing.
- GravityMark draws one kind of object very often, with few textures.
- No program compares the two trees above feature level 12_0.
- D3D11 has no program besides GravityMark.
- These programs are not part of the conformance suites or of CI, and their
  files do not go into the repository.
- Published GravityMark numbers need this line: Powered by Tellusim: Tellusim
  Software, Inc.

### Rust toolchains

Every workflow in [`.github/workflows`](../.github/workflows) that
builds, tests, lints or formats with cargo installs the toolchains in
[`rust.env`](../pins/rust.env) it uses: `RUST_STABLE` for every cargo
and rustc of the job, through `RUSTUP_TOOLCHAIN`, and `RUST_NIGHTLY` for
rustfmt alone. A new Rust release on a runner image changes nothing. A
local build keeps the toolchain rustup or `PATH` selects, except for
formatting.

Format with [`bin/fmt.sh`](../bin/fmt.sh), which runs the rustfmt of
`RUST_NIGHTLY`, as the fmt check of each workflow does; `--check` checks
instead, and its header gives the arguments. It stops with the rustup
command to run when that toolchain is missing.

To move to newer toolchains:

- Change `RUST_STABLE` to the new stable release, and `RUST_NIGHTLY` to a
  nightly of a date whose rustfmt is wanted.
- Run the lints and tests of every workflow with the new stable
  (`cargo +<stable> clippy --locked --workspace --all-targets -- -D warnings`,
  `cargo +<stable> test --locked --workspace`, and the
  `RUSTDOCFLAGS=-D warnings` rustdoc builds of `compatdb.yml` and
  `conformance.yml`), and `bin/fmt.sh --check` for the new nightly.
- Fix what they report in the same change: a release adds lints to the
  pedantic and nursery groups the workspace denies, and a nightly can
  format differently (`bin/fmt.sh` reformats).
- A workflow that runs cargo needs `pins/rust.env` in its `paths`
  filter, so a bump runs it, and one that checks the formatting also
  needs `bin/fmt.sh`.

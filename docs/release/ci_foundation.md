# Firmware releases and corresponding source

<a id="initial-public-firmware-release"></a>

The companion app checks the [Release catalog](https://updates.foxieproducts.com/fw/manifest.json)
or [Beta catalog](https://updates.foxieproducts.com/fw/manifest_beta.json).
The [Release notes](https://updates.foxieproducts.com/fw/version.md) and
[Beta notes](https://updates.foxieproducts.com/fw/version_beta.md) describe
the firmware available on each channel.

## Rebuild, relink and install

Open the catalog for the channel you use and check its `version`. For 1.0.2
and later, follow `source.url` in that catalog to the notices and download link for
its corresponding source and relinking bundle. For earlier firmware, follow
the source link in the release notes for that version. The update server hosts
each bundle as `firmware_compliance_<sha256>.tar.gz`. The hash in its name
identifies the compressed archive for that firmware image.

The bundle contains the Litch firmware and Litch-Max sources, library notices
and instructions for rebuilding the image. ESP-IDF 6 releases use Arduino-ESP32
4.0.0 and ESP-IDF’s RMT driver. Open `notices/NOTICE.md` in the matching bundle
for its library attributions. Earlier firmware bundles list their versions
of Arduino-ESP32 and NeoPixelBus.

In a Git checkout, Litch-Max is the pinned `lib/litch-max` submodule. Use
`git clone --recurse-submodules` for a fresh checkout, or
`git submodule update --init --recursive` after selecting a revision in an
existing checkout; the [build guide](../../README.md#building-or-repairing-litch)
shows the commands. GitHub's automatic source ZIP omits submodule contents.
The corresponding firmware bundle includes the engine source for the shipped
image; the [companion app source ZIP](README.md#companion-app-source) supplies
the mobile app source and licenses.

Follow the bundle's `README.md` to obtain the exact toolchain, reproduce the
original firmware image or rebuild it with a modified library. See `INSTALL.md`
in the same bundle for the ESP32-S3 ROM-loader procedure, partition layout
and OTA selector. For legacy Arduino-ESP32 2.x releases, the
[relink source manifest](../../tools/release/firmware_relink_sources.json) and
[license manifest](../../tools/release/firmware_license_manifest.json)
identify the sources and notices in that build.

## Publishing firmware from GitHub

The [firmware workflow](../../.github/workflows/firmware_candidate.yml) runs from
`main` in `foxieproducts/litch`. Its `beta` channel serves the app's Beta
catalog and `stable` serves Release. Contributors can build the same source
locally. Publishing requires access to the repository's `firmware-publishing`
environment.

Starting with firmware 1.0.2, the first release in each series uses the bare version in firmware source, release tags and manifests. Each occupies
sequence zero. For example, `1.0.3` and `1.0.3-0` identify the same slot and
the next Beta in that series is `1.0.3-1`. Earlier series keep their existing
spellings. Local retries and stable promotions reuse the candidate's version.
Prepare firmware independently with `tools/release/release_identity.py prepare-firmware`
after reconciling complete release history and the live Beta catalog. On publication,
promotion creates and verifies `fw-beta-<firmware-version>` or `fw-stable-<firmware-version>`
at the firmware build commit for its first publication. When you publish the
same version again, promotion automatically creates a new archive tag named
`fw-<channel>-<firmware-version>-r<run-id>-<attempt>`. The app still shows the
same version. Previous tags, receipts and digest-addressed downloads remain
available. The [app publication instructions](../../app/README.md#publishing-the-companion-app)
cover store versions, build numbers and their separate tags.

The initial 1.0.2 build reads the [launch notes](initial_1.0.2.txt) from its
root commit for both channels. GitHub and the app show the same customer text.
The downloadable notes also include the version line used by older apps.
The update catalogs identify the separate source notice by URL, size and
checksum. For each public release starting with 1.0.2, keep its GitHub release,
tag and successful candidate build run so the verifier can check its archived files.

Starting with 1.0.3, maintain [firmware release notes](firmware_notes.md) in
source. Add each new version at the top, keep earlier sections unchanged, and
retain the complete 1.0.2 launch text. The draft uses this history for both
channels. The current section may be edited in the GitHub draft; earlier
sections must match the latest approved text for each version. Before preparing
a later release, carry any approved draft edits back into source. Version
headings use the exact firmware version. The builder still adds the leading
`Version:` line for older apps, and historical candidates
retain their original notes and verification behavior.

For routine releases, use the [self-service helper](#self-service-beta-and-release-promotion).
It automates the procedure below. Choose one procedure per build.

#### Manual procedure

1. Commit and merge the intended version and build inputs into `main`. For a
   new version, check the live catalogs and the repository's release history.
2. From that checkout, run
   `python3 tools/release/firmware_workflow.py build beta --validation-ref "<public reference to local checks>"`.
   The command runs `./litch release check --firmware` locally. It builds the S3
   image and matching source/relink bundle from the two reviewed Git commits.
   Local checks and CI use the same [native build entry point](../../tools/release/build_native_candidate.sh).
   Docker runs the digest-pinned Linux ESP-IDF 6.1.1 image with Xtensa GCC 15.2.0.
   The native source bundle records which environment produced the binary. An explicitly
   activated local toolchain records the pinned container as its reproduction environment.
   The audit checks the 240 MHz scalar ESP32-S3 profile, shipping Bluetooth
   address, rollback policy, native ELF and partition table. The packager
   then verifies the original inputs and portable relink. Local check output
   stays in a temporary directory. Once the check passes and the commit matches
   GitHub's `main`, the command dispatches the official build and prints its run
   URL. The GitHub run builds and retains the S3 image and its corresponding
   source and relinking bundle. Save the run ID, attempt and receipt SHA-256
   from the summary. GitHub retains this candidate artifact for 14 days. Complete
   any planned channel promotions that use it within that window. Building a
   candidate leaves both app catalogs as they were.
3. Run `prepare-notes` with those identifiers. Edit the current release section
   in the draft on GitHub if needed. Run `prepare-notes` again to get the digest
   of the text you approved.
   Run the [firmware host check](../../.github/workflows/firmware_host_check.yml)
   to verify authenticated access to both catalogs and obtain their current
   digests.
4. For an authorized rollout, run
   `python3 tools/release/firmware_workflow.py promote <inputs.json>`. Supply a
   temporary JSON object with the following string fields.

   | Field | Value |
   | --- | --- |
   | `operation`, `channel` | `promote` and the selected channel, `beta` or `stable` |
   | `source_sha`, `candidate_run_id`, `candidate_run_attempt`, `receipt_sha256` | Identifiers from the successful build |
   | `notes_sha256`, `previous_manifest_sha256` | Approved draft digest and the selected channel's current manifest digest |

   The command reserves the publishing window, checks for active firmware runs,
   and supervises one dispatch. It follows the run ID returned by GitHub, retries
   temporary read failures, and restores the previous publishing setting.
   Promotion checks the retained files, publishes the immutable assets before
   replacing the manifest, and verifies what the companion app can download.
   Promotion binds the candidate receipts to the current Beta and Stable
   catalog digests and rechecks both under the shared publication lock.
   For a correction to an existing version, follow the repeat release
   procedure below.
5. Run `python3 tools/release/firmware_workflow.py verify <inputs.json>` with
   the same inputs to check the active channel delivery, including its catalog
   and compatibility aliases. After a later channel
   promotion, use `verify-archive` to check only the older release's immutable
   firmware, notes and compliance URLs; it does not check current channel health.
   Both operations are read-only. Supply the original source commit, channel,
   run ID, attempt and build receipt digest. They can recover the original
   candidate from the public release's archived build receipt, firmware and
   source history after the Actions artifact expires, and compare its frozen
   final receipt, notes and all GitHub assets. New GitHub build receipts bind
   their run and attempt. Older receipts prove the approved source and build
   digest but cannot distinguish successful executions of that same source;
   successful-run admission remains required. Promotion still requires its
   retained Actions candidate within the 14-day window.
6. After the release tags and delivery are verified, switch to `main` and
   remove finished release and feature branches locally and on GitHub. Check
   each branch tip against `main`, its open pull requests and any active
   worktrees before deleting it.

### Self-service Beta and Release promotion

Start at the repository root on a clean, tested checkout that matches GitHub
`main`, including `lib/litch-max`. Sign in with the GitHub CLI using your
existing publishing account and have the local firmware build environment
ready. Keep credentials out of the validation reference and notes.

**Build, prepare and publish commands preview the action first.** Check the
version, source and channel. To proceed, repeat that command with the entire
`--execute --confirm '…'` suffix it prints. Capture commands read existing
remote state and save it locally. Use the same terminal for the steps below.

#### Build once for Beta

After local checks pass on this commit, start a new temporary folder and
preview the official build.

```sh
run_dir=$(mktemp -d "${TMPDIR:-/tmp}/litch-channel.XXXXXXXX")
python3 tools/release/firmware_channels.py build-beta \
  --validation-ref "local-checks:$(git rev-parse HEAD)" \
  --handoff "$run_dir/candidate.json"
```

You can also give a public Litch Actions run, pull request or issue URL as
the validation reference. When confirmed, this step runs the firmware release
check, verifies the source against GitHub, and starts one official build.
GitHub retains the candidate for 14 days. Complete both promotions within
that window to reuse the exact binary.

#### Publish Beta

Prepare the Beta notes and check the draft in [GitHub Releases](https://github.com/foxieproducts/litch/releases).

```sh
python3 tools/release/firmware_channels.py prepare beta \
  "$run_dir/candidate.json" --handoff "$run_dir/beta.json"
```

After confirming preparation, edit the draft if needed. Capture the reviewed
notes and current Beta catalog, then preview publication.

```sh
python3 tools/release/firmware_channels.py capture-draft beta \
  "$run_dir/candidate.json" --handoff "$run_dir/beta-reviewed.json"
python3 tools/release/firmware_channels.py publish beta "$run_dir/beta-reviewed.json"
```

Confirmation binds the channel, source, run, attempt, build receipt, notes and
previous catalog. Publication checks the live draft and catalog again. If
either changes, review it and capture it again with a new filename.

Check the completed Actions run and compare the [Beta catalog](https://updates.foxieproducts.com/fw/manifest_beta.json)
version and artifact digest with the build. **Stop here for a Beta-only release.**

#### Promote the same Beta build to Release

The `stable` channel serves Release. It has a separate notes history, so
prepare and review its own draft in GitHub Releases.

```sh
python3 tools/release/firmware_channels.py prepare stable \
  "$run_dir/beta-reviewed.json" --handoff "$run_dir/release.json"
```

Once the Release notes are approved, capture the draft and preview promotion.

```sh
python3 tools/release/firmware_channels.py capture-draft stable \
  "$run_dir/beta-reviewed.json" --handoff "$run_dir/release-reviewed.json"
python3 tools/release/firmware_channels.py publish stable "$run_dir/release-reviewed.json"
```

Release verifies the published Beta source, run, attempt and receipt before
using the protected promotion workflow. Check that the [Release catalog](https://updates.foxieproducts.com/fw/manifest.json)
and Beta catalog have the same firmware artifact digest.

#### Republish a corrected build at the same displayed version

Merge the fix on top of the previously published commit. Keep the firmware
version unchanged and use one heading for that version in the release notes.
In a fresh temporary run directory, use the usual commands above to start
one new build of the descendant commit. Prepare and review its Beta draft,
publish it, and verify the live Beta catalog. Then prepare and review the
separate Release draft using that same build receipt. Stable promotion
requires the exact firmware and image digests now live on Beta.

The app does not offer an automatic update when the installed version
matches the catalog. To install the correction, open **Board update**,
select the channel and tap **Reinstall**.

#### Recover an interrupted command

Check Actions before repeating a command. To follow a known run, use
`python3 tools/release/firmware_workflow.py wait <run-id>`. To recover an
existing build, replace the placeholders below with its run ID and attempt.
Use the recovered file in place of `candidate.json`.

```sh
python3 tools/release/firmware_channels.py capture-build <run-id> \
  --attempt <attempt> --handoff "$run_dir/candidate-recovered.json"
```

For an existing draft, use `capture-draft` with a new filename. After an
interrupted publication, check the channel and publishing window before
taking further action. The helper never automatically repeats a dispatch.

### Local firmware build environment

To use an installed [official ESP-IDF environment](../../tools/idf6/README.md#build-from-a-fresh-checkout)
for the local release check, activate it and run
`LITCH_RELEASE_BUILD_ENV=activated ./litch release check --firmware`.
To build offline in that environment, set `LITCH_RELEASE_CACHE` to the
directory containing the hash-pinned source archives. CI always uses Docker.
New Beta and Release candidates carry the same version and channel metadata
used by the companion app. Historical GCC 8 bundles keep their original
instructions and verification path.

If a connection drops during dispatch, inspect Actions for the existing run
before starting another. Use `python3 tools/release/firmware_workflow.py wait <run-id>`
to read its status. If the operator machine loses power, the temporary
`FIRMWARE_PROMOTION_OWNER` variable records the channel, candidate build and
prior switch setting. Check the existing run and its delivery, restore that
setting, then remove the abandoned reservation from `firmware-publishing`.

Restrict the environment to the `main` branch and configure required reviewers
where supported. Set the AWS role, bucket and lock key as masked environment
secrets. Set the region and object prefix as environment variables. The workflow
obtains short-lived AWS credentials through GitHub OIDC.
Live promotion requires `FIRMWARE_PUBLISH_ENABLED=true`. The host check uses a
session restricted to reading the two manifests. For initial IAM setup, run it
with `identity_only` to see the GitHub-issued audience, subject and branch before
requesting AWS credentials. See the
[GitHub environment settings guide](https://docs.github.com/en/actions/how-tos/deploy/configure-and-manage-deployments/manage-environments).

## Official firmware recognition

Firmware checksums, digest-derived asset URLs and per-release proof tables stay
on the update server, not in source, documentation, workflow inputs or logs.
Git source identities and third-party dependency and license hashes serve
separate purposes and remain preserved.

The companion app's lookup uses an image-digest record on the protected update
origin. Only explicit recognition means Official; missing records and network
failures remain Unverified. The app sends no device identifier. Record contents
and digest-derived names stay with the published binaries on the server.

The protected [recognition workflow](../../.github/workflows/firmware_provenance.yml)
accepts only a channel and an optional version. With no version, it reads that
channel's fixed public catalog. It validates the canonical same-origin immutable
firmware URL, downloads the server binary, recomputes its whole-file and appended
image digests, and requires an exact match with the catalog before registering
recognition. There are no local receipt, image, URL or digest inputs and no
per-release seed table. Old Git history and expired Actions artifacts are not
needed for the current shipping image.

For an older version, only retained versions of the selected protected S3
channel catalog can establish publication authority. Reads are restricted to
the two catalog keys, bounded to 256 versions and 32 KiB per catalog. Conflicting
image identities or missing history leave recognition pending. Public binary
availability by itself does not establish that it was published. No historical
recognition is claimed until this authority and the exact server binary pass.

Normal promotion registers only after successful catalog readback, using the
same server-binary validation. Conditional creation and exact readback preserve
existing records and allow retries after interruption, including origins that
return HTTP 403 for missing objects. The workflow uses the existing publication
lock. Its OIDC session can read known catalog history, create recognition
records, and acquire/release the lock; it cannot modify catalogs, notes or
firmware. Actual AWS role permissions and retained history remain deployment
checks. The read-only host check can show the current protected OIDC identity.

Set `FIRMWARE_PUBLISH_ENABLED=false` in the protected environment to stop future
registration and promotion jobs before credential acquisition. This does not
remove valid records or change installed firmware. Pause publishers before a
focused tooling rollback and preserve valid server records. Server registration
and compatible app delivery remain separate gates.

## USB installation and recovery

Use the app for normal firmware updates. To install your own ESP32-S3 build over USB on a V3.3 or V3.31 board, connect a data-capable cable, then run:

```sh
./litch devices
./litch flash s3 --device <usb-serial>
```

Choose the serial reported for that board. The tool asks Litch to save the game and enter the bootloader. If the console is silent or lacks that command, esptool tries its standard reset. That fallback cannot confirm a save. If the board reports that it is busy or saving failed, resolve that first and retry. The tool checks the returning board’s USB identity and reads its chip MAC before writing.

If automatic entry fails, hold P1-X while reconnecting USB, release it, then retry. Factory erase clears saved data. The [factory programming guide](factory_programming.md) covers blank-board setup and the built-in functional test.

# Dependency licenses

This file records the licenses of software used to build or distribute `smlq_sfw`. The project license in the root
[`LICENSE`](../LICENSE) applies only to original `smlq_sfw` code. It does not relicense dependencies.

Versions below follow [`conan/conanfile.py`](../conan/conanfile.py), the pinned TDLib recipe, or the generated Conan
lockfile. Recheck this table when a dependency version or recipe changes.

## Current dependencies

| Dependency | Version | License | Role and obligations |
|---|---:|---|---|
| `aw_tpl` | floating `[*]` | MIT | First-party coroutine and task library. Preserve its MIT notice when redistributing source or bundled copies. |
| `aw_tobus` | floating `[*]` | MIT | First-party event-bus library. Preserve its MIT notice when redistributing source or bundled copies. |
| TDLib | 1.8.71 | BSL-1.0 | Telegram client library. Its Business Source License terms apply to TDLib independently of this project’s MIT license; review the change date, additional use grant, and conversion terms before commercial redistribution. |
| fmt | 12.1.0 | MIT with permissive compiled-object exception | Formatting library. Retain the license and exception text when distributing source or notices. |
| spdlog | 1.17.0 | MIT | Logging library. Preserve the copyright and permission notice. |
| Catch2 | 3.16.1 | Boost Software License 1.0 | Test framework. It is normally a build-time dependency and is not part of the runtime image; retain its license when distributing the test dependency. |
| nlohmann-json | 3.12.0 | MIT | JSON library. Preserve the copyright and permission notice. |
| prometheus-cpp | 1.3.0 | MIT | Metrics library. Preserve the copyright and permission notice. |
| ctre | 3.11.0 | Apache-2.0 | Compile-time regular-expression library. Preserve its Apache license and any required NOTICE text when distributing it. |
| zlib | 1.3.1 | Zlib | TDLib/other transitive compression dependency. Preserve the zlib notice and do not misrepresent the origin of modified versions. |
| SQLite | 3.49.1 | Public domain (Unlicense) | The conversation database behind `core::IMemoryStore` (`infra/storage`). It holds the bot's own data in clear text — messages, facts, notes, and the metadata and the excerpt of a fetched web document, never a raw page ([MEMORY § Schema](MEMORY.md#schema)). A separate copy from TDLib's own: its bundled SQLite is built with the `tdsqlite3_` symbol prefix, so the two never collide at link time. Preserve the SQLite blessing/notice in source or distribution documentation. |
| libcurl | 8.23.0 | curl (MIT-style) | The one HTTP transport (`infra/http`), behind `core::llm::ILLMClient` (`infra/llm`), `core::media::ITranscriber` (`infra/speech`), `core::image::IImageGenerator` (`infra/comfy`) and `core::IMcpClient` (`infra/mcp`). Every other protocol is compiled out through the recipe's `with_*` options — on the autotools builds, which is every Linux preset and the release binary; the recipe's CMake path (`msvc-debug`) ignores those options, so a Windows binary carries the full protocol set. Preserve the copyright notice and permission statement. |
| OpenSSL | 3.3.2 | Apache-2.0 | TLS dependency (TDLib and libcurl). Pinned as a direct requirement so libcurl's `openssl/[>=3 <4]` range resolves to the one copy TDLib links. Preserve the Apache license and any upstream NOTICE material in redistributed binaries or source bundles. |
| civetweb | 1.16 | MIT | The HTTP server behind `/metrics`, `/health` and `/ready` (`infra/telemetry`). A direct requirement at the version `prometheus-cpp`'s pull component ranges: that component brought it into the closure already, so the lock is unchanged, but a telemetry TU names its types itself. Preserve its MIT notice. |
| libopus | 1.6.1 (ConanCenter recipe `opus`) | BSD-3-Clause | The Opus encoder behind `core::media::ITTSClient` (`infra/speech`): a voice note's PCM becomes 20 ms packets with it, in process, so the release binary needs no external encoder. Linked statically; preserve the Xiph.Org copyright notice, the conditions and the disclaimer, and do not use the names of the Foundation or its contributors to endorse anything ([LLM § Speech](LLM.md#speech-the-synthesizer)). |
| libogg | 1.3.5 (ConanCenter recipe `ogg`) | BSD-3-Clause | The OGG container the same client wraps the Opus packets in (RFC 7845). Linked statically; the same three obligations as libopus's, for the Xiph.org Foundation. |
| CMake | 4.5.1 | BSD-3-Clause | Conan build requirement, not a runtime dependency. Its license applies to the build tool, not to `smlq_sfw` binaries. |
| libcurl's build toolchain: libtool 2.4.7, automake 1.16.5, autoconf 2.71, m4 1.4.19, gnu-config cci.20210814, pkgconf 2.5.1, meson 1.12.1, ninja 1.13.2 | as the lock pins | GPL-2.0-or-later / GPL-3.0 (the GNU four), ISC (pkgconf), Apache-2.0 (meson, ninja) | Conan `build_requires` of libcurl's recipe, which builds it with `configure` on every non-MSVC platform and offers no CMake switch ([§ What is pinned, and what floats](#what-is-pinned-and-what-floats)). Build-time only, downloaded prebuilt, never linked into `smlq_sfw` — the same class as the compiler, so the GPL ones impose nothing on the binary. The Ninja this project builds with is the system's, not this one. |

The exact dependency graph can include additional transitive packages selected by Conan. Treat the generated lockfile as
the authoritative version inventory and check each newly introduced package before release.

`infra/mcp` adds no Conan requirement: it uses `nlohmann_json` and `fmt`, already in the closure, `libcurl`
through `infra/http`, and the `platform` leaf already in the tree for its stdio child process — no third-party spawn
library is involved.

## What is pinned, and what floats

`conan/conan.lock` pins every ConanCenter recipe of the closure, transitive ones included. `openssl` and `zlib` are
direct requirements at the versions `recipes/tdlib` pins, because `libcurl`'s recipe ranges them: an unlocked resolve
would otherwise pick the newest a range allows and link a second OpenSSL beside TDLib's. The two targets that touch it
seed Conan differently, and that is the point. `make ci-lock-check` — which CI's lint job runs on every pull request and
push — resolves the graph **against the committed lock** (`--lockfile`, `--lockfile-partial`, `--lockfile-clean`, never
`--update`) and fails while the regenerated closure and the lock disagree on any recipe's `name/version`, the identity
the two must share (package ids, recipe revisions and timestamps are per configuration, so one lock serves every
preset). A ConanCenter range therefore resolves in CI to the version it was locked at, not to the newest release
(`openssl/3.6.5` against a locked `3.3.2`); only a `conanfile.py` that disagrees with the lock is drift.
`make local-lock PRESET=gcc-15-debug` is the explicit refresh: it resolves the graph unlocked with Conan `--update` and
writes the lock. The one blind spot is structural: a direct requirement added or removed while another package still
provides it (`civetweb` through `prometheus-cpp`, `fmt` through `spdlog`, `openssl` through `tdlib`) leaves the closure
— and so the lock — unchanged, and is not reported. The first-party recipes are deliberately **not** in the lock:

| Recipes | Policy | Why |
|---|---|---|
| ConanCenter (`fmt`, `spdlog`, …) | Locked; `ci-lock-check` fails the PR on drift. The Monday refresh opens the bump as a PR that has already built and tested against the new lock (`.github/workflows/on_schedule__lock_refresh.yml`) | Owned upstream; a new release is a deliberate act recorded in the lock |
| `aw_tpl`, `aw_tobus` | Float on the sibling's default branch; `make local-update-deps` pulls, `make install` logs the commit it packaged. Built instrumented under the sanitizer presets through their `sanitizer` option ([DEVELOPMENT § Warnings and sanitizers](DEVELOPMENT.md#warnings-and-sanitizers)) | Written alongside this project and changed with it, so a paired change is the normal case, not an incident. A version pin could not be reproducible: the version comes from a `VERSION` file that dozens of commits share, so only a git SHA identifies the code, and a SHA pin is exactly the paired-commit ceremony. A lock entry would be worse than no pin — a new sibling commit under the same `VERSION` fails `conan install` on a package id the lock no longer matches, and a `VERSION` bump is overridden by the stale lock. `make install` therefore records (`tpl=<commit> tobus=<commit>`, `--dirty` if uncommitted) instead of pinning: a release is rebuilt from the commit its build log names. |
| `tdlib` | Pinned by the commit and `sha256` in `conan/recipes/tdlib/conanfile.py`; not in the lock. A monthly job reports how far the pin is behind upstream as one `deps` issue that closes itself when the pin catches up (`.github/workflows/on_schedule__tdlib_pin.yml`) | The recipe is the pin — it fetches one archive by hash. A lock entry would only repeat the version and break the first `tdlib` source change. The bump stays manual: a new TDLib is a source change `channel_tg`'s tests accept, never something the report applies |
| GitHub Actions (`actions/checkout`, `docker/*`) | Pinned by commit SHA with the release it names in a comment; the same SHA in every workflow | The SHA is the only immutable reference a tag cannot be moved under; the comment is what a reader compares against the releases page. Bump: Dependabot opens a weekly PR that re-resolves the tag, edits every workflow and keeps the trailing comment honest, and CI verifies it like any other change; a release that has to be taken early is resolved by hand (`git ls-remote https://github.com/<owner>/<repo> <tag>`) and edited into every workflow. The comment-after-SHA rule is unchanged — Dependabot writes the same `# vX.Y.Z`. |
| Reusable workflows and the deploy action (`ai-warevo/.github/...@main`) | Float on `main` by owner decision. A recorded exception, not drift: an audit that flags `@main` on a first-party reusable has this row as the answer | The same reasoning as the first-party recipes: they are written alongside this repository and changed with it, so a SHA pin would be a paired-commit ceremony with nothing gained — and the shared `main` *is* the pipeline, so pinning it would test a different workflow from the one the next push runs. The bound is the grant, not the ref: a called workflow can only narrow the calling job's permissions, so a commit on the shared `main` cannot reach a token this repository did not already give that job. Dependabot's `github-actions` entry re-resolves SHA-pinned third-party actions and leaves a branch ref alone, so nothing bumps these and nothing needs to. |
| CI images (`ghcr.io/ai-warevo/smlq_sfw/ci-cpp23:<variant>`, the organisation's `ghcr.io/ai-warevo/ci-cpp23:<variant>` underneath) | Mutable tags, by owner decision; the `ubuntu:26.04` layer inside `docker/Dockerfile` and `docker/Dockerfile.prod` is pinned by index digest, and so is the buildkit frontend (`# syntax=docker/dockerfile:1.7@sha256:…`, one digest in all five Dockerfiles) | `on_push__main_docker` rebuilds the project image whenever the Makefile or its `mk/` modules, `scripts/`, `conan/` or `docker/` change on `main`, so a digest pin would be stale after the next such push and need a second commit to bump. The organisation's image is rebuilt with its template for the same reason. The two digest pins are the exception and move by hand: the bump command sits above each pinned line. |

The dev-only GPU swap adds `llama-swap` release v283, verified by `sha256:e67806018b771a6a56fd13513442d235ffc0c50bc05e85c61f1ddb2f6298ecaa`, and two images built from the pinned `docker:27-cli` and `python:3.12-slim` digests. `llama-swap` is MIT; the images are not part of the release binary or the production Compose graph. The `comfyui` profile runs the community image `yanwk/comfyui-boot:cu126-slim-20261215` (ComfyUI-Docker, MulanPubL-2.0; the bundled ComfyUI is GPL-3.0), pinned by index digest `sha256:256855af26055f93d82568101d75691d4908b30c5707e8267cdd47c68e4faf20`. It is a separate service, never linked into the bot, and carries its own Python dependencies under their licenses.

`make deps` applies the lock with `--lockfile-partial`, which has to stay: the strict mode refuses every requirement the
lock does not list, so with first-party recipes left out nothing would install. What the partial lock enforces, measured
on this tree: version **ranges** resolve to the locked version, and an exact version that conflicts with a **locked
transitive** entry is refused (`fmt/12.2.0` against `fmt/12.1.0`, which `spdlog` also requires). What it does not: a
**direct-only** recipe whose exact version moved in `conanfile.py` (`ctre`), or a newly added requirement, installs
silently. That gap is why `ci-lock-check` compares the two files rather than trusting `conan install`. The pinning rule
([Development § Conan and lockfiles](DEVELOPMENT.md#conan-and-lockfiles) — Dependencies, Compose and CI) is read as
covering third-party artifacts; the first-party siblings are exempt by owner decision, for the reasons above.

**Why the lock carries autotools.** `make local-lock` grew eight `build_requires` the day `libcurl` arrived (`libtool`,
`automake`, `autoconf`, `m4`, `gnu-config`, `pkgconf`, `meson`, `ninja`). They are libcurl's build toolchain, not ours:
ConanCenter's recipe builds libcurl with `configure` everywhere except MSVC, and its `build_requirements` pull `libtool`
(which brings `automake` → `autoconf` → `m4`, plus `gnu-config`) and `pkgconf` (whose own recipe is built with `meson`,
which requires `ninja`). The recipe has no option to choose CMake — `libcurl/*:use_cmake=True` is silently ignored and
the closure comes out unchanged (verified with `conan lock create`), so the way to drop them would be a vendored recipe
with a CMake build, re-applied at every libcurl bump; declined. They are build-time only: Conan downloads them prebuilt,
they never link into `smlq_sfw`, and the Ninja our build runs is the system's (`ninja-build`), not this one. One
consequence worth knowing: the recipe's CMake path — the `msvc-debug` build — maps none of the `with_*` protocol
options, so "HTTP-only" holds for the Linux autotools builds (the release binary) and not for Windows.

**The same rule for the pipeline itself.** Every workflow calls the three reusable workflows with the same inputs, so a
pull request builds, lints, tests and sanitises exactly what `main` and a release do — `docker_image_prefix` included,
because the reusable's default is the organisation's image, which carries neither the lint tools nor the first-party
Conan packages, and a PR run there would fail on the image rather than on the change. Third-party actions are pinned by
SHA (table above). Permissions are the ceiling a called workflow can only narrow, so `contents: write` stays at the top
of the main and release workflows for the coverage deploy and the publish job; `packages: write` is granted to the two
jobs that push to GHCR and nowhere else. Release images carry **no provenance and no SBOM attestations**, on purpose:
each is a second manifest per tag in GHCR and in every local pull, for an image whose content is the release binary the
same job downloaded from the build's artifact. `latest` moves with every release; the version tag is the immutable one,
and `docker/compose.yml` pins it. The production image itself — no `TZ`, the shared libraries it installs by name, the
entrypoint check before a push — is
[DOCKER § Development and production Compose](DOCKER.md#development-and-production-compose).

## License policy

MIT is suitable for original `smlq_sfw` code because it is permissive and compatible with the permissive dependencies
used here. It does not override TDLib’s BSL-1.0, Catch2’s Boost Software License terms, OpenSSL’s Apache-2.0 terms,
libcurl’s distinct curl license, or any other dependency license.

When adding a dependency:

1. record its SPDX identifier or authoritative license name and version here;
2. inspect the full dependency closure, including optional TLS, compression, and database components;
3. confirm whether source notices or a `NOTICE` file must ship with the binary distribution;
4. update Conan and the lockfile together;
5. check whether the dependency changes the project’s redistribution or commercial-use constraints.

## Upstream references

- [TDLib license](https://github.com/tdlib/td/blob/master/LICENSE_1_0.txt)
- [curl license](https://curl.se/docs/copyright.html)
- [SQLite copyright and public-domain dedication](https://www.sqlite.org/copyright.html)
- [fmt license](https://github.com/fmtlib/fmt/blob/12.1.0/LICENSE)
- [spdlog license](https://github.com/gabime/spdlog/blob/v1.x/LICENSE)
- [nlohmann-json license](https://github.com/nlohmann/json/blob/v3.12.0/LICENSE.MIT)
- [prometheus-cpp license](https://github.com/jupp0r/prometheus-cpp/blob/v1.3.0/LICENSE)
- [Catch2 license](https://github.com/catchorg/Catch2/blob/devel/LICENSE.txt)
- [libopus license](https://github.com/xiph/opus/blob/v1.6.1/COPYING)
- [libogg license](https://github.com/xiph/ogg/blob/v1.3.5/COPYING)

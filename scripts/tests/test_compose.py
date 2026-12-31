"""Regression checks for scripts/compose.py and the Compose targets of the Makefile: the argv they assemble, the
verdicts `check` reaches, the one rule of the scenario files a render cannot see, and the Makefile against make's
own database.

Docker is replaced: `run` gets a fake `subprocess.run` that records the command, `check` a patched `render` that
answers a scripted model. Every case asserts on what the script did — the exact `docker compose` vector, the exit
code, the diagnostics — never on a copy of its logic.
"""

import contextlib
import importlib.util
import io
import os
import re
import shlex
import subprocess
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path
from unittest.mock import patch

SCRIPT = Path(__file__).parents[1] / "compose.py"
SPEC = importlib.util.spec_from_file_location("compose", SCRIPT)
compose = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(compose)

PINNED = {
    "smlq_sfw": "ghcr.io/ai-warevo/smlq_sfw:1.0.0",
    "llama-server-cpu": "ghcr.io/ggml-org/llama.cpp:server-v1.1.1",
    "llama-server-gpu": "ghcr.io/ggml-org/llama.cpp:server-cuda-v1.1.1",
    "comfyui": "yanwk/comfyui-boot:cu126-slim-20261215@sha256:256855af26055f93d82568101d75691d4908b30c5707e8267cdd47c68e4faf20",
    "tts": "rhasspy/wyoming-piper:2.5.5",
    "prometheus": "prom/prometheus:v3.16.0",
    "grafana": "grafana/grafana:13.3.2",
    "http-mock": "wiremock/wiremock:3.13.2",
    "llama-embed-cpu": "ghcr.io/ggml-org/llama.cpp:server-v1.1.1",
    "llama-embed-gpu": "ghcr.io/ggml-org/llama.cpp:server-cuda-v1.1.1",
    "llama-rerank-cpu": "ghcr.io/ggml-org/llama.cpp:server-v1.1.1",
    "llama-rerank-gpu": "ghcr.io/ggml-org/llama.cpp:server-cuda-v1.1.1",
    "llama-swap": "smlq_llama_swap:dev",
    "gpu-gate": "smlq_gpu_gate:dev",
}
ROOT_ARG = f"--project-directory={compose.ROOT}"


def model(depends_on: dict | None = None, images: dict | None = None, include_mock: bool = True) -> dict:
    """A rendered model shaped like the real one (every profile on, so every service is listed): every service
    pinned, the bot's depends_on as Compose normalises it — a condition plus the `required: true` it fills in."""
    sources = images or PINNED
    services = {name: {"image": image, "healthcheck": {"test": ["CMD", "true"]}}
                for name, image in sources.items() if include_mock or name != compose.MOCK}
    services[compose.BOT] = {"image": sources[compose.BOT], "healthcheck": {"test": ["CMD", "true"]}}
    if depends_on:
        services[compose.BOT]["depends_on"] = {name: {"condition": cond, "required": True} for name, cond in depends_on.items()}
    return {"services": services}


def files(*names: str) -> list[str]:
    """The -f arguments for a list of files under docker/, as compose.py emits them."""
    argv: list[str] = []
    for name in names:
        argv += ["-f", f"docker/{name}"]
    return argv


class ArgvTests(unittest.TestCase):
    def test_base_graph_is_the_bot_alone_under_no_profile(self) -> None:
        argv = compose.compose_argv("base", "", "", False, profiles_all=False, rest=["up", "-d"])
        self.assertEqual(argv, ["docker", "compose", ROOT_ARG, *files("compose.yml"), "--profile", "", "up", "-d"])

    def test_each_scenario_adds_exactly_its_files_after_the_base(self) -> None:
        prefix = ["docker", "compose", ROOT_ARG]
        for scenario, mock, names in (("local", False, ["compose.local.yml"]), ("prod", False, ["compose.prod.yml"]),
                                      ("local", True, ["compose.local.yml", "compose.local-wiremock.yml",
                                                       "profiles/mock.yml"])):
            with self.subTest(scenario=scenario, mock=mock):
                self.assertEqual(compose.compose_argv(scenario, "", "", mock, False, ["config"]),
                                 prefix + files("compose.yml", *names) + ["--profile", "integration" if mock else "", "config"])

    def test_the_server_choices_add_their_fragments_one_file_and_one_profile_per_service(self) -> None:
        """The fragments come after every scenario file: a later -f merges into an earlier one, so the bot's
        depends_on is exactly the servers the variables name — the three model servers, ComfyUI, which the image
        generator calls wherever they run, and Piper, which the speech client calls — whatever the scenario put
        under it."""
        self.assertEqual(compose.compose_argv("prod", "cpu", "gpu", False, profiles_all=False, rest=["config"]),
                         ["docker", "compose", ROOT_ARG,
                          *files("compose.yml", "compose.prod.yml", "profiles/brain-cpu.yml", "profiles/embed-gpu.yml",
                                 "profiles/rerank-gpu.yml", "profiles/comfy.yml", "profiles/tts.yml"),
                          "--profile", "brain-cpu", "--profile", "embed-gpu", "--profile", "rerank-gpu",
                          "--profile", "comfyui", "--profile", "tts", "config"])
        argv = compose.compose_argv("local", "gpu", "cpu", False, profiles_all=False, rest=["up", "-d"])
        self.assertEqual(argv[-12:], ["--profile", "brain-gpu", "--profile", "embed-cpu", "--profile", "rerank-cpu",
                                      "--profile", "comfyui", "--profile", "tts", "up", "-d"])

    def test_mock_is_bound_to_the_local_scenario(self) -> None:
        """--mock selects the local-wiremock files; base and prod refuse it before docker is called, so the double
        never reaches a graph it does not belong to."""
        argv = compose.compose_argv("local", "", "", True, profiles_all=False, rest=["up", "-d"])
        self.assertIn("docker/profiles/mock.yml", argv)
        self.assertNotIn("docker/profiles/comfy.yml", argv)  # the double's run waits for no image server
        self.assertNotIn("docker/profiles/tts.yml", argv)   # nor for a speech server
        self.assertEqual(argv[-4:], ["--profile", "integration", "up", "-d"])
        for scenario in ("base", "prod"):
            with self.subTest(scenario=scenario), contextlib.redirect_stderr(io.StringIO()) as err, \
                    self.assertRaises(SystemExit) as exit:
                compose.compose_argv(scenario, "", "", True, profiles_all=False, rest=["up", "-d"])
            self.assertEqual(exit.exception.code, 2)
            self.assertIn("--mock is local only", err.getvalue())

    def test_the_wiremock_files_need_the_mock_flag(self) -> None:
        with contextlib.redirect_stderr(io.StringIO()) as err, self.assertRaises(SystemExit) as exit:
            compose.compose_argv("local-wiremock", "", "", False, profiles_all=False, rest=["up", "-d"])
        self.assertEqual(exit.exception.code, 2)
        self.assertIn("pass --mock", err.getvalue())

    def test_profiles_all_covers_every_service_for_down_and_logs(self) -> None:
        argv = compose.compose_argv("local", "", "", False, profiles_all=True, rest=["down"])
        self.assertEqual(argv[-3:], ["--profile", "*", "down"])

    def test_obs_adds_its_profile_beside_the_bot_servers(self) -> None:
        """Each service group is its own --profile flag: Compose's --profile takes one value, and a profile named
        twice would start nothing new while the flag for the other group is missing."""
        self.assertEqual(compose.compose_argv("prod", "", "", False, profiles_all=False, rest=["up", "-d"], obs=True)[-4:],
                         ["--profile", "observability", "up", "-d"])
        self.assertEqual(compose.compose_argv("prod", "cpu", "gpu", False, profiles_all=False, rest=["up", "-d"], obs=True)[-14:],
                         ["--profile", "brain-cpu", "--profile", "embed-gpu", "--profile", "rerank-gpu",
                          "--profile", "comfyui", "--profile", "tts", "--profile", "observability", "up", "-d"])
        # '*' already covers the observability services; a second flag would be redundant.
        self.assertEqual(compose.compose_argv("prod", "", "", False, profiles_all=True, rest=["down"], obs=True)[-3:],
                         ["--profile", "*", "down"])


    def test_swap_selects_the_dev_broker_and_gate_without_the_server_profiles(self) -> None:
        argv = compose.compose_argv("local", "", "", False, False, ["up", "-d"], swap=True)
        self.assertEqual(argv[-10:], ["--profile", "swap", "--profile", "embed-cpu", "--profile", "rerank-cpu",
                                      "--profile", "tts", "up", "-d"])
        self.assertIn("docker/profiles/embed-cpu.yml", argv)
        self.assertIn("docker/profiles/rerank-cpu.yml", argv)
        self.assertIn("docker/profiles/tts.yml", argv)
        self.assertNotIn("docker/profiles/brain-gpu.yml", argv)
        self.assertNotIn("docker/profiles/comfy.yml", argv)

    def test_swap_is_local_only(self) -> None:
        for scenario in ("prod", "base"):
            with self.subTest(scenario=scenario), self.assertRaises(SystemExit):
                compose.compose_argv(scenario, "", "", False, False, ["up"], swap=True)


class ChoiceTests(unittest.TestCase):
    def test_an_unknown_device_exits_2_before_docker_runs(self) -> None:
        for flag, name in (("--brain=tpu", "COMPOSE_LLM_BRAIN"), ("--embed=tpu", "COMPOSE_LLM_EMBED")):
            with self.subTest(flag=flag), patch.object(compose.sys, "argv", ["compose.py", "run", flag, "--brain=cpu" if name == "COMPOSE_LLM_EMBED" else "--embed=cpu", "up", "-d"]), \
                    patch.object(compose.subprocess, "run") as docker, contextlib.redirect_stderr(io.StringIO()) as err, \
                    self.assertRaises(SystemExit) as exit:
                compose.main()
            self.assertEqual(exit.exception.code, 2)
            self.assertIn(f"{name}='tpu'", err.getvalue())
            docker.assert_not_called()

    def test_empty_and_known_values_pass(self) -> None:
        self.assertEqual(compose.choice("", compose.LLM_CHOICES, "COMPOSE_LLM_BRAIN"), "")
        self.assertEqual(compose.choice("gpu", compose.LLM_CHOICES, "COMPOSE_LLM_EMBED"), "gpu")

    def test_a_mock_run_refuses_the_model_choices_and_a_model_run_needs_both(self) -> None:
        for argv, message in ((
                ["compose.py", "run", "--mock", "--brain=cpu", "up", "-d"], "--mock runs no model server"),
                (["compose.py", "run", "--brain=cpu", "up", "-d"], "both COMPOSE_LLM_BRAIN and COMPOSE_LLM_EMBED")):
            with self.subTest(argv=argv), patch.object(compose.sys, "argv", argv), \
                    patch.object(compose.subprocess, "run") as docker, contextlib.redirect_stderr(io.StringIO()) as err:
                self.assertEqual(compose.main(), 2)
            self.assertIn(message, err.getvalue())
            docker.assert_not_called()


class RunTests(unittest.TestCase):
    def test_run_passes_the_vector_through_and_returns_docker_status(self) -> None:
        recorded: list[list[str]] = []

        def fake_run(argv: list[str], cwd=None):
            recorded.append(argv)
            return Namespace(returncode=3)

        with patch.object(compose.subprocess, "run", fake_run):
            code = compose.run(Namespace(scenario="prod", brain="gpu", embed="gpu", mock=False, profiles_all=False, obs=False),
                               ["logs", "-f"])
        self.assertEqual(code, 3)
        self.assertEqual(recorded[0][2], ROOT_ARG)
        self.assertEqual(recorded[0][-12:], ["--profile", "brain-gpu", "--profile", "embed-gpu", "--profile",
                                             "rerank-gpu", "--profile", "comfyui", "--profile", "tts", "logs", "-f"])

    def test_run_passes_obs_through_as_the_profile_flag(self) -> None:
        recorded: list[list[str]] = []
        with patch.object(compose.subprocess, "run", lambda argv, cwd=None: recorded.append(argv) or Namespace(returncode=0)):
            compose.run(Namespace(scenario="prod", brain="", embed="", mock=False, profiles_all=False, obs=True), ["up", "-d"])
        self.assertEqual(recorded[0][-4:], ["--profile", "observability", "up", "-d"])

    def test_composes_own_flags_reach_compose_verbatim(self) -> None:
        """`up -d` and `exec … bash` carry docker compose's flags; argparse must not read or reject them."""
        argv = ["compose.py", "run", "--brain=cpu", "--embed=cpu", "up", "-d", "--remove-orphans"]
        with patch.object(compose.sys, "argv", argv), patch.object(compose.sys, "exit") as exit_, \
                patch.object(compose.subprocess, "run", return_value=Namespace(returncode=0)) as run_:
            self.assertEqual(compose.main(), 0)
        exit_.assert_not_called()
        self.assertEqual(run_.call_args.args[0][-13:],
                         ["--profile", "brain-cpu", "--profile", "embed-cpu", "--profile", "rerank-cpu",
                          "--profile", "comfyui", "--profile", "tts", "up", "-d", "--remove-orphans"])

    def test_main_reads_its_own_flags_before_the_subcommand(self) -> None:
        """The Makefile passes --obs before the subcommand; argparse's REMAINDER keeps it ours, never compose's."""
        with patch.object(compose.sys, "argv", ["compose.py", "run", "--brain=cpu", "--embed=cpu", "--obs", "config"]), \
                patch.object(compose.subprocess, "run", return_value=Namespace(returncode=0)) as run_:
            compose.main()
        self.assertEqual(run_.call_args.args[0][-3:], ["--profile", "observability", "config"])

    def test_run_reports_a_missing_docker_as_127(self) -> None:
        with patch.object(compose.subprocess, "run", side_effect=FileNotFoundError("docker")), \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(compose.run(Namespace(scenario="base", brain="", embed="", mock=False, profiles_all=False, obs=False),
                                         ["up"]), 127)


class RenderTests(unittest.TestCase):
    def test_render_enables_every_profile_so_the_renders_are_comparable(self) -> None:
        seen: list[list[str]] = []

        def fake_run(argv, stdout=None, stderr=None, encoding=None, errors=None):
            seen.append(argv)
            return Namespace(returncode=0, stdout='{"services": {}}', stderr="")

        with patch.object(compose.subprocess, "run", fake_run):
            self.assertEqual(compose.render("local", "", "", False), (0, {"services": {}}))
        self.assertEqual(seen[0][-5:], ["--profile", "*", "config", "--format", "json"])

    def test_a_failing_render_reports_docker_status_and_stderr(self) -> None:
        with patch.object(compose.subprocess, "run", return_value=Namespace(returncode=15, stdout="", stderr="bad yaml\n")), \
                contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.render("prod", "", "", False), (15, {}))
        self.assertIn("bad yaml", err.getvalue())


class CheckTests(unittest.TestCase):
    @staticmethod
    def conforming(scenario: str, brain: str, embed: str, mock: bool) -> tuple[int, dict]:
        """What a correct repository renders for one combination."""
        dependency = None
        if mock:
            dependency = {compose.MOCK: "service_healthy"}
        elif brain and embed:
            dependency = {compose.BRAIN_SERVER[brain]: "service_healthy", compose.EMBED_SERVER[embed]: "service_healthy",
                          compose.RERANK_SERVER[embed]: "service_healthy", compose.COMFY: "service_healthy",
                          compose.TTS: "service_healthy"}
        return 0, model(dependency, include_mock=mock)

    def test_a_conforming_graph_passes_and_renders_every_combination(self) -> None:
        calls: list[tuple[str, str, str, bool]] = []

        def render(scenario: str, brain: str, embed: str, mock: bool) -> tuple[int, dict]:
            calls.append((scenario, brain, embed, mock))
            return self.conforming(scenario, brain, embed, mock)

        with patch.object(compose, "render", render), contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(compose.check(), 0)
        self.assertEqual(calls, list(compose.CHECK_COMBINATIONS))
        self.assertEqual({scenario for scenario, _, _, _ in calls}, set(compose.SCENARIOS))
        self.assertIn(f"COMPOSE OK ({len(compose.CHECK_COMBINATIONS)} combinations)", out.getvalue())

    def test_a_depends_on_in_the_base_graph_fails_naming_the_combination(self) -> None:
        with patch.object(compose, "render",
                          lambda s, b, e, m: (0, model({"llama-server-cpu": "service_healthy"}, include_mock=False))), \
                contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn("scenario=base brain=none embed=none: smlq_sfw depends_on", err.getvalue())

    def test_an_unpinned_image_fails_naming_the_service(self) -> None:
        images = dict(PINNED, **{"comfyui": "yanwk/comfyui-boot:latest"})
        with patch.object(compose, "render", lambda s, b, e, m: (0, model(None, images))), \
                contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn("comfyui image 'yanwk/comfyui-boot:latest' is not pinned", err.getvalue())

    def test_the_right_server_with_the_wrong_condition_fails(self) -> None:
        def render(scenario: str, brain: str, embed: str, mock: bool) -> tuple[int, dict]:
            if mock:
                return 0, model({compose.MOCK: "service_started"})
            if brain and embed:
                return 0, model({compose.BRAIN_SERVER[brain]: "service_started",
                                 compose.EMBED_SERVER[embed]: "service_healthy",
                                 compose.RERANK_SERVER[embed]: "service_healthy",
                                 compose.COMFY: "service_healthy"})
            return 0, model(None)

        with patch.object(compose, "render", render), contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn('"llama-server-cpu": "service_started"', err.getvalue())
        self.assertIn('"llama-embed-cpu": "service_healthy"', err.getvalue())
        self.assertIn('"http-mock": "service_started"', err.getvalue())
        self.assertIn('"comfyui": "service_healthy"', err.getvalue())

    def test_a_scenario_that_adds_a_service_fails(self) -> None:
        def render(scenario: str, brain: str, embed: str, mock: bool) -> tuple[int, dict]:
            answer = self.conforming(scenario, brain, embed, mock)[1]
            if scenario == "prod":
                answer["services"]["sidecar"] = {"image": "x:1"}
            return 0, answer

        with patch.object(compose, "render", render), contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn("scenario=prod brain=none embed=none: services ['sidecar'] differ from compose.yml", err.getvalue())

    def test_the_double_in_the_base_graph_fails(self) -> None:
        """The double is defined in compose.local-wiremock.yml alone; a base that carries it would put it into
        the local scenario without the mock, which is the thing the split set out to end."""
        with patch.object(compose, "render", lambda s, b, e, m: (0, model())), \
                contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn("scenario=base brain=none embed=none: http-mock is defined in the base graph", err.getvalue())

    def test_the_double_in_prod_fails(self) -> None:
        def render(scenario: str, brain: str, embed: str, mock: bool) -> tuple[int, dict]:
            return 0, model(None, include_mock=mock or scenario == "prod")

        with patch.object(compose, "render", render), contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn("scenario=prod brain=none embed=none: services ['http-mock'] differ from compose.yml", err.getvalue())

    def test_a_failing_config_render_is_reported_not_crashed(self) -> None:
        with patch.object(compose, "render",
                          lambda s, b, e, m: (15, {}) if (s, b, e, m) == ("local", "cpu", "gpu", False)
                          else self.conforming(s, b, e, m)), \
                contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn("scenario=local brain=cpu embed=gpu: `config` exited with status 15", err.getvalue())

    def test_a_service_without_a_healthcheck_fails_naming_it(self) -> None:
        def render(scenario: str, brain: str, embed: str, mock: bool) -> tuple[int, dict]:
            answer = self.conforming(scenario, brain, embed, mock)[1]
            answer["services"][compose.COMFY].pop("healthcheck")
            return 0, answer

        with patch.object(compose, "render", render), contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn("comfyui has no healthcheck", err.getvalue())

    def test_a_disabled_healthcheck_is_not_a_healthcheck(self) -> None:
        def render(scenario: str, brain: str, embed: str, mock: bool) -> tuple[int, dict]:
            answer = self.conforming(scenario, brain, embed, mock)[1]
            answer["services"][compose.BOT]["healthcheck"] = {"test": ["CMD", "true"], "disable": True}
            return 0, answer

        with patch.object(compose, "render", render), contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn(f"{compose.BOT} has no healthcheck", err.getvalue())

    def test_a_service_naming_both_device_profiles_fails(self) -> None:
        def render(scenario: str, brain: str, embed: str, mock: bool) -> tuple[int, dict]:
            answer = self.conforming(scenario, brain, embed, mock)[1]
            answer["services"][compose.BRAIN_SERVER["cpu"]]["profiles"] = ["brain-cpu", "brain-gpu"]
            return 0, answer

        with patch.object(compose, "render", render), contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn("names both brain-cpu and brain-gpu", err.getvalue())

    def test_a_server_declaring_depends_on_fails(self) -> None:
        def render(scenario: str, brain: str, embed: str, mock: bool) -> tuple[int, dict]:
            answer = self.conforming(scenario, brain, embed, mock)[1]
            answer["services"][compose.COMFY]["depends_on"] = {compose.BOT: {"condition": "service_healthy"}}
            return 0, answer

        with patch.object(compose, "render", render), contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(compose.check(), 1)
        self.assertIn(f"{compose.COMFY} declares depends_on", err.getvalue())


    def test_the_swap_profile_is_checked_when_asked(self) -> None:
        calls: list[tuple[str, str, str, bool, bool]] = []

        def render(scenario: str, brain: str, embed: str, mock: bool, swap: bool = False) -> tuple[int, dict]:
            calls.append((scenario, brain, embed, mock, swap))
            if swap:
                return 0, model({"llama-embed-cpu": "service_healthy",
                                 "llama-rerank-cpu": "service_healthy",
                                 "tts": "service_healthy"}, include_mock=False)
            return self.conforming(scenario, brain, embed, mock)

        with patch.object(compose, "render", render), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(compose.check(include_swap=True), 0)
        self.assertIn(("local", "", "", False, True), calls)


class PinnedTests(unittest.TestCase):
    def test_digest_and_tag_forms(self) -> None:
        self.assertTrue(compose.pinned("img:1.0"))
        self.assertTrue(compose.pinned("ghcr.io/o/img@sha256:abc"))
        self.assertTrue(compose.pinned("ghcr.io:443/o/img:2"))  # a registry port is not a tag
        self.assertFalse(compose.pinned("img"))
        self.assertFalse(compose.pinned("ghcr.io/o/img"))
        self.assertFalse(compose.pinned("img:latest"))
        self.assertFalse(compose.pinned("img:latest@sha256:abc"))


class ScenarioFileTests(unittest.TestCase):
    """The one rule of the scenario files a render cannot see: which file carries the double. `check` reads the
    merged model, where a port is a port; the point of compose.local-wiremock.yml is that no other file has the
    service at all."""

    def test_the_double_is_defined_and_published_by_the_wiremock_file_alone(self) -> None:
        text = {name: (compose.ROOT / "docker" / name).read_text(encoding="utf-8") for name in
                ("compose.yml", "compose.local.yml", "compose.local-wiremock.yml", "compose.prod.yml")}
        self.assertIn("127.0.0.1:8080:8080", text["compose.local-wiremock.yml"])  # the host-run bot's way in
        for name, body in text.items():
            self.assertEqual(compose.MOCK in body, name == "compose.local-wiremock.yml", name)

    def test_comfyui_is_waited_for_by_its_fragment_alone_and_its_volume_is_the_bot_s_to_read(self) -> None:
        """`depends_on` lives in the fragments and nowhere else, ComfyUI's in its own file; and the bot mounts its
        workflow templates read-only under the path `image.workflow_dir` names: the named volume in the base graph,
        the checkout's tracked `ComfyUI-Shared` directory under `local`."""
        fragments = {path.name: path.read_text(encoding="utf-8") for path in (compose.ROOT / "docker" / "profiles").glob("*.yml")}
        self.assertEqual(sorted(name for name, body in fragments.items() if "comfyui:" in body), ["comfy.yml"])
        self.assertIn("condition: service_healthy", fragments["comfy.yml"])
        text = {name: (compose.ROOT / "docker" / name).read_text(encoding="utf-8") for name in
                ("compose.yml", "compose.local.yml", "compose.local-wiremock.yml", "compose.prod.yml")}
        self.assertIn("comfyui-shared:/var/lib/smlq/comfyui:ro", text["compose.yml"])
        self.assertIn("./tools/ComfyUI/ComfyUI-Shared:/var/lib/smlq/comfyui:ro", text["compose.local.yml"])
        for name, body in text.items():
            self.assertNotIn("depends_on:\n      comfyui", body, name)

    def test_comfyui_persists_models_and_nodes_but_not_the_code(self) -> None:
        """The model and custom-node data survive a container, but the image keeps and unpacks its own ComfyUI code:
        a mount of the whole `/root` would freeze an old ComfyUI in place and defeat an image bump."""
        text = {name: (compose.ROOT / "docker" / name).read_text(encoding="utf-8") for name in
                ("compose.yml", "compose.local.yml", "compose.local-wiremock.yml", "compose.prod.yml")}
        self.assertIn("comfyui-models:/root/ComfyUI/models", text["compose.yml"])
        self.assertIn("comfyui-custom-nodes:/root/ComfyUI/custom_nodes", text["compose.yml"])
        self.assertIn("./tools/ComfyUI/ComfyUI-Shared/models:/root/ComfyUI/models", text["compose.local.yml"])
        self.assertIn("./tools/ComfyUI/ComfyUI-Shared/custom_nodes:/root/ComfyUI/custom_nodes",
                      text["compose.local.yml"])
        for name, body in text.items():
            self.assertNotIn(":/root\n", body, name)
            self.assertNotIn(":/workspace\n", body, name)

    def test_comfyui_does_not_pin_the_weights_in_host_ram(self) -> None:
        """DynamicVRAM's default host buffer pins the Krea 2 weights; beside Qwen4 the read fails with ENOMEM, so
        the image is told not to pin."""
        body = (compose.ROOT / "docker" / "compose.yml").read_text(encoding="utf-8")
        self.assertIn("CLI_ARGS: --disable-pinned-memory", body)

    def test_piper_is_waited_for_by_its_fragment_alone_and_published_on_loopback_under_local(self) -> None:
        """`depends_on` lives in the fragments and nowhere else, Piper's in its own file; and the local files are the
        only ones that publish its Wyoming port — the host-run bot's `voice.endpoint` names 127.0.0.1:10200."""
        fragments = {path.name: path.read_text(encoding="utf-8") for path in (compose.ROOT / "docker" / "profiles").glob("*.yml")}
        self.assertEqual(sorted(name for name, body in fragments.items() if "tts:" in body), ["tts.yml"])
        self.assertIn("condition: service_healthy", fragments["tts.yml"])
        text = {name: (compose.ROOT / "docker" / name).read_text(encoding="utf-8") for name in
                ("compose.yml", "compose.local.yml", "compose.prod.yml")}
        self.assertIn("127.0.0.1:10200:10200", text["compose.local.yml"])
        for name, body in text.items():
            self.assertNotIn("depends_on:\n      tts", body, name)
        self.assertNotIn("10200:10200", text["compose.yml"])
        self.assertNotIn("10200:10200", text["compose.prod.yml"])

    def test_only_the_local_files_publish_the_ports_a_host_run_bot_needs(self) -> None:
        """A bot on the host reaches the server and the double through the loopback publications of the local files;
        base and prod keep those ports on smlq-net, so a production host exposes neither."""
        text = {name: (compose.ROOT / "docker" / name).read_text(encoding="utf-8") for name in
                ("compose.yml", "compose.local.yml", "compose.local-wiremock.yml", "compose.prod.yml")}
        self.assertIn("127.0.0.1:6969:6969", text["compose.local.yml"])
        self.assertIn("127.0.0.1:8080:8080", text["compose.local-wiremock.yml"])
        for name in ("compose.yml", "compose.prod.yml"):
            self.assertNotIn("127.0.0.1:6969", text[name], name)
            self.assertNotIn("8080:8080", text[name], name)


class MakeTargetTests(unittest.TestCase):
    """The Compose targets of the Makefile, by the argv they produce. Every COMPOSE_* input is prefixed like CONAN_*
    and LINT_*: no bare word owns a make namespace."""

    def script_lines(self, target: str, *variables: str) -> list[list[str]]:
        # --no-print-directory: under `make lint` MAKEFLAGS is inherited and the child would print its Entering/
        # Leaving lines; the recipe line is the one that runs the script, whatever else make prints around it.
        output = subprocess.run(["make", "--no-print-directory", "-n", target, *variables], stdout=subprocess.PIPE,
                                encoding="utf-8", cwd=compose.ROOT, check=True).stdout
        lines = [shlex.split(line) for line in output.splitlines() if "scripts/compose.py" in line]
        self.assertTrue(lines, output)
        return lines

    def argv_of(self, target: str, *variables: str) -> list[str]:
        lines = self.script_lines(target, *variables)
        self.assertEqual(len(lines), 1, lines)
        return lines[0]

    def test_local_starts_the_servers_and_the_dashboards_then_the_host_bot(self) -> None:
        argv = self.argv_of("local")
        self.assertIn("--scenario=local", argv)
        self.assertEqual(argv[3:7], ["--scenario=local", "--brain=gpu", "--embed=cpu", "--obs"])
        self.assertEqual(argv[-9:],
                         ["up", "-d", "llama-server-gpu", "llama-embed-cpu", "llama-rerank-cpu", "comfyui", "tts",
                          "prometheus", "grafana"])
        output = subprocess.run(["make", "--no-print-directory", "-n", "local"], stdout=subprocess.PIPE,
                                encoding="utf-8", cwd=compose.ROOT, check=True).stdout
        self.assertIn('"make" local-run', output)

    def test_local_takes_each_device_choice_independently(self) -> None:
        argv = self.argv_of("local", "COMPOSE_LLM_BRAIN=gpu", "COMPOSE_LLM_EMBED=cpu")
        self.assertIn("--brain=gpu", argv)
        self.assertIn("--embed=cpu", argv)
        self.assertIn("llama-server-gpu", argv)
        self.assertIn("llama-embed-cpu", argv)
        self.assertIn("llama-rerank-cpu", argv)  # the reranker follows the embedding server
        self.assertIn("comfyui", argv)  # the image server follows the model servers
        self.assertIn("tts", argv)      # and so does the speech server

    def test_local_obs_is_on_by_default_and_switches_off(self) -> None:
        self.assertIn("--obs", self.argv_of("local"))
        self.assertNotIn("--obs", self.argv_of("local", "COMPOSE_LLM_OBS=0"))
        self.assertEqual(self.argv_of("local", "COMPOSE_LLM_OBS=0")[-5:],
                         ["llama-server-gpu", "llama-embed-cpu", "llama-rerank-cpu", "comfyui", "tts"])

    def test_the_double_s_run_selects_no_model_server_and_no_image_or_speech_server(self) -> None:
        """The WireMock scenario has no GPU, no ComfyUI and no Piper: its fragment is the double's alone, so nothing
        there waits for a server the run would have to start."""
        for target in ("local-mock", "local-docker-mock"):
            with self.subTest(target=target):
                for argv in self.script_lines(target):
                    self.assertIn("--mock", argv)
                    self.assertNotIn("--brain=cpu", argv)  # the flags that would add the servers' fragments
                    self.assertNotIn("--embed=cpu", argv)
                    self.assertNotIn("comfyui", argv)  # the servers the model servers bring with them
                    self.assertNotIn("tts", argv)

    def test_local_docker_runs_the_bot_inside_the_development_container(self) -> None:
        up, check, run = self.script_lines("local-docker")
        self.assertEqual(up[-2:], ["up", "-d"])
        # Between the two: the dependency check in the container, which drops a stamp whose Conan package folders
        # the recreated container no longer has (LOCAL, The development container).
        self.assertEqual(check[-2], "-c")
        self.assertIn(".deps.stamp", check[-1])
        # The config travels as a make variable, so the container's local-run passes it as --config (the path is
        # inside the mounted tree, not an env var compose has to know about).
        self.assertEqual(run[-4:], ["smlq_sfw", "make", "local-run", "SMLQ_CONFIG_PATH=app/config.local-docker.json"])
        self.assertIn("exec", run)
        with_config = self.script_lines("local-docker", "SMLQ_CONFIG_PATH=foo.json")[2]
        self.assertEqual(with_config[-1], "SMLQ_CONFIG_PATH=foo.json")

    def test_the_local_docker_dependency_check_drops_a_stamp_the_cache_no_longer_backs(self) -> None:
        """The check runs in the container before local-run: a package folder the generated CMakeDeps files name but
        the cache no longer has must drop the stamp, or the sub-make trusts it and configure fails in find_package
        (LOCAL, The development container)."""
        script = self.script_lines("local-docker")[1][-1]
        with tempfile.TemporaryDirectory() as root:
            build, package = Path(root, "build", "gcc-15-debug"), Path(root, "package")
            build.mkdir(parents=True)
            package.mkdir()
            (build / "aw_tpl-debug-x86_64-data.cmake").write_text(f'set(aw_tpl_PACKAGE_FOLDER_DEBUG "{package}")\n',
                                                                  encoding="utf-8")
            environment = {**os.environ, "PRESET": "gcc-15-debug"}
            (build / ".deps.stamp").touch()
            subprocess.run(["sh", "-c", script], cwd=root, env=environment, capture_output=True, check=True)
            self.assertTrue((build / ".deps.stamp").exists())
            package.rmdir()
            subprocess.run(["sh", "-c", script], cwd=root, env=environment, capture_output=True, check=True)
            self.assertFalse((build / ".deps.stamp").exists())

    def test_each_run_target_passes_its_own_config_file(self) -> None:
        """local-run defaults to the host file; the mock and container entry points name theirs. The value reaches the
        binary as --config, which the printed sub-make recipe shows."""
        for target, expected in (("local", "app/config.local.json"), ("local-mock", "app/config.local-wiremock.json")):
            with self.subTest(target=target):
                output = subprocess.run(["make", "--no-print-directory", "-n", target], stdout=subprocess.PIPE,
                                        encoding="utf-8", cwd=compose.ROOT, check=True).stdout
                # The parent make runs the local-run sub-make, whose printed recipe carries the flag.
                self.assertIn(f"--config {expected}", output)
        for target, expected in (("local-docker", "app/config.local-docker.json"),
                                 ("local-docker-mock", "app/config.local-docker-wiremock.json")):
            with self.subTest(target=target):
                self.assertEqual(self.script_lines(target)[2][-1], f"SMLQ_CONFIG_PATH={expected}")

    def test_local_mock_starts_the_double_and_the_host_bot(self) -> None:
        argv = self.argv_of("local-mock")
        self.assertIn("--mock", argv)
        self.assertEqual(argv[-5:], ["up", "-d", "http-mock", "prometheus", "grafana"])
        output = subprocess.run(["make", "--no-print-directory", "-n", "local-mock"], stdout=subprocess.PIPE,
                                encoding="utf-8", cwd=compose.ROOT, check=True).stdout
        self.assertIn('"make" local-run', output)

    def test_local_docker_mock_runs_the_bot_inside_the_container_against_the_double(self) -> None:
        up, check, run = self.script_lines("local-docker-mock")
        self.assertIn("--mock", up)
        self.assertEqual(up[-2:], ["up", "-d"])
        self.assertIn("--mock", check)
        self.assertIn("--mock", run)
        self.assertEqual(run[-4:], ["smlq_sfw", "make", "local-run", "SMLQ_CONFIG_PATH=app/config.local-docker-wiremock.json"])

    def test_local_down_renders_the_widest_local_model(self) -> None:
        """http-mock is defined in compose.local-wiremock.yml alone: a `down` rendered without that file treats the
        double's container as an orphan and leaves it running."""
        argv = self.argv_of("local-down")
        self.assertIn("--scenario=local", argv)
        self.assertIn("--mock", argv)
        self.assertIn("--profiles-all", argv)
        self.assertEqual(argv[-1], "down")

    def test_prod_is_the_one_production_entry_point(self) -> None:
        argv = self.argv_of("prod")
        self.assertIn("--scenario=prod", argv)
        self.assertIn("--brain=gpu", argv)
        self.assertIn("--embed=cpu", argv)
        self.assertIn("--obs", argv)
        self.assertEqual(argv[-2:], ["up", "-d"])
        self.assertIn("--brain=cpu", self.argv_of("prod", "COMPOSE_LLM_BRAIN=cpu"))
        self.assertNotIn("--obs", self.argv_of("prod", "COMPOSE_LLM_OBS=0"))

    def test_prod_down_and_logs_reach_every_profile(self) -> None:
        for target in ("prod-down", "prod-logs"):
            with self.subTest(target=target):
                argv = self.argv_of(target)
                self.assertIn("--scenario=prod", argv)
                self.assertIn("--profiles-all", argv)

    def test_prod_login_runs_the_entrypoint_under_prod_three_times(self) -> None:
        lines = self.script_lines("prod-login")
        self.assertEqual(len(lines), 3, lines)
        for line in lines:
            self.assertIn("--scenario=prod", line)
            self.assertNotIn("--scenario=local", line)
        self.assertEqual([line[-2:] for line in lines], [["stop", "smlq_sfw"], ["-it", "smlq_sfw"], ["up", "-d"]])
        self.assertEqual(lines[1][-5:-2], ["run", "--rm", "--no-deps"])

    def test_ci_docker_check_renders_through_the_check_command(self) -> None:
        output = subprocess.run(["make", "--no-print-directory", "-n", "ci-docker-check"], stdout=subprocess.PIPE, encoding="utf-8",
                                cwd=compose.ROOT, check=True).stdout
        self.assertIn("scripts/compose.py check", output)


class MakefileTests(unittest.TestCase):
    """The Makefile and the mk/ modules it includes, against make's own database. A `?=` line glued onto the comment
    above it is accepted silently and the target that reads the variable runs with it empty — `make asan` once became
    `make test PRESET=`, a plain build that passes while sanitising nothing. The gate never invokes asan, so nothing
    caught it. The same database lists every rule, which is how the zones are checked without running a target:
    `make -n deps` would execute its `$(MAKE) install` line for real."""

    # Inputs the user sets on the command line, and make's own built-ins: never defined in the file, on purpose.
    INPUTS = {"DOMAIN", "OS"}
    # The map docs/DEVELOPMENT.md draws: "Targets are grouped by ownership".
    COMMON = {"build", "test", "deps", "ext-deps", "configure", "ctest-only", "lint", "format", "smoke", "coverage", "asan", "tsan", "rules-check"}
    ZONES = {
        "CI": {"ci-lock-check", "ci-docker-check"},
        "local": {"local", "local-docker", "local-mock", "local-docker-mock", "local-down", "local-logs", "local-shell",
                  "local-config", "local-models", "local-run"},
        "prod": {"prod", "prod-down", "prod-logs", "prod-shell", "prod-login", "prod-config", "prod-models"},
    }
    # Removed without an alias on purpose: one entry point per place the bot runs, or the ambiguity is back.
    RENAMED = {"local-stack", "local-docker-up", "local-docker-all", "local-docker-down", "local-docker-logs",
               "local-docker-shell", "local-docker-config", "local-docker-llm", "local-docker-models", "local-docker-obs",
               "local-wiremock-up", "prod-up", "prod-llm",
               "docker-up", "docker-down", "docker-logs", "docker-shell", "docker-login", "docker-config", "docker-llm",
               "docker-wiremock", "docker-models"}
    _database: str | None = None

    @classmethod
    def database(cls) -> str:
        """`make -pn` from its `# Make data base` header on: before that, -n echoes the default target's recipe —
        the help text, whose `make <target>` words are not rules."""
        if cls._database is None:
            output = subprocess.run(["make", "-pn"], stdout=subprocess.PIPE, encoding="utf-8", cwd=compose.ROOT, check=True).stdout
            cls._database = output[output.index("# Make data base"):]
        return cls._database

    @classmethod
    def defined_in_database(cls) -> set:
        """Every variable `make -pn` names, minus the environment's. The database lists inherited variables too,
        each under a `# environment` origin line, and `OS` is always inherited on Windows — an INPUTS entry that
        counts as defined there fails the oracle below for a reason the Makefile cannot change."""
        defined = set()
        origin = ""
        for line in cls.database().splitlines():
            if line.startswith("# "):
                origin = line
                continue
            match = re.match(r"^([A-Z][A-Z0-9_]*)\s*[:?+]?=", line)
            if match and origin != "# environment":
                defined.add(match.group(1))
        return defined

    @classmethod
    def targets_in_database(cls) -> set:
        """Every rule's targets: a line at column 0 whose `:` starts a rule, not an assignment (`:=`, `::=`)."""
        targets = set()
        for line in cls.database().splitlines():
            before, colon, after = line.partition(":")
            if colon and before and not before.startswith(("#", "\t")) and "=" not in before and not after.startswith(("=", ":=")):
                targets.update(before.split())
        return targets

    @classmethod
    def makefiles(cls) -> list[Path]:
        """The root Makefile and the modules it includes — every file whose variables make reads. A module on disk
        that the root does not include is not read by make either, so it is not read here."""
        root = compose.ROOT / "Makefile"
        included = re.findall(r"^include\s+(.+)$", root.read_text(encoding="utf-8"), re.MULTILINE)
        return [root, *(compose.ROOT / name for name in " ".join(included).split())]

    def test_every_variable_the_recipes_reference_is_defined(self) -> None:
        makefile = "\n".join(path.read_text(encoding="utf-8") for path in self.makefiles())
        referenced = set(re.findall(r"\$\(([A-Z][A-Z0-9_]*)\)", makefile))
        undefined = sorted(referenced - self.defined_in_database() - self.INPUTS)
        self.assertEqual(undefined, [], "referenced but never defined (a definition swallowed by a comment?)")

    def test_the_input_list_names_only_really_undefined_variables(self) -> None:
        """Otherwise the allow-list could hide the next swallowed definition."""
        defined = self.defined_in_database()
        self.assertEqual(sorted(self.INPUTS & defined), [], "an INPUTS entry is defined — remove it from the list")

    def test_the_zones_are_reachable_under_their_prefix_and_the_old_names_are_gone(self) -> None:
        targets = self.targets_in_database()
        self.assertFalse(self.COMMON - targets, f"common targets missing: {sorted(self.COMMON - targets)}")
        for zone, names in self.ZONES.items():
            self.assertFalse(names - targets, f"{zone} targets missing: {sorted(names - targets)}")
        self.assertFalse(self.RENAMED & targets, f"renamed targets still defined: {sorted(self.RENAMED & targets)}")
        phony = next(line for line in self.database().splitlines() if line.startswith(".PHONY:")).split()[1:]
        zonal = set().union(*self.ZONES.values())
        self.assertEqual(sorted(zonal - set(phony)), [], "zonal targets missing from .PHONY")

    def test_help_lists_every_zonal_target(self) -> None:
        """`make help` is the map of the zones; a target it does not name is a target nobody finds."""
        output = subprocess.run(["make", "--no-print-directory", "help"], stdout=subprocess.PIPE, encoding="utf-8", cwd=compose.ROOT, check=True).stdout
        for name in sorted(set().union(*self.ZONES.values())):
            self.assertIn(name, output)

    @classmethod
    def dry_run(cls, target: str, *variables: str) -> str:
        """`make -n <target>`: the recipe as make expands it, with nothing run — none of these targets recurses."""
        return subprocess.run(
            ["make", "--no-print-directory", "-n", target, *variables],
            stdout=subprocess.PIPE, encoding="utf-8", cwd=compose.ROOT, check=True,
        ).stdout

    def test_the_file_lists_reach_their_tools_nul_separated(self) -> None:
        """A path in a branch is data, not shell code: `find -print0` writes each list, and `xargs -0` or a
        NUL-separated list file reads it back, so a name with a space or a `;` arrives as one word."""
        output = self.dry_run("format")
        self.assertIn("-print0", output)
        self.assertIn("xargs -0", output)
        # `make docs` carries no file list: its @file guard is scripts/file_blocks_check.py, which walks app/ and lib/
        # itself and is the target's first prerequisite, so no name passes through the shell at all.
        docs = self.dry_run("docs")
        self.assertTrue(docs.splitlines()[0].endswith(" scripts/file_blocks_check.py"), docs)
        self.assertNotIn("-print0", docs)
        self.assertNotIn("xargs", docs)
        lint = self.dry_run("lint")
        self.assertIn("--format-files-from=build/lint/format-files.list", lint)
        self.assertIn("--sources-from=build/lint/sources.list", lint)

    def test_an_operator_variable_reaches_its_command_quoted(self) -> None:
        """`COMPOSE_SERVICE='x;y'` is one container name, not a command; the coverage paths are quoted too, and the
        removal `local-clean` runs gets `--`."""
        for target in ("local-logs", "local-shell", "prod-logs", "prod-shell", "prod-login"):
            with self.subTest(target=target):
                self.assertIn('"x;y"', self.dry_run(target, "COMPOSE_SERVICE=x;y"))
        self.assertIn('--xml="coverage.xml" --html="htmlcov"', self.dry_run("coverage"))
        self.assertIn('rm -rf -- "htmlcov" "coverage.xml"', self.dry_run("local-clean"))

    def test_an_unknown_domain_fails_before_anything_is_built(self) -> None:
        """An unknown DOMAIN is a typo, never a ctest label: it fails while the makefiles are read."""
        result = subprocess.run(
            ["make", "--no-print-directory", "-n", "local-quick", "DOMAIN=bogus"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf-8", cwd=compose.ROOT,
        )
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("DOMAIN=bogus is not one of:", result.stderr)


if __name__ == "__main__":
    unittest.main()

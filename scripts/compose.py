"""Run and validate the repository's Compose scenarios: the local/prod Makefile targets and ci-docker-check.

`run` assembles the one command line every target shares. --project-directory is the repository root, so the
relative paths inside the files (./app/config.base.json, ./app/config.prod.json, ./data, ./tools/wiremock, build.context: .) keep meaning the
root although the files live under docker/ — Compose would otherwise resolve them against the first -f file's
directory. A scenario is a base file plus its overlays, each a later -f: compose.yml alone is `base`; `local`
adds the development container and `prod` the production override; --mock replaces `local` with the
local-wiremock pair, which carries the double. Beside the scenario, --brain and --embed add the fragments that
give the bot its depends_on — one file per service, in that order: the reply and embedding servers, the reranker that
follows the embedding server's device, ComfyUI, which the image generator calls, then Piper, which the speech client
calls — and Compose merges their depends_on maps. --obs
adds the observability profile (Prometheus + Grafana, which no bot code calls, so it is a profile for the same
reason). Nothing is passed through a shell.

`check` renders every combination with `config --format json` and asserts on the rendered model the rules
`docs/ai-agents/GUARDRAILS.md` states in prose: no scenario adds or removes a service except the one the double is, every image is
pinned by digest or by a tag other than `latest`, and the bot depends on exactly the servers its -f files name —
the double, or the three model servers, ComfyUI and Piper.
A rule the checker cannot see break is a rule that is only remembered.
"""

import argparse
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
COMPOSE_DIR = "docker"
# A run picks one scenario; --mock always replaces `local` with the scenario that carries the double.
SCENARIOS = ("base", "local", "prod")
MOCK_SCENARIO = "local-wiremock"
SCENARIO_FILES = {
    "base": (),
    "local": ("compose.local.yml",),
    MOCK_SCENARIO: ("compose.local.yml", "compose.local-wiremock.yml"),
    "prod": ("compose.prod.yml",),
}
LLM_CHOICES = ("cpu", "gpu")
# A device pair shares one service slot; a service naming both profiles would let `--profile` start two servers for it.
CPU_GPU_PROFILE_PAIRS = (("brain-cpu", "brain-gpu"), ("embed-cpu", "embed-gpu"), ("rerank-cpu", "rerank-gpu"))
BRAIN_SERVER = {"cpu": "llama-server-cpu", "gpu": "llama-server-gpu"}
EMBED_SERVER = {"cpu": "llama-embed-cpu", "gpu": "llama-embed-gpu"}
# The reranker shares the embedding server's device choice: retrieval's two servers sit on one device.
RERANK_SERVER = {"cpu": "llama-rerank-cpu", "gpu": "llama-rerank-gpu"}
# The two services with no device choice of their own: started and waited for wherever the model servers are —
# the image server, then the speech server, the order the fragments are added in.
COMFY = "comfyui"
TTS = "tts"
MOCK = "http-mock"
OBS_PROFILE = "observability"
BOT = "smlq_sfw"
# Every combination a target can reach. The bare rows prove the base graph has no depends_on; the cross product is
# the two independent device choices (ComfyUI and Piper follow them); the last row is the double, which has no
# server at all.
CHECK_COMBINATIONS = (
    ("base", "", "", False),
    ("local", "", "", False),
    ("prod", "", "", False),
    *((scenario, brain, embed, False) for scenario in SCENARIOS
      for brain in LLM_CHOICES for embed in LLM_CHOICES),
    ("local", "", "", True),
)


def choice(value: str, allowed: tuple[str, ...], name: str) -> str:
    """Return ``value`` or the empty string, else exit 2 naming the allowed set — before docker is ever called."""
    if value and value not in allowed:
        print(f"ERROR: {name}={value!r} is not one of {', '.join(allowed)} (or empty)", file=sys.stderr)
        sys.exit(2)
    return value


def effective_scenario(scenario: str, mock: bool) -> str:
    """Bind the double to the local scenario: --mock is local only, and it is what selects the local-wiremock files."""
    if mock:
        if scenario != "local":
            print(f"ERROR: --mock is local only: --scenario={scenario} has no test double", file=sys.stderr)
            sys.exit(2)
        return MOCK_SCENARIO
    if scenario == MOCK_SCENARIO:
        print("ERROR: the WireMock files are the --mock scenario: pass --mock, never --scenario alone", file=sys.stderr)
        sys.exit(2)
    return scenario


def compose_argv(scenario: str, brain: str, embed: str, mock: bool, profiles_all: bool, rest: list[str],
                 obs: bool = False, swap: bool = False) -> list[str]:
    """The full `docker compose` argument vector for one invocation."""
    scenario = effective_scenario(scenario, mock)
    if swap and (scenario != "local" or mock):
        raise SystemExit("ERROR: --swap is local only and runs no model-server profiles")
    argv = ["docker", "compose", f"--project-directory={ROOT}", "-f", f"{COMPOSE_DIR}/compose.yml"]
    for filename in SCENARIO_FILES[scenario]:
        argv += ["-f", f"{COMPOSE_DIR}/{filename}"]
    if mock:
        argv += ["-f", f"{COMPOSE_DIR}/profiles/mock.yml"]
    elif swap:
        # The broker owns qwen and ComfyUI; only the CPU embed/rerank servers and Piper are fragments of this run.
        argv += ["-f", f"{COMPOSE_DIR}/profiles/embed-cpu.yml", "-f", f"{COMPOSE_DIR}/profiles/rerank-cpu.yml",
                 "-f", f"{COMPOSE_DIR}/profiles/tts.yml"]
    elif brain and embed:
        argv += ["-f", f"{COMPOSE_DIR}/profiles/brain-{brain}.yml", "-f", f"{COMPOSE_DIR}/profiles/embed-{embed}.yml",
                 "-f", f"{COMPOSE_DIR}/profiles/rerank-{embed}.yml", "-f", f"{COMPOSE_DIR}/profiles/comfy.yml",
                 "-f", f"{COMPOSE_DIR}/profiles/tts.yml"]
    # --profile '*' selects every service; otherwise the bot's two server choices, its image server, its speech server
    # and observability each get their own flag (the flag takes one value), and the bare graph still passes an empty
    # one so the vector's shape never depends on the variables (the tests assert on it).
    if profiles_all:
        profiles = ["*"]
    elif swap:
        profiles = ["swap", "embed-cpu", "rerank-cpu", TTS]
        if obs:
            profiles += [OBS_PROFILE]
    else:
        profiles = ["integration"] if mock else (
            [f"brain-{brain}", f"embed-{embed}", f"rerank-{embed}", COMFY, TTS] if brain and embed else [])
        if obs:
            profiles += [OBS_PROFILE]
        if not profiles:
            profiles = [""]
    for profile in profiles:
        argv += ["--profile", profile]
    return argv + rest


def render(scenario: str, brain: str, embed: str, mock: bool, swap: bool = False) -> tuple[int, dict]:
    """`config --format json` of one combination: its exit status and the model ({} when docker failed).

    Every profile is on: a render lists only the services its profiles select, so comparing a bare render
    (profiled services absent) with an overlay one (its servers present) would report the profile as a
    difference. With all profiles on, the only thing that varies between the renders is the -f files."""
    argv = compose_argv(scenario, brain, embed, mock, profiles_all=True, rest=["config", "--format", "json"], swap=swap)
    try:
        proc = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, encoding="utf-8", errors="replace")
    except OSError as error:
        print(f"ERROR: docker: {error}", file=sys.stderr)
        sys.exit(127)
    if proc.returncode:
        sys.stderr.write(proc.stderr)
        return proc.returncode, {}
    return 0, json.loads(proc.stdout)


def pinned(image: str) -> bool:
    """Accept a digest or an explicit tag other than ``latest``."""
    name, _, _ = image.partition("@")
    tag = name.rsplit("/", 1)[-1]
    return ("@" in image or ":" in tag) and not tag.endswith(":latest")


def check(include_swap: bool = False) -> int:
    failures: list[str] = []
    base_services: set[str] | None = None
    for combination in CHECK_COMBINATIONS:
        scenario, brain, embed, mock = combination
        label = f"scenario={effective_scenario(scenario, mock)} brain={brain or 'none'} embed={embed or 'none'}"
        status, model = render(scenario, brain, embed, mock)
        if status:
            failures.append(f"{label}: `config` exited with status {status}")
            continue
        services = model.get("services", {})
        names = set(services)
        if base_services is None:
            base_services = names
            if MOCK in base_services:
                failures.append(f"{label}: {MOCK} is defined in the base graph; compose.local-wiremock.yml alone defines it")
        # The double is the one service a scenario may add, and only the mock render has it.
        expected_names = base_services | ({MOCK} if mock else set())
        if names != expected_names:
            failures.append(f"{label}: services {sorted(names ^ expected_names)} differ from compose.yml")
        for name, service in sorted(services.items()):
            image = service.get("image", "")
            if not image or not pinned(image):
                failures.append(f"{label}: {name} image {image!r} is not pinned by digest or a tag other than latest")
        # Every service carries a health check, so Compose's `service_healthy` conditions and an operator's
        # `docker compose ps` can both trust one; the local development shell checks its toolchain instead of the bot.
        for name, service in sorted(services.items()):
            health = service.get("healthcheck")
            if not isinstance(health, dict) or not health.get("test") or health.get("disable", False):
                failures.append(f"{label}: {name} has no healthcheck")
            profiles = set(service.get("profiles") or [])
            for first, second in CPU_GPU_PROFILE_PAIRS:
                if first in profiles and second in profiles:
                    failures.append(f"{label}: {name} names both {first} and {second}; CPU and GPU profiles are exclusive")
            # The bot is the only service a feature makes wait for another; a server waiting on something would start
            # it even under a profile the bot did not choose.
            if name != BOT and service.get("depends_on"):
                failures.append(f"{label}: {name} declares depends_on; only {BOT} waits on the services it calls")
        # Compose fills in `required: true` for every dependency; compare the condition, which is what the files state.
        depends = {name: spec.get("condition") for name, spec in services.get(BOT, {}).get("depends_on", {}).items()}
        expected = {}
        if mock:
            expected = {MOCK: "service_healthy"}
        elif brain and embed:
            expected = {BRAIN_SERVER[brain]: "service_healthy", EMBED_SERVER[embed]: "service_healthy",
                        RERANK_SERVER[embed]: "service_healthy", COMFY: "service_healthy", TTS: "service_healthy"}
        if depends != expected:
            failures.append(f"{label}: {BOT} depends_on {json.dumps(depends, sort_keys=True)}, expected {json.dumps(expected, sort_keys=True)}")
    if include_swap:
        label = "scenario=local swap=yes"
        status, model = render("local", "", "", False, swap=True)
        if status:
            failures.append(f"{label}: `config` exited with status {status}")
        else:
            services = model.get("services", {})
            if base_services is not None and set(services) != base_services:
                failures.append(f"{label}: services {sorted(set(services) ^ base_services)} differ from compose.yml")
            for name, service in sorted(services.items()):
                image = service.get("image", "")
                if not image or not pinned(image):
                    failures.append(f"{label}: {name} image {image!r} is not pinned by digest or a tag other than latest")
                health = service.get("healthcheck")
                if not isinstance(health, dict) or not health.get("test") or health.get("disable", False):
                    failures.append(f"{label}: {name} has no healthcheck")
            depends = {name: spec.get("condition") for name, spec in services.get(BOT, {}).get("depends_on", {}).items()}
            expected = {EMBED_SERVER["cpu"]: "service_healthy", RERANK_SERVER["cpu"]: "service_healthy",
                        TTS: "service_healthy"}
            if depends != expected:
                failures.append(f"{label}: {BOT} depends_on {json.dumps(depends, sort_keys=True)}, expected {json.dumps(expected, sort_keys=True)}")
    if failures:
        for line in failures:
            print(f"ERROR: {line}", file=sys.stderr)
        return 1
    print(f"COMPOSE OK ({len(CHECK_COMBINATIONS)} combinations)")
    return 0


def run(args: argparse.Namespace, rest: list[str]) -> int:
    argv = compose_argv(args.scenario, args.brain, args.embed, args.mock, args.profiles_all, rest, obs=args.obs,
                        swap=getattr(args, "swap", False))
    try:
        return subprocess.run(argv, cwd=ROOT).returncode
    except FileNotFoundError:
        print("ERROR: docker not found on PATH (the compose plugin is needed)", file=sys.stderr)
        return 127


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    runner = commands.add_parser("run", help="docker compose with the right -f files; the arguments after -- are its")
    runner.add_argument("--scenario", default="base", choices=SCENARIOS, help="the overlay set: base, local or prod")
    runner.add_argument("--brain", default="", help="COMPOSE_LLM_BRAIN=<cpu|gpu>: the reply server the bot waits for")
    runner.add_argument("--embed", default="", help="COMPOSE_LLM_EMBED=<cpu|gpu>: the embedding server the bot waits for")
    runner.add_argument("--mock", action="store_true", help="the WireMock double instead of the model servers (local only)")
    runner.add_argument("--swap", action="store_true", help="dev GPU swap: qwen/ComfyUI through llama-swap and gpu-gate")
    runner.add_argument("--profiles-all", action="store_true", help="--profile '*' instead of the chosen profiles: a command that must reach every service")
    runner.add_argument("--obs", action="store_true", help="COMPOSE_LLM_OBS=1: add the observability profile (Prometheus + Grafana)")
    # REMAINDER, never parsed: `up -d`, `logs -f`, `exec … bash` carry docker compose's own flags, and argparse
    # would reject them as its own — or read a `-d` meant for compose. Every option goes before the subcommand.
    runner.add_argument("rest", nargs=argparse.REMAINDER, help="the compose subcommand and its arguments")
    checker = commands.add_parser("check", help="render every combination and assert the rules; make ci-docker-check")
    checker.add_argument("--swap", action="store_true", help="also render and check the local swap profile")
    args = parser.parse_args()
    if args.command == "check":
        return check(include_swap=args.swap)
    args.brain = choice(args.brain, LLM_CHOICES, "COMPOSE_LLM_BRAIN")
    args.embed = choice(args.embed, LLM_CHOICES, "COMPOSE_LLM_EMBED")
    if args.mock:
        if args.brain or args.embed:
            print("ERROR: --mock runs no model server: leave COMPOSE_LLM_BRAIN/COMPOSE_LLM_EMBED unset", file=sys.stderr)
            return 2
    elif getattr(args, "swap", False):
        if args.scenario != "local" or args.brain or args.embed:
            print("ERROR: --swap is local only and takes no COMPOSE_LLM_BRAIN/COMPOSE_LLM_EMBED", file=sys.stderr)
            return 2
    elif not args.brain or not args.embed:
        print("ERROR: both COMPOSE_LLM_BRAIN and COMPOSE_LLM_EMBED are required (cpu or gpu)", file=sys.stderr)
        return 2
    return run(args, args.rest)


if __name__ == "__main__":
    sys.exit(main())

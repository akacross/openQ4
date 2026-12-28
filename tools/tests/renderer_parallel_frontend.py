#!/usr/bin/env python3
"""REN-31 validation: the parallel renderer front end draws what one thread draws.

Launches a staged client hidden and windowed into stock Quake 4 maps, with its
writable files under .tmp/, and checks in each mode:

  toggle  One process with game time stopped. The view is drawn serially, with
          every parallel stage forced on (no minimum cost) and serially again,
          and every interaction is made anew for each. The three captures must
          have one SHA-256, and so must the draw lists (r_showFrontEndDigest).
  jobs    Two processes, jobs_enable 0 and jobs_enable 1 with every stage
          forced on, play the same fixed-step game and stop its time at the
          same moments, where every interaction is made anew. The draw lists of
          those views, with their geometry and order, the front end's counters
          and the captures must be the same. A second jobs_enable 0 process is
          the control: a moment it does not repeat is not held against the
          jobs. Effects draw their random seeds from the wall clock, so no two
          processes agree on them, and they are off here.
  horde   A dedicated Horde server (mp_horde_smoke.py) and one client. Network
          play cannot be stopped, so the client works out every shared result
          again on the main thread and compares it.
  soak    Several maps and vid_restarts in one process, with the stages forced
          on and checked, for the lifetime of the workers' frame memory.

r_parallelFrontEndVerify repeats each shared light-interaction result on the
main thread in all of them; any difference fails the run, as do Vulkan
validation messages, OpenGL errors and a forced stage that never ran.

    python tools/tests/renderer_parallel_frontend.py --binary .install/openQ4-client_x64.exe \\
        --mode toggle --case hub2 --api vulkan --render-thread 2
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/tests"))
sys.path.insert(0, str(ROOT / "tools/validation"))

FAILURE_TOKENS = (
    "VUID-", "Validation Error", "Unknown command", "GL_INVALID_", "GL_OUT_OF_MEMORY", "bad dimensions",
    "frame geometry ring overflow", "FRAME_ALLOC", "R_FrameAlloc ran out", "Unhandled", "ERROR:", "the capture failed",
)

DIGEST = re.compile(r"FRONTEND_DIGEST (.*)")
STATUS = re.compile(r"frontEndPrep (\w+): (.*)")

FORCED = ("r_parallelFrontEnd 1", "r_parallelFrontEndStages 3", "r_parallelFrontEndMinCost 0",
          "r_parallelFrontEndVerify 1", "bse_parallelMinCost 0")
SERIAL = ("r_parallelFrontEnd 0", "bse_parallelMinCost 100000")


def combat_wave() -> list[str]:
    from performance_suite import AD1_ARENA_VIEW, _combat_wave
    return ["killMonsters", "killRagdolls", "killMoveables", "wait 10", AD1_ARENA_VIEW, *_combat_wave("fe")]


def subview_screens() -> list[str]:
    from openxr_vr_stereo_share_smoke import EYE, YAW, screen_spawns
    return [f"setviewpos {EYE[0]} {EYE[1]} {EYE[2]} {YAW}", *screen_spawns()]


# map, console lines that set the scene, frames to let it play, views to look at
CASES = {
    "airdefense1": ("game/airdefense1", lambda: ["noclip"], 60,
                    ["setviewpos 10324 -6964 420 12 0 0", "setviewpos 10324 -6964 60 0 170 0"]),
    "combat_airdefense1": ("game/airdefense1", combat_wave, 90,
                           ["setviewpos 9400 -6700 72 0 90 0", "setviewpos 9400 -6700 72 0 270 0"]),
    "hub2": ("game/hub2", lambda: ["noclip"], 60,
             ["setviewpos 3568 -5780 -296 0 0 0", "setviewpos 3568 -5780 -296 0 180 0"]),
    "q4dm1": ("mp/q4dm1", lambda: ["noclip"], 60, []),
    "subviews": ("game/airdefense1", subview_screens, 60, []),
}
SUBVIEW_CASE = "subviews"


def write_subview_fixtures(game: Path) -> None:
    from generate_pbr_validation_map import backface_plane_ase
    from openxr_vr_stereo_share_smoke import GUI, MATERIALS, MODEL, PREFIX
    fixtures = {"materials/openq4_vr_share.mtr": MATERIALS, "guis/openq4_vr_share.gui": GUI,
                MODEL: backface_plane_ase().replace("textures/openq4/pbr_lab/neutral", f"{PREFIX}/remote")}
    for name, content in fixtures.items():
        path = game / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")


def launch_args(options: argparse.Namespace, profile: Path, extra: dict[str, object]) -> list[str]:
    configurations = json.loads((ROOT / ".vscode/launch.json").read_text(encoding="utf-8"))["configurations"]
    launch = next(c for c in configurations if c["name"] == "(SP) Main menu — GL")
    args = [a.replace("${workspaceFolder}", str(ROOT)) for a in launch["args"]]
    settings: dict[str, object] = {
        "fs_savepath": profile, "fs_devpath": profile, "logFile": 2, "logFileName": "logs/openq4.log",
        "r_renderApi": options.api, "r_vkRenderThread": options.render_thread,
        "r_vkValidation": 0 if options.no_validation else 1, "r_ignoreGLErrors": 0,
        "r_hiddenWindow": 1, "r_fullscreen": 0, "r_borderless": 0, "r_borderlessDefaultMigrated": 1,
        "r_mode": -1, "r_customWidth": options.width, "r_customHeight": options.height,
        "r_windowWidth": options.width, "r_windowHeight": options.height,
        "r_swapInterval": 0, "com_maxfps": 0, "com_hiddenWindowCap": 0, "com_fixedTic": 1,
        "in_mouse": 0, "in_nograb": 1, "in_joystick": 0,
        "win_allowMultipleInstances" if os.name == "nt" else "sys_allowMultipleInstances": 1,
        "com_skipLoadingContinue": 1, "com_loadingContinueAutoAdvance": 1, "com_allowConsole": 1,
        "g_showHud": 0, "g_autoSkipCinematics": 1, "g_autoScreenshot": 0, "sv_cheats": 1, "ui_autoJoin": 1,
        # no audio device; sound-reactive shaders hold one level
        "s_noSound": 1, "s_constantAmplitude": 1,
        "r_shadows": 1, "r_temporalAA": 0, "r_multiSamples": 0,
    }
    if options.basepath:
        settings["fs_basepath"] = options.basepath
    settings.update(extra)
    settings.update(pair.split("=", 1) for pair in options.set)
    for key, value in settings.items():
        if key in args:
            args[args.index(key) + 1] = str(value)
        else:
            args = ["+set", key, str(value), *args]
    return args


def run_client(options: argparse.Namespace, binary: Path, name: str, map_name: str, script: list[str],
               extra: dict[str, object] | None = None) -> tuple[Path, str, list[str]]:
    """Runs one process to the end of its script; returns its game directory, log and failures."""
    profile = (options.output / name).resolve()
    game = profile / "baseoq4"
    (game / "logs").mkdir(parents=True, exist_ok=True)
    (game / "logs/openq4.log").unlink(missing_ok=True)
    for stale in (game / "screenshots").glob("fe_*"):
        stale.unlink()
    write_subview_fixtures(game)
    (game / "frontend.cfg").write_text("\n".join([*script, "echo FRONTEND_COMPLETE", "quit"]) + "\n", encoding="utf-8")
    args = launch_args(options, profile, extra or {}) + ["+devmap" if options.devmap else "+map", map_name, "+exec", "frontend.cfg"]
    (profile / "command.json").write_text(json.dumps([str(binary), *args], indent=2), encoding="utf-8")
    failures: list[str] = []
    with (profile / "process.log").open("w", encoding="utf-8") as console:
        process = subprocess.Popen([str(binary), *args], cwd=binary.parent, stdout=console, stderr=subprocess.STDOUT,
                                   creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
        try:
            code: object = process.wait(timeout=options.timeout)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            code = "timeout"
    log = game / "logs/openq4.log"
    text = re.sub(r"\^\d", "", log.read_text(encoding="utf-8", errors="replace")) if log.is_file() else ""
    if code != 0 or "FRONTEND_COMPLETE" not in text:
        failures.append(f"{name}: the client did not finish its script (exit {code})")
    if f"Renderer API: {options.api} (module)" not in text:
        failures.append(f"{name}: the {options.api} renderer did not start")
    problems = [line.strip() for line in text.splitlines() if any(token in line for token in FAILURE_TOKENS)]
    failures += [f"{name}: {line}" for line in dict.fromkeys(problems)][:20]
    return game, text, failures


def fields(text: str) -> dict[str, str]:
    return dict(pair.split("=", 1) for pair in text.split() if "=" in pair)


def digests(text: str) -> list[dict[str, str]]:
    return [fields(line) for line in DIGEST.findall(text)]


def last_status(text: str) -> dict[str, dict[str, int]]:
    return {stage: {k: int(v) for k, v in fields(line).items()} for stage, line in STATUS.findall(text)}


def check_status(name: str, text: str, need: tuple[str, ...] = ("interactions",)) -> tuple[dict, list[str]]:
    status = last_status(text)
    failures = []
    for stage in need:
        if status.get(stage, {}).get("waves", 0) <= 0 or status.get(stage, {}).get("used", 0) <= 0:
            failures.append(f"{name}: the {stage} stage was forced on and gave the view nothing: {status.get(stage)}")
    for stage, values in status.items():
        if values.get("mismatched", 0) != 0:
            failures.append(f"{name}: {values['mismatched']} {stage} results differ from the main thread's")
    if status.get("interactions", {}).get("verified", 0) <= 0 and "interactions" in need:
        failures.append(f"{name}: no result was checked")
    return status, failures


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def compare_images(a: Path, b: Path) -> str:
    try:
        from PIL import Image, ImageChops
    except ImportError:
        return "differ"
    with Image.open(a) as first, Image.open(b) as second:
        if first.size != second.size:
            return f"sizes {first.size} and {second.size}"
        difference = ImageChops.difference(first.convert("RGB"), second.convert("RGB"))
        changed = sum(1 for pixel in difference.getdata() if pixel != (0, 0, 0))
        return f"{changed} pixels differ, largest step {max(high for _, high in difference.getextrema())}, box {difference.getbbox()}"


def scene_script(options: argparse.Namespace) -> tuple[str, list[str], list[str]]:
    map_name, setup, frames, views = CASES[options.case]
    script = ["wait 30", "god", "notarget", *setup(), f"wait {frames}"]
    return map_name, script, views or [""]


def mode_toggle(options: argparse.Namespace) -> tuple[dict, list[str]]:
    map_name, script, views = scene_script(options)
    script += ["g_stopTime 1", "wait 20", "rendererFrontEndPrepStatus reset"]
    passes = (("serial", SERIAL), ("parallel", FORCED), ("serial2", SERIAL))
    for index, view in enumerate(views):
        script += [view] if view else []
        script += ["wait 5"]
        for label, settings in passes:
            script += [*settings, "regenerateWorld", "wait 4", "regenerateWorld",
                       f"echo FRONTEND_PASS {index} {label}", "r_showFrontEndDigest 1", "wait 1", "r_showFrontEndDigest 0",
                       f"screenshot screenshots/fe_{index}_{label}.tga", "wait 2"]
    script += ["rendererFrontEndPrepStatus"]
    game, text, failures = run_client(options, options.binary, f"toggle-{tag(options)}", map_name, script)
    need = ("interactions", "surfaces") if options.need_surfaces else ("interactions",)
    status, more = check_status("toggle", text, need)
    failures += more
    report: dict = {"status": status, "views": []}
    for index in range(len(views)):
        shots = {label: game / f"screenshots/fe_{index}_{label}.tga" for label, _ in passes}
        missing = [label for label, path in shots.items() if not path.is_file()]
        if missing:
            failures.append(f"view {index}: no capture from {missing}")
            continue
        hashes = {label: sha256(path) for label, path in shots.items()}
        sections = {}
        for label, _ in passes:
            section = re.search(rf"FRONTEND_PASS {index} {label}\s*\n(.*?)(?=FRONTEND_PASS|\Z)", text, re.S)
            sections[label] = digests(section.group(1)) if section else []
        first = {label: [{k: row[k] for k in ("subview", "view", "ambient", "lights", "lit", "shadows")} for row in rows] for label, rows in sections.items()}
        view = {"captures": hashes, "digest": {label: rows[-1] if rows else None for label, rows in sections.items()}}
        report["views"].append(view)
        if hashes["serial"] != hashes["serial2"]:
            view["control"] = compare_images(shots["serial"], shots["serial2"])
            failures.append(f"view {index}: the serial front end does not repeat its own capture ({view['control']})")
        if hashes["serial"] != hashes["parallel"]:
            view["difference"] = compare_images(shots["serial"], shots["parallel"])
            failures.append(f"view {index}: the parallel capture differs ({view['difference']})")
        if not first["serial"] or first["serial"] != first["parallel"]:
            failures.append(f"view {index}: the draw lists differ: {first['serial']} and {first['parallel']}")
    return report, failures


def jobs_script(options: argparse.Namespace, settings: tuple[str, ...]) -> tuple[str, list[str], int]:
    map_name, script, views = scene_script(options)
    script = [*settings, *script, "rendererFrontEndPrepStatus reset"]
    shots = 0
    for view in views:
        script += [view] if view else []
        for _ in range(options.shots):
            script += [f"wait {options.frames}", "g_stopTime 1", "wait 4", "regenerateWorld", "r_showFrontEndDigest 1", "wait 2",
                       "r_showFrontEndDigest 0", f"screenshot screenshots/fe_{shots}.tga", "g_stopTime 0"]
            shots += 1
    return map_name, script + ["wait 1", "rendererFrontEndPrepStatus"], shots


def mode_jobs(options: argparse.Namespace) -> tuple[dict, list[str]]:
    runs = {}
    failures: list[str] = []
    for label, enable, settings in (("serial", 0, SERIAL), ("jobs", 1, FORCED), ("control", 0, SERIAL)):
        map_name, script, shots = jobs_script(options, settings)
        game, text, more = run_client(options, options.binary, f"jobs-{tag(options)}-{label}", map_name, script,
                                      {"jobs_enable": enable, "bse_enabled": 0})
        failures += more
        runs[label] = (game, digests(text), text)
    status, more = check_status("jobs", runs["jobs"][2], ("interactions", "surfaces") if options.need_surfaces else ("interactions",))
    failures += more

    # Heap calls are not compared: the job service has its own.
    def drawn(row: dict[str, str]) -> dict[str, str]:
        return {k: v for k, v in row.items() if k not in ("alloc", "free")}

    serial, jobs, control = (runs[label][1] for label in ("serial", "jobs", "control"))
    compared = unrepeatable = different = 0
    example = None
    for a, b, c in zip(serial, jobs, control):
        if drawn(a) != drawn(c):
            unrepeatable += 1
        elif drawn(a) == drawn(b):
            compared += 1
        else:
            different += 1
            example = example or (a, b)
    report: dict = {"status": status, "frames": {"serial": len(serial), "jobs": len(jobs), "control": len(control)},
                    "same": compared, "unrepeatable": unrepeatable, "different": different, "captures": []}
    if different:
        failures.append(f"{different} views differ between jobs_enable 0 and 1, first {example}")
    if compared < max(1, len(serial) // 2):
        failures.append(f"only {compared} of {len(serial)} views could be compared ({unrepeatable} are not repeatable)")
    for index in range(shots):
        paths = {label: runs[label][0] / f"screenshots/fe_{index}.tga" for label in runs}
        if not all(path.is_file() for path in paths.values()):
            failures.append(f"capture {index} is missing")
            continue
        hashes = {label: sha256(path) for label, path in paths.items()}
        entry: dict = {"sha256": hashes}
        report["captures"].append(entry)
        if hashes["serial"] != hashes["control"]:
            entry["control"] = compare_images(paths["serial"], paths["control"])
        if hashes["serial"] != hashes["jobs"]:
            entry["difference"] = compare_images(paths["serial"], paths["jobs"])
            if hashes["serial"] == hashes["control"]:
                failures.append(f"capture {index} differs between jobs_enable 0 and 1 ({entry['difference']})")
    if not any(entry["sha256"]["serial"] == entry["sha256"]["jobs"] for entry in report["captures"]):
        failures.append("no capture is the same with jobs_enable 0 and 1")
    return report, failures


def mode_soak(options: argparse.Namespace) -> tuple[dict, list[str]]:
    maps = ("game/airdefense1", "game/hub2", "mp/q4dm1")
    script = [*FORCED, "wait 30"]
    for lap in range(options.laps):
        for name in maps:
            if lap or name != maps[0]:
                script += [f"map {name}", "wait 40"]
            script += ["god", "notarget", *(combat_wave() if name == maps[0] else []), "wait 60",
                       "vid_restart", "wait 40", "regenerateWorld", "wait 20", f"echo FRONTEND_LAP {lap} {name}",
                       "rendererFrontEndPrepStatus"]
    game, text, failures = run_client(options, options.binary, f"soak-{tag(options)}", maps[0], script)
    status, more = check_status("soak", text)
    failures += more
    laps = text.count("FRONTEND_LAP ")
    if laps < options.laps * len(maps):
        failures.append(f"only {laps} of {options.laps * len(maps)} map visits finished")
    return {"status": status, "visits": laps}, failures


def mode_horde(options: argparse.Namespace) -> tuple[dict, list[str]]:
    output = (options.output / f"horde-{tag(options)}").resolve()
    if not options.basepath:
        return {}, ["--basepath is needed for Horde mode"]
    command = [sys.executable, str(ROOT / "tools/tests/mp_horde_smoke.py"), "--runtime-dir", str(options.binary.parent),
               "--basepath", str(options.basepath), "--output-dir", str(output), "--client", "--bots", "2", "--waves", "2",
               "--start-wave", str(options.start_wave), "--wave-seconds", str(options.wave_seconds),
               "--server-set", "net_allowCheats=1", "--server-set", "g_hordeTestTarget=1"]
    settings = {line.split()[0]: line.split()[1] for line in FORCED}
    settings.update({"r_renderApi": options.api, "r_vkRenderThread": options.render_thread, "r_ignoreGLErrors": 0,
                     "r_vkValidation": 0 if options.no_validation else 1, "r_customWidth": options.width,
                     "r_customHeight": options.height, "com_hiddenWindowCap": 0})
    settings.update(pair.split("=", 1) for pair in options.set)
    for key, value in settings.items():
        command += ["--client-set", f"{key}={value}"]
    for line in ("wait 200", "rendererFrontEndPrepStatus reset", "r_showFrontEndDigest 1",
                 *(line for shot in range(6) for line in ("waitMsec 9000", f"screenshot screenshots/fe_{shot}.tga", "rendererFrontEndPrepStatus"))):
        command += ["--client-cmd", line]
    result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=options.timeout)
    log = output / "client/baseoq4/logs/openq4.log"
    text = re.sub(r"\^\d", "", log.read_text(encoding="utf-8", errors="replace")) if log.is_file() else ""
    failures = [f"horde: {line}" for line in dict.fromkeys(line.strip() for line in text.splitlines()
                if any(token in line for token in FAILURE_TOKENS))][:20]
    if result.returncode != 0:
        failures.append(f"horde: the match failed: {result.stdout[-800:]}")
    status, more = check_status("horde", text)
    failures += more
    rows = digests(text)
    largest = max((int(row["entities"]) for row in rows), default=0)
    monsters = re.search(r'"max_client_replicas": (\d+)', result.stdout)
    return {"status": status, "views": len(rows), "most_entities": largest,
            "monsters": int(monsters.group(1)) if monsters else 0}, failures


MODES = {"toggle": mode_toggle, "jobs": mode_jobs, "soak": mode_soak, "horde": mode_horde}


def tag(options: argparse.Namespace) -> str:
    name = f"{options.case}-{options.api}{options.render_thread if options.api == 'vulkan' else ''}"
    return name + (f"-{options.label}" if options.label else "")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, default=ROOT / ".install" / ("openQ4-client_x64.exe" if os.name == "nt" else "openQ4-client_x64"))
    parser.add_argument("--basepath", type=Path, help="Quake 4 install holding q4base (default: found by the engine)")
    parser.add_argument("--mode", choices=sorted(MODES), default="toggle")
    parser.add_argument("--case", choices=sorted(CASES), default="hub2")
    parser.add_argument("--api", choices=("gl", "vulkan"), default="gl")
    parser.add_argument("--render-thread", type=int, choices=(0, 1, 2), default=0)
    parser.add_argument("--set", action="append", default=[], metavar="CVAR=VALUE", help="extra client cvar (repeatable)")
    parser.add_argument("--label", default="", help="name for a run with extra cvars")
    parser.add_argument("--need-surfaces", action="store_true", help="the scene must also share deforms or decals")
    parser.add_argument("--no-validation", action="store_true", help="run Vulkan without its validation layer")
    parser.add_argument("--devmap", action="store_true")
    parser.add_argument("--frames", type=int, default=40, help="jobs: frames before each capture")
    parser.add_argument("--shots", type=int, default=3, help="jobs: captures of each view")
    parser.add_argument("--laps", type=int, default=2, help="soak: times through the maps")
    parser.add_argument("--start-wave", type=int, default=12, help="horde: first wave")
    parser.add_argument("--wave-seconds", type=int, default=30)
    parser.add_argument("--width", type=int, default=960)
    parser.add_argument("--height", type=int, default=540)
    parser.add_argument("--timeout", type=int, default=240)
    parser.add_argument("--output", type=Path, default=ROOT / ".tmp/parallel-frontend")
    options = parser.parse_args()
    options.binary = options.binary.resolve()
    if not options.binary.is_file():
        parser.error(f"no client at {options.binary}")

    report, failures = MODES[options.mode](options)
    report = {"mode": options.mode, "run": tag(options), "set": options.set, **report, "failures": failures}
    path = options.output / f"{options.mode}-{tag(options)}.json"
    path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))
    print(f"renderer_parallel_frontend {options.mode} {tag(options)}: {'FAIL' if failures else 'PASS'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

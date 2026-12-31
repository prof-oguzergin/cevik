"""Shared code of the identity tests: run two ChampSim binaries and compare their complete output."""
import hashlib
import os
import re
import subprocess

TIME = re.compile(rb"\(Simulation time[^)]*\)")  # the only part of the output that depends on the host


def start(binary, config, args, traces, out, env=None, timeout=120):
    """Start one simulation. The text output goes to <out>.txt, the JSON output to <out>.json, and stderr to <out>.err."""
    if os.path.exists(out + ".json"):
        os.unlink(out + ".json")
    command = ["timeout", str(timeout), binary, "--config", config, "--json", out + ".json", *args, *traces]
    return subprocess.Popen(command, stdout=open(out + ".txt", "wb"), stderr=open(out + ".err", "wb"), env={**os.environ, **(env or {})})


def digest(returncode, out):
    """Digest of the text and JSON output, or EXIT<code> if the simulation failed."""
    if returncode != 0:
        return f"EXIT{returncode}"
    text = TIME.sub(b"", open(out + ".txt", "rb").read())
    return hashlib.md5(text + open(out + ".json", "rb").read()).hexdigest()


def run(binary, config, args, traces, out, env=None, timeout=120):
    return digest(start(binary, config, args, traces, out, env, timeout).wait(), out)


def warnings(out):
    """Number of broken promises that the shadow mode reported."""
    return open(out + ".err", encoding="utf8", errors="replace").read().count("[shadow]")

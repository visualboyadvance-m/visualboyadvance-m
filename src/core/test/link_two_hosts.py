#!/usr/bin/env python3
"""Run the link tests ctest knows with their two players on two hosts.

Every link test runner can run one player on this host and the other on
another host (link_remote.h): one run is given --remote-listen ADDR[:PORT],
the other --remote-connect HOST[:PORT], with otherwise the same arguments.
This takes the tests ctest has registered in a build directory, keeps the
ones that can cross hosts -- the network link ("link protocol", --mode
socket and the socket runners), button press mode (--mode buttons) and the
rollback link (--mode rollback); the IPC link is one host's shared memory
-- and runs each with one player here and the other on a peer host reached
over ssh, which needs a build of the same source and the same ROMs.

The arguments' paths are this host's; on the peer they are rewritten: the
source and build directories to the peer's, and any other prefix given with
--map (the ROMs' directory, for one). A peer running Windows (--peer-windows)
gets its commands through PowerShell, which OpenSSH for Windows runs by
default. The listening host must be reachable on PORT to PORT + 2 from the
other; a Windows host should only connect (its firewall asks about any
program that listens on a network address).

Example, this host behind NAT and a Linux server on the Internet listening:

  link_two_hosts.py --build build --peer server.example.org \\
      --peer-build /home/me/vbam/build --peer-source /home/me/vbam/src \\
      --map /home/me/Games=/home/me/vbam/roms \\
      --listen peer --listen-addr 203.0.113.5

and with a Windows laptop on the LAN connecting to this host:

  link_two_hosts.py --build build --peer laptop --peer-windows \\
      --peer-build C:/Users/me/vbam/build --peer-source C:/Users/me/vbam/src \\
      --map /home/me/Games=C:/Users/me/Games \\
      --listen here --listen-addr 192.168.1.10

The network link without rollback waits a round trip for each transfer, so
a game's whole session over it can take hours between two hosts. Such a test
is stopped after --plain-limit seconds and counted as stopped, not failed.

-R and -E select tests by name as ctest's do; --list shows what would run.
Each test's output, both sides, goes to --log-dir.
"""

import argparse
import json
import os
import re
import shlex
import subprocess
import sys
import threading
import time

# The runners, and which of their tests cross hosts.
GAME_RUNNERS = ("emerald_link_runner", "gb_link_runner")


def crosses_hosts(cmd):
    """The runner's index in cmd if the test can cross hosts, else None."""
    for i, arg in enumerate(cmd):
        exe = os.path.basename(arg)
        if exe.endswith(".exe"):
            exe = exe[:-4]
        rest = cmd[i + 1:]

        def opt(name):
            return rest[rest.index(name) + 1] if name in rest[:-1] else None

        if exe in GAME_RUNNERS:
            return i if opt("--mode") in ("socket", "buttons", "rollback") else None
        if exe == "link_rfu_runner":
            return i if opt("--mode") == "socket" else None
        if exe == "link_socket_runner":
            # These two play both ends themselves on one host.
            return None if opt("--test") in ("banner", "bind_conflict", "seats") else i
        if exe == "gb_suite_runner":
            return i if opt("--link") == "socket" else None
    return None


def mode_of(cmd):
    """socket, buttons or rollback: what the test runs the link in."""
    for mode in ("buttons", "rollback"):
        if mode in cmd:
            return mode
    return "socket"


def load_tests(build, regex, exclude):
    out = subprocess.run(["ctest", "--show-only=json-v1"], cwd=build,
                         check=True, capture_output=True, text=True).stdout
    tests = []
    for t in json.loads(out)["tests"]:
        cmd = t.get("command")
        if not cmd:
            continue
        at = crosses_hosts(cmd)
        if at is None:
            continue
        name = t["name"]
        if regex and not re.search(regex, name):
            continue
        if exclude and re.search(exclude, name):
            continue
        props = {p["name"]: p["value"] for p in t.get("properties", [])}
        tests.append({
            "name": name,
            "cmd": cmd[at:],
            "cwd": props.get("WORKING_DIRECTORY", build),
            "timeout": float(props.get("TIMEOUT", 1500)),
            "env": props.get("ENVIRONMENT", []),
        })
    return tests


def cache_value(build, key):
    with open(os.path.join(build, "CMakeCache.txt"), encoding="utf-8") as f:
        for line in f:
            if line.startswith(key + ":"):
                return line.split("=", 1)[1].strip()
    return None


class PathMap:
    """This host's path prefixes to the peer's."""

    def __init__(self, pairs, windows):
        # Longest first, so a build directory inside the source tree wins.
        self.pairs = sorted(pairs, key=lambda p: -len(p[0]))
        self.windows = windows

    def __call__(self, arg):
        for local, peer in self.pairs:
            if arg == local or arg.startswith(local.rstrip("/") + "/"):
                arg = peer + arg[len(local):]
                break
        return arg

    def exe(self, path):
        path = self(path)
        if self.windows and not path.lower().endswith(".exe"):
            path += ".exe"
        return path


def ps_quote(s):
    return "'" + s.replace("'", "''") + "'"


def peer_command(cmd, cwd, env, windows, timeout):
    """The command line ssh runs on the peer."""
    if windows:
        sets = "".join("$env:%s=%s; " % (k, ps_quote(v))
                       for k, v in (e.split("=", 1) for e in env))
        return ("%sSet-Location %s; & %s; exit $LASTEXITCODE"
                % (sets, ps_quote(cwd), " ".join(ps_quote(a) for a in cmd)))
    envs = " ".join(shlex.quote(e) for e in env)
    # macOS has no timeout(1): perl's alarm there (SIGALRM ends the runner).
    # Both exec, so the background job's pid is the runner's.
    limit = ("t() { if command -v timeout >/dev/null 2>&1; then "
             "exec timeout -k 10 \"$@\"; else "
             "exec perl -e 'alarm shift; exec @ARGV or die' \"$@\"; fi; }; ")
    run = "t %d %s%s" % (
        int(timeout), ("env " + envs + " ") if envs else "",
        " ".join(shlex.quote(a) for a in cmd))
    # Without a terminal, ssh going away does not stop the program: it
    # waited for a peer that never came, on the port the next run wanted.
    # Its standard input is ssh's, which closes then (on fd 3: a
    # background job's own standard input is /dev/null).
    return ("%scd %s && exec 3<&0 && { %s </dev/null & p=$!; "
            "{ cat <&3 >/dev/null; kill $p 2>/dev/null; } >/dev/null 2>&1 & "
            "wait $p; rc=$?; exit $rc; }" % (limit, shlex.quote(cwd), run))


def run_test(t, args, paths, port, log_dir):
    """Run one test across the hosts.

    Returns (result, seconds, detail), result being "pass", "FAIL" or
    "stopped" (a test without rollback that took more than --plain-limit).
    """
    here_listens = args.listen == "here"
    connect_to = args.connect_addr or args.listen_addr
    listen_opt = ["--remote-listen", "%s:%d" % (args.listen_addr, port)]
    connect_opt = ["--remote-connect", "%s:%d" % (connect_to, port)]
    timeout = t["timeout"] * args.timeout_scale
    limit = None
    if mode_of(t["cmd"]) == "socket" and 0 < args.plain_limit < timeout:
        limit = args.plain_limit
    extra = []
    exe = os.path.basename(t["cmd"][0])
    if os.path.splitext(exe)[0] in GAME_RUNNERS:
        # Their own watchdog (900 s) would stop a slow game first.
        extra = ["--watchdog", str(int(timeout))]
    local_cmd = t["cmd"] + extra + (listen_opt if here_listens else connect_opt)
    peer_args = [paths.exe(t["cmd"][0])] + [paths(a) for a in t["cmd"][1:]]
    peer_args += extra + (connect_opt if here_listens else listen_opt)
    remote = peer_command(peer_args, paths(t["cwd"]), t["env"],
                          args.peer_windows, timeout)

    env = dict(os.environ)
    for e in t["env"]:
        k, v = e.split("=", 1)
        env[k] = v
    base = os.path.join(log_dir, t["name"])
    with open(base + ".here.log", "w") as here_log, \
            open(base + ".peer.log", "w") as peer_log:
        here_log.write("$ %s\n" % " ".join(shlex.quote(a) for a in local_cmd))
        peer_log.write("$ ssh %s %s\n" % (args.peer, remote))
        here_log.flush()
        peer_log.flush()
        start = time.monotonic()
        # Its standard input stays open until the test is over (see
        # peer_command()).
        peer = subprocess.Popen(["ssh", "-o", "BatchMode=yes", args.peer,
                                 remote], stdin=subprocess.PIPE,
                                stdout=peer_log, stderr=subprocess.STDOUT)
        try:
            here = subprocess.Popen(local_cmd, cwd=t["cwd"], env=env,
                                    stdin=subprocess.DEVNULL, stdout=here_log,
                                    stderr=subprocess.STDOUT)
        except OSError as e:
            here_log.write("cannot start: %s\n" % e)
            peer.stdin.close()
            peer.kill()
            peer.wait()
            return "FAIL", time.monotonic() - start, "cannot start: %s" % e
        codes = {}
        stopped = []

        def stop():
            # The peer's program ends with its standard input.
            if here.poll() is None and peer.poll() is None:
                stopped.append(True)
                here.kill()
                if args.peer_windows:
                    peer.kill()

        limiter = threading.Timer(limit, stop) if limit else None
        if limiter:
            limiter.start()

        def wait(name, p):
            try:
                codes[name] = p.wait(timeout=timeout + 30)
            except subprocess.TimeoutExpired:
                p.kill()
                codes[name] = "timeout"

        waiters = [threading.Thread(target=wait, args=("here", here)),
                   threading.Thread(target=wait, args=("peer", peer))]
        for w in waiters:
            w.start()
        waiters[0].join()
        if limiter:
            limiter.cancel()
        # This side is done: the peer's program is stopped if it still
        # waits (see peer_command()), after a grace period to finish.
        waiters[1].join(timeout=0 if stopped else 60)
        peer.stdin.close()
        waiters[1].join()
        seconds = time.monotonic() - start
    if args.peer_windows and (stopped or codes.get("peer") == "timeout"):
        # Closing ssh does not end the program it started on Windows.
        exe = os.path.splitext(os.path.basename(peer_args[0]))[0]
        subprocess.run(["ssh", "-o", "BatchMode=yes", args.peer,
                        "Stop-Process -Name %s -ErrorAction SilentlyContinue"
                        % ps_quote(exe)], capture_output=True)
    if stopped:
        return "stopped", seconds, "no rollback: over the %d s limit" % limit
    passed = codes.get("here") == 0 and codes.get("peer") == 0
    return "pass" if passed else "FAIL", seconds, "here %s, peer %s" % (codes.get("here"),
                                                 codes.get("peer"))


def main():
    ap = argparse.ArgumentParser(
        description=__doc__.split("\n\n")[0],
        epilog=__doc__[__doc__.index("\n\n") + 2:],
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", required=True, help="this host's build directory")
    ap.add_argument("--source", help="this host's source directory "
                    "(default: the build's CMAKE_HOME_DIRECTORY)")
    ap.add_argument("--peer", required=True, help="the other host, for ssh")
    ap.add_argument("--peer-build", required=True,
                    help="the peer's build directory")
    ap.add_argument("--peer-source", help="the peer's source directory")
    ap.add_argument("--peer-windows", action="store_true",
                    help="the peer runs Windows (PowerShell over ssh)")
    ap.add_argument("--map", action="append", default=[],
                    metavar="LOCAL=PEER", help="another path prefix to rewrite")
    ap.add_argument("--listen", choices=("here", "peer"), required=True,
                    help="which host listens (player 0, the link server)")
    ap.add_argument("--listen-addr", required=True,
                    help="the listening host's IPv4 address, which it binds")
    ap.add_argument("--connect-addr",
                    help="how the connecting host reaches it (default: the "
                    "same address)")
    ap.add_argument("--port", type=int, default=25800,
                    help="first port; each test takes four (default 25800)")
    ap.add_argument("-R", dest="regex", help="only tests whose name matches")
    ap.add_argument("-E", dest="exclude", help="leave out tests whose name "
                    "matches")
    ap.add_argument("--timeout-scale", type=float, default=3.0,
                    help="times each test's ctest TIMEOUT (default 3)")
    ap.add_argument("--plain-limit", type=int, default=300,
                    help="seconds a test of the link without rollback may "
                    "take before it is stopped (default 300; 0: no limit)")
    ap.add_argument("--log-dir", default="link-two-hosts-logs")
    ap.add_argument("--list", action="store_true",
                    help="list the tests that would run")
    args = ap.parse_args()

    build = os.path.abspath(args.build)
    source = args.source or cache_value(build, "CMAKE_HOME_DIRECTORY")
    pairs = [(build, args.peer_build)]
    if source and args.peer_source:
        pairs.append((os.path.abspath(source), args.peer_source))
    for m in args.map:
        local, _, peer = m.partition("=")
        if not peer:
            ap.error("--map wants LOCAL=PEER")
        pairs.append((os.path.abspath(local), peer))
    paths = PathMap(pairs, args.peer_windows)

    tests = load_tests(build, args.regex, args.exclude)
    if args.list:
        for t in tests:
            print("%-50s %s" % (t["name"], mode_of(t["cmd"])))
        print("%d tests" % len(tests))
        return 0
    if not tests:
        print("no tests selected")
        return 1

    # The dump directories ctest makes at configure time, on the peer.
    dumps = sorted({paths(t["cmd"][t["cmd"].index("--dump") + 1])
                    for t in tests if "--dump" in t["cmd"][:-1]})
    if dumps:
        if args.peer_windows:
            mk = "; ".join("New-Item -ItemType Directory -Force %s | Out-Null"
                           % ps_quote(d) for d in dumps)
        else:
            mk = "mkdir -p " + " ".join(shlex.quote(d) for d in dumps)
        made = subprocess.run(["ssh", "-o", "BatchMode=yes", args.peer, mk],
                              capture_output=True, text=True)
        if made.returncode != 0:
            print(made.stdout + made.stderr, end="")
            print("cannot make the dump directories on %s" % args.peer)
            return 1

    os.makedirs(args.log_dir, exist_ok=True)
    failed = []
    stopped = []
    total = time.monotonic()
    for n, t in enumerate(tests):
        # Ports of their own for consecutive tests: a listener just closed
        # can hold its port a while.
        port = args.port + 4 * (n % 16)
        result, seconds, detail = run_test(t, args, paths, port, args.log_dir)
        print("%3d/%d %-50s %-7s %s %7.1f s  %s" % (
            n + 1, len(tests), t["name"], mode_of(t["cmd"]),
            result, seconds, "" if result == "pass" else detail),
            flush=True)
        if result == "FAIL":
            failed.append(t["name"])
        elif result == "stopped":
            stopped.append(t["name"])
    print("\n%d of %d passed in %.0f s" % (
        len(tests) - len(failed) - len(stopped), len(tests),
        time.monotonic() - total))
    for name in stopped:
        print("  stopped: %s" % name)
    for name in failed:
        print("  failed: %s" % name)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

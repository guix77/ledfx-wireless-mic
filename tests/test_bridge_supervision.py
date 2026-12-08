"""Exercise the real Alpine entrypoint with deterministic stand-in processes.

Run with: python3 -m unittest discover -s tests -v
Requires a local Docker daemon. Builds only the bridge image, not the ESP32.
"""

from pathlib import Path
import subprocess
import tempfile
import time
import unittest
import uuid


ROOT = Path(__file__).resolve().parents[1]
IMAGE = "ledfx-wireless-mic-bridge:supervision-test"


def docker(*args):
    return subprocess.check_output(
        ["docker", *args], text=True, stderr=subprocess.STDOUT, timeout=120
    ).strip()


class BridgeSupervisionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        docker("build", "-t", IMAGE, str(ROOT / "docker/ledfx-wireless-mic-bridge/images"))

    def setUp(self):
        # Colima shares /Users by default, but not macOS's /var/folders tempdir.
        self.directory = tempfile.TemporaryDirectory(prefix=".bridge-test-", dir=ROOT)
        self.addCleanup(self.directory.cleanup)
        self.fixture = Path(self.directory.name)
        self.name = "ledfx-bridge-test-" + uuid.uuid4().hex[:12]
        self.write_script("pactl", 'test -f /fixture/ready\n')
        self.write_script(
            "socat",
            'if [ "$SCENARIO" = real-udp ]; then exec /usr/bin/socat "$@"; fi\n'
            'if [ "$SCENARIO" = noisy ]; then\n'
            '  awk \'BEGIN { for (i=0; i<50000; i++) print "repeated test error" }\' >&2\n'
            'fi\n'
            'if [ "$SCENARIO" = socat ]; then sleep 1; exit 9; fi\n'
            '# A TERM-resistant descendant must be cleaned up with its group.\n'
            "(trap '' TERM; while :; do sleep 1; done) &\n"
            'while :; do printf "1234"; sleep 0.05; done\n',
        )
        self.write_script(
            "pacat",
            'case "$SCENARIO" in\n'
            '  pacat) sleep 1; exit 7 ;;\n'
            '  clean) sleep 1; exit 0 ;;\n'
            '  recover) if [ ! -f /tmp/failed-once ]; then\n'
            '    touch /tmp/failed-once; sleep 1; exit 7\n'
            '  fi ;;\n'
            'esac\n'
            'if [ "$SCENARIO" = real-udp ]; then\n'
            '  cat >/tmp/received-audio\n'
            'else\n'
            '  cat >/dev/null\n'
            'fi\n',
        )

    def write_script(self, name, body):
        path = self.fixture / name
        path.write_text("#!/bin/sh\n" + body)
        path.chmod(0o755)

    def start(self, scenario, ready=True):
        if ready:
            (self.fixture / "ready").touch()
        docker(
            "run", "-d", "--init", "--name", self.name,
            "--log-driver", "local", "--log-opt", "max-size=2m",
            "--log-opt", "max-file=3",
            "-v", f"{self.fixture}:/fixture:ro",
            "-e", "PATH=/fixture:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
            "-e", f"SCENARIO={scenario}", IMAGE,
        )
        self.addCleanup(docker, "rm", "-f", self.name)

    def wait_for_log(self, message):
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            output = docker("logs", self.name)
            if message in output:
                return output
            time.sleep(0.1)
        self.fail(f"Missing log {message!r}: {output}")

    def assert_failed(self, message):
        self.wait_for_log(message)
        self.assertEqual(docker("wait", self.name), "1")
        self.assertIn(message, docker("logs", self.name))

    def test_pacat_failure_terminates_container(self):
        self.start("pacat")
        self.assert_failed("pacat exited (status=7)")

    def test_clean_pacat_exit_also_terminates_container(self):
        self.start("clean")
        self.assert_failed("pacat exited (status=0)")

    def test_socat_failure_terminates_container(self):
        self.start("socat")
        self.assert_failed("socat exited (status=9)")

    def test_waits_quietly_for_pulseaudio_then_starts(self):
        self.start("running", ready=False)
        self.wait_for_log("waiting for PulseAudio")
        time.sleep(2.5)
        self.assertEqual(docker("logs", self.name), "bridge: waiting for PulseAudio")
        (self.fixture / "ready").touch()
        self.wait_for_log("starting UDP receiver and pacat")
        self.assertEqual(docker("inspect", "-f", "{{.State.Running}}", self.name), "true")

    def test_failure_cleans_forked_workers_before_backoff(self):
        self.start("pacat")
        self.wait_for_log("pacat exited (status=7)")
        time.sleep(0.5)
        processes = docker("exec", self.name, "ps", "-o", "stat,args")
        self.assertNotIn("/fixture/socat", processes)
        self.assertNotIn("/fixture/pacat", processes)
        self.assertNotIn("sleep 1", processes)
        self.assertEqual(docker("wait", self.name), "1")

    def test_stop_is_clean(self):
        self.start("running")
        self.wait_for_log("starting UDP receiver and pacat")
        docker("stop", "-t", "5", self.name)
        self.assertEqual(docker("inspect", "-f", "{{.State.ExitCode}}", self.name), "0")

    def test_error_storm_is_limited_before_docker_logging(self):
        self.start("noisy")
        self.wait_for_log("further errors rate-limited")
        time.sleep(1)
        output = docker("logs", self.name)
        self.assertEqual(output.count("repeated test error"), 5)
        self.assertLessEqual(len(output.splitlines()), 9)
        self.assertLess(len(output), 2048)

    def send_udp(self):
        docker(
            "exec", self.name, "/bin/bash", "-c",
            'exec 3>/dev/udp/127.0.0.1/12345; '
            'printf -v packet "%01024d" 0; '
            'for ((i=0; i<10000; i++)); do printf "%s" "$packet" >&3; done',
        )

    def test_real_socat_has_no_per_packet_logs_and_recovers_on_consumer_exit(self):
        self.start("real-udp")
        self.wait_for_log("starting UDP receiver and pacat")
        time.sleep(0.3)
        self.send_udp()
        output = docker("logs", self.name)
        self.assertEqual(len(output.splitlines()), 2, output)
        received = docker("exec", self.name, "wc", "-c", "/tmp/received-audio")
        self.assertGreater(int(received.split()[0]), 0)
        # Confirm both the listening parent and its UDP worker exist.
        pids = docker("exec", self.name, "pgrep", "-x", "socat").splitlines()
        self.assertEqual(len(pids), 2)
        # Keep packets arriving while the consumer dies and supervision reacts.
        docker(
            "exec", "-d", self.name, "/bin/bash", "-c",
            'exec 3>/dev/udp/127.0.0.1/12345; printf -v packet "%01024d" 0; '
            'while :; do printf "%s" "$packet" >&3 || exit 0; sleep 0.005; done',
        )
        docker("exec", self.name, "pkill", "-TERM", "-f", "^/bin/sh /fixture/pacat ")
        self.assert_failed("pacat exited (status=143)")
        output = docker("logs", self.name)
        self.assertLess(len(output), 4096)
        self.assertLessEqual(len(output.splitlines()), 15)

    def test_docker_restarts_after_child_failure(self):
        self.start("recover")
        docker("update", "--restart", "unless-stopped", self.name)
        self.wait_for_log("pacat exited (status=7)")
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            count = docker("inspect", "-f", "{{.RestartCount}}", self.name)
            output = docker("logs", self.name)
            if int(count) > 0 and output.count("starting UDP receiver and pacat") >= 2:
                break
            time.sleep(0.1)
        else:
            self.fail("Docker did not restart the failed bridge")
        self.assertGreaterEqual(output.count("waiting for PulseAudio"), 2)
        self.assertEqual(docker("inspect", "-f", "{{.State.Running}}", self.name), "true")


if __name__ == "__main__":
    unittest.main()

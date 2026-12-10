#!/usr/bin/env python3
"""#391: Android/deploy_to_phone.sh died with "JAVA_HOME: unbound variable".

The script picked a JDK by testing whether a Homebrew path existed, then
exported $JAVA_HOME under `set -u`. With no matching path (or a path that
holds the wrong Java) the export blew up. Android/jdk_env.sh now picks a JDK
by the version its java reports and fails with a plain message.

Run from the repo root:
    python3 -m unittest discover -s tools/android-jdk-test
"""

import os
import shutil
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
JDK_ENV = REPO / "Android" / "jdk_env.sh"
DEPLOY = REPO / "Android" / "deploy_to_phone.sh"


def fake_jdk(root: Path, name: str, version: str) -> Path:
    """A java home whose `java -version` reports `version` ("" for no java)."""
    home = root / name
    (home / "bin").mkdir(parents=True, exist_ok=True)
    if version:
        java = home / "bin" / "java"
        java.write_text(
            "#!/bin/sh\n"
            f"echo 'openjdk version \"{version}\" 2026-01-01' >&2\n"
            "echo 'OpenJDK Runtime Environment (fake)' >&2\n"
        )
        java.chmod(0o755)
    return home


def run_jdk_env(env_extra, **kwargs):
    env = {k: v for k, v in os.environ.items() if k != "JAVA_HOME"}
    env.update(env_extra)
    return subprocess.run(
        ["bash", str(JDK_ENV)],
        capture_output=True,
        text=True,
        env=env,
        **kwargs,
    )


class JdkEnvTests(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="melodious-jdk-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        # Nothing outside the fixture may answer: no java_home tool, no
        # Homebrew prefix, no Android Studio under $HOME.
        self.empty = self.tmp / "empty"
        self.empty.mkdir()
        self.isolated = {
            "JAVA_HOME_CMD": str(self.tmp / "no-java-home"),
            "HOMEBREW_PREFIX": str(self.empty),
            "HOME": str(self.empty),
        }

    def test_keeps_an_existing_java_home_that_is_17(self):
        home = fake_jdk(self.tmp, "jdk17", "17.0.9")
        result = run_jdk_env({**self.isolated, "JAVA_HOME": str(home)})
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), str(home))

    def test_keeps_an_existing_java_home_that_is_21(self):
        home = fake_jdk(self.tmp, "jdk21", "21.0.4")
        result = run_jdk_env({**self.isolated, "JAVA_HOME": str(home)})
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), str(home))

    def test_rejects_a_java_home_that_is_not_17_or_21(self):
        # A Homebrew openjdk@21 prefix holding a Java 25 breaks the Kotlin
        # compiler, so the path existing is not enough.
        wrong = fake_jdk(self.tmp, "jdk25", "25.0.5.1")
        good = fake_jdk(self.tmp, "jdk17", "17.0.9")
        result = run_jdk_env({
            **self.isolated,
            "JAVA_HOME": str(wrong),
            "MELODIOUS_JDK_CANDIDATES": f"{wrong}:{good}",
        })
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), str(good))

    def test_rejects_a_directory_without_a_java(self):
        empty_home = fake_jdk(self.tmp, "no-java", "")
        good = fake_jdk(self.tmp, "jdk17", "17.0.9")
        result = run_jdk_env({
            **self.isolated,
            "JAVA_HOME": str(empty_home),
            "MELODIOUS_JDK_CANDIDATES": f"{empty_home}:{good}",
        })
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), str(good))

    def test_asks_the_java_home_tool_when_java_home_is_unset(self):
        home = fake_jdk(self.tmp, "tool17", "17.0.9")
        tool = self.tmp / "java_home"
        tool.write_text(f"#!/bin/sh\n[ \"$1\" = \"-v\" ] && [ \"$2\" = \"17\" ] && echo {home}\nexit 1\n")
        tool.chmod(0o755)
        result = run_jdk_env({**self.isolated, "JAVA_HOME_CMD": str(tool)})
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), str(home))

    def test_falls_back_to_android_studios_jbr(self):
        home = self.tmp / "home"
        jbr = home / "Applications" / "Android Studio.app" / "Contents" / "jbr" / "Contents" / "Home"
        (jbr / "bin").mkdir(parents=True)
        java = jbr / "bin" / "java"
        java.write_text("#!/bin/sh\necho 'openjdk version \"21.0.5\" 2026-01-01' >&2\n")
        java.chmod(0o755)
        result = run_jdk_env({**self.isolated, "HOME": str(home)})
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), str(jbr))

    def test_fails_with_a_plain_message_when_nothing_is_usable(self):
        result = run_jdk_env({**self.isolated, "MELODIOUS_JDK_CANDIDATES": str(self.tmp / "nope")})
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout.strip(), "")
        self.assertIn("Java 17 or Java 21", result.stderr)
        self.assertNotIn("unbound variable", result.stderr)


class DeployScriptTests(unittest.TestCase):
    """The whole script, in a sandbox: no SDK install, no Gradle, no network."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="melodious-deploy-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        self.android = self.tmp / "Android"
        self.android.mkdir()
        shutil.copy2(DEPLOY, self.android / "deploy_to_phone.sh")
        if JDK_ENV.exists():
            shutil.copy2(JDK_ENV, self.android / "jdk_env.sh")
        gradlew = self.android / "gradlew"
        gradlew.write_text(
            "#!/bin/sh\n"
            f"echo \"$JAVA_HOME\" >> {self.tmp / 'java-home-used'}\n"
            "exit 0\n"
        )
        gradlew.chmod(0o755)
        (self.tmp / "sdk" / "platforms" / "android-36").mkdir(parents=True)
        (self.tmp / "bin").mkdir()
        adb = self.tmp / "bin" / "adb"
        adb.write_text("#!/bin/sh\nexit 0\n")
        adb.chmod(0o755)
        (self.tmp / "home").mkdir()

    def deploy(self, extra_env):
        env = {k: v for k, v in os.environ.items() if k != "JAVA_HOME"}
        env.update({
            "PATH": f"{self.tmp / 'bin'}:/usr/bin:/bin",
            "ANDROID_HOME": str(self.tmp / "sdk"),
            "HOME": str(self.tmp / "home"),
        })
        env.update(extra_env)
        return subprocess.run(
            ["bash", str(self.android / "deploy_to_phone.sh"), "--build-only"],
            capture_output=True,
            text=True,
            env=env,
            cwd=self.tmp,
        )

    def test_builds_with_a_jdk_it_found_itself(self):
        home = fake_jdk(self.tmp, "jdk17", "17.0.9")
        result = self.deploy({"MELODIOUS_JDK_CANDIDATES": str(home)})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("unbound variable", result.stdout + result.stderr)
        used = (self.tmp / "java-home-used").read_text().split()
        self.assertTrue(used, "the build must have run")
        self.assertEqual(set(used), {str(home)})

    def test_stops_with_a_message_when_no_jdk_is_installed(self):
        result = self.deploy({"MELODIOUS_JDK_CANDIDATES": str(self.tmp / "nope")})
        self.assertEqual(result.returncode, 1)
        combined = result.stdout + result.stderr
        self.assertNotIn("unbound variable", combined)
        self.assertIn("Java 17 or Java 21", combined)
        self.assertFalse((self.tmp / "java-home-used").exists(), "the build must not start")


if __name__ == "__main__":
    unittest.main()

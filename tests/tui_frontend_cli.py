import os
import re
import subprocess
import sys


def main():
    binary = sys.argv[1]
    environment = {**os.environ, "PREEN_LANG": "en"}
    help_result = subprocess.run([binary, "--help"], capture_output=True, text=True, env=environment)
    assert help_result.returncode == 0, help_result
    assert "--ui" in help_result.stdout, help_result.stdout
    assert "--theme" in help_result.stdout, help_result.stdout
    assert "-v" in help_result.stdout, help_result.stdout

    version_result = subprocess.run([binary, "-v"], capture_output=True, text=True, env=environment)
    assert version_result.returncode == 0, version_result
    assert re.fullmatch(r"preen \d+\.\d+\.\d+(?:[-+][0-9A-Za-z.-]+)?\n", version_result.stdout), repr(
        version_result.stdout
    )
    assert version_result.stderr == "", version_result.stderr
    long_result = subprocess.run([binary, "--version"], capture_output=True, text=True, env=environment)
    assert long_result.returncode == 0, long_result
    assert long_result.stdout == version_result.stdout, (long_result.stdout, version_result.stdout)

    # Version output must not need the user configuration or a translation file.
    isolated_result = subprocess.run(
        [binary, "-v"],
        capture_output=True,
        text=True,
        env={
            **environment,
            "PREEN_CONFIG": "/nonexistent/preen/config.toml",
            "PREEN_LANG": "zz-ZZ",
        },
    )
    assert isolated_result.returncode == 0, isolated_result
    assert isolated_result.stdout == version_result.stdout, isolated_result.stdout

    bad_result = subprocess.run([binary, "--ui=bogus"], capture_output=True, text=True, env=environment)
    assert bad_result.returncode == 2, bad_result
    assert "Unknown frontend" in bad_result.stderr, bad_result.stderr

    extra_result = subprocess.run([binary, "one", "two"], capture_output=True, text=True, env=environment)
    assert extra_result.returncode == 2, extra_result
    assert "--ui" in extra_result.stderr, extra_result.stderr


if __name__ == "__main__":
    main()

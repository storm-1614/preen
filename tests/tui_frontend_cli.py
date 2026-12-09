import os
import subprocess
import sys


def main():
    binary = sys.argv[1]
    help_result = subprocess.run([binary, "--help"], capture_output=True, text=True, env={**os.environ, "PREEN_LANG": "en"})
    assert help_result.returncode == 0, help_result
    assert "--ui" in help_result.stdout, help_result.stdout
    assert "--theme" in help_result.stdout, help_result.stdout

    bad_result = subprocess.run([binary, "--ui=bogus"], capture_output=True, text=True, env={**os.environ, "PREEN_LANG": "en"})
    assert bad_result.returncode == 2, bad_result
    assert "Unknown frontend" in bad_result.stderr, bad_result.stderr

    extra_result = subprocess.run([binary, "one", "two"], capture_output=True, text=True, env={**os.environ, "PREEN_LANG": "en"})
    assert extra_result.returncode == 2, extra_result
    assert "--ui" in extra_result.stderr, extra_result.stderr


if __name__ == "__main__":
    main()

import re
import subprocess
from pathlib import Path

import pytest

from tests.conftest import SAT1_FIRMWARE_SRC
from tests.test_audio_frontend.test_audio_frontend import CC, XMATH, XMATH_INCLUDES, build_xmath

TEST_SRC = Path(__file__).resolve().parent / "speaker_eq_test.c"


@pytest.mark.skipif(CC is None, reason="a host C compiler is required")
@pytest.mark.skipif(not XMATH.is_dir(), reason="lib_xcore_math submodule is not checked out")
def test_speaker_eq_host(tmp_path: Path):
    binary = tmp_path / "speaker_eq_test"
    subprocess.run(
        [
            CC, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror",
            f"-I{SAT1_FIRMWARE_SRC / 'src'}",
            f"-I{XMATH_INCLUDES[0]}",
            str(TEST_SRC),
            str(SAT1_FIRMWARE_SRC / "src" / "audio" / "speaker_eq.c"),
            *(str(o) for o in build_xmath(tmp_path)),
            "-lm",
            "-o", str(binary),
        ],
        check=True,
    )
    result = subprocess.run([str(binary)], capture_output=True, text=True)
    print(result.stdout)
    assert result.returncode == 0, result.stdout


@pytest.mark.skipif(CC is None, reason="a host C compiler is required")
def test_playout_reserve(tmp_path: Path):
    """Processing time up to the reserve leaves no gaps, and the latency is the one documented for hosts."""
    app_conf = (SAT1_FIRMWARE_SRC / "src" / "app_conf.h").read_text()
    reserve = int(re.search(r"#define appconfSPK_PLAYOUT_RESERVE_FRAMES\s+(\d+)", app_conf).group(1))
    speaker = SAT1_FIRMWARE_SRC / "audio_pipelines" / "speaker"
    binary = tmp_path / "playout_timing_test"
    subprocess.run(
        [
            CC, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", f"-DRESERVE={reserve}",
            f"-I{TEST_SRC.parent / 'stubs'}",
            f"-I{SAT1_FIRMWARE_SRC / 'src'}",
            f"-I{speaker}",
            str(TEST_SRC.parent / "playout_timing_test.c"),
            str(speaker / "passthrough" / "speaker_pipeline.c"),
            "-o", str(binary),
        ],
        check=True,
    )

    def run(max_busy: int) -> tuple[int, int]:
        out = subprocess.run([str(binary), str(max_busy)], capture_output=True, text=True, check=True).stdout
        underruns, latency = map(int, out.split())
        return underruns, latency

    underruns, latency = run(reserve)
    assert underruns == 0
    # One block, the reserve and the few samples the first block took to process
    assert 720 + reserve <= latency <= 720 + reserve + 10
    # The test does see gaps when processing takes longer than the reserve
    assert run(reserve + 100)[0] > 0

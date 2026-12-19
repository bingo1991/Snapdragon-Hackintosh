"""在靶机用低电平脉冲核对内置扬声器和 DMIC。只读取驱动统计，不保存录音。"""

import argparse
import array
import json
import math
import os
import plistlib
import re
import statistics
import subprocess
import tempfile
import time
import wave
from pathlib import Path


def audio_status():
    return subprocess.check_output(["sysctl", "-b", "debug.x1e_audio_status"], timeout=2).decode()


def dout_status():
    match = re.search(r"\bdout=(-?\d+)\b", audio_status())
    if not match:
        raise RuntimeError("当前内核没有 SoundWire 限时试用接口")
    return int(match.group(1))


def switch_dout(enable):
    control = 60 if enable else 61
    prefix = [] if os.geteuid() == 0 else ["sudo", "-n"]
    subprocess.run([*prefix, "sysctl", "-w", f"debug.x1e_audio_ctrl={control}"], check=True, timeout=2,
                   stdout=subprocess.DEVNULL)
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        state = dout_status()
        if state == int(enable):
            return
        if state < 0 and enable:
            detail = re.search(r"\bdoutFail=\S+", audio_status().rstrip("\0"))
            raise RuntimeError(f"SoundWire 端口切换失败，dout={state} {detail[0] if detail else ''}")
        time.sleep(0.05)
    raise RuntimeError("SoundWire 状态确认超时")


def levels():
    raw = audio_status()
    if not all(field in raw for field in ("st=70 err=0", "hal=1", "spk(ok=1,run=1", "mic(ok=1,run=1")):
        raise RuntimeError("AudioReach、HAL、播放或采集未就绪")
    counters = [int(value) for value in re.search(r"wr=\d+/(\d+).*rd=\d+/(\d+).*mn=(\d+)", raw).groups()]
    pcm = re.search(r"\bpcmNZ=(\d+)", raw)
    return counters + [int(pcm[1]) if pcm else None]


def check_route():
    info = subprocess.check_output(["system_profiler", "SPAudioDataType", "-xml"], timeout=8)
    devices = plistlib.loads(info)[0]["_items"]
    if not any(device.get("_name") == "Yoga Slim 7x Audio" and
               device.get("coreaudio_default_audio_output_device") == "spaudio_yes"
               for group in devices for device in group.get("_items", [group])):
        raise RuntimeError("需要先选择 Yoga Slim 7x Audio 为默认输出")
    if subprocess.check_output(["osascript", "-e", "output muted of (get volume settings)"],
                               timeout=4).strip() != b"false":
        raise RuntimeError("默认输出已静音")


def sample(seconds):
    end = time.monotonic() + seconds
    values = []
    while time.monotonic() < end:
        values.append(levels())
        time.sleep(0.025)
    return values


def play_probes(folder):
    rate = 48000
    duration = 0.85
    frames = int(rate * duration)
    results = []
    sound = folder / "probe.wav"
    silence = folder / "silence.wav"
    with wave.open(str(silence), "wb") as output:
        output.setparams((2, 2, rate, 0, "NONE", "NONE"))
        output.writeframes(bytes(4 * rate * 15))
    with subprocess.Popen(["afplay", str(silence)]) as keeper:
        try:
            time.sleep(0.6)
            return measure(keeper, sound, frames, rate, results)
        finally:
            if keeper.poll() is None:
                keeper.terminate()
            try:
                keeper.wait(timeout=1)
            except subprocess.TimeoutExpired:
                keeper.kill()


def measure(keeper, sound, frames, rate, results):
    for pitch in (997, 1399, 997):
        if keeper.poll() is not None:
            raise RuntimeError("静音流已停止，采样窗口无效")
        signal = array.array("h")
        for index in range(frames):
            fade = min(1, index / 960, (frames - index - 1) / 960)
            value = int(2800 * fade * math.sin(2 * math.pi * pitch * index / rate))
            signal.extend([value, value])
        with wave.open(str(sound), "wb") as output:
            output.setparams((2, 2, rate, frames, "NONE", "NONE"))
            output.writeframes(signal.tobytes())
        before = sample(0.5)
        with subprocess.Popen(["afplay", str(sound)]) as player:
            try:
                time.sleep(0.21)
                playing = sample(0.54)
                if player.wait(timeout=3):
                    raise RuntimeError("afplay 播放失败")
            finally:
                if player.poll() is None:
                    player.kill()
        time.sleep(0.18)
        after = sample(0.5)
        quiet, tone, tail = [statistics.median(row[2] for row in phase)
                             for phase in (before, playing, after)]
        ratio = tone / max(1, quiet, tail)
        written, read = [playing[-1][field] - playing[0][field] for field in (0, 1)]
        nonzero = playing[-1][3] - playing[0][3] if playing[0][3] is not None else None
        results.append(dict(hz=pitch, before=quiet, tone=tone, after=tail,
                            ratio=round(ratio, 2), writes=written, reads=read,
                            nonzero_periods=nonzero,
                            detected=ratio >= 2 and written > 0 and read > 0 and nonzero != 0))
    print(json.dumps(results, indent=2))
    return 0 if all(result["detected"] for result in results) else 1


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--dout", action="store_true", help="限时试用双主控端口配置，退出时恢复")
    args = parser.parse_args()
    check_route()
    with tempfile.TemporaryDirectory() as directory:
        if not args.dout:
            raise SystemExit(play_probes(Path(directory)))
        if dout_status() != 0:
            raise RuntimeError("已有试用或未清除的回滚状态，保留现场")
        try:
            switch_dout(True)
            result = play_probes(Path(directory))
            if dout_status() != 1:
                raise RuntimeError("SoundWire 配置提前回滚，采样无效")
            raise SystemExit(result)
        finally:
            switch_dout(False)

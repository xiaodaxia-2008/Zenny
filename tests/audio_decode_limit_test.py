import pathlib
import shutil
import subprocess
import sys
import tempfile

ffmpeg = shutil.which("ffmpeg")
if not ffmpeg:
    sys.exit(77)
with tempfile.TemporaryDirectory(prefix="zenny-audio-limit-") as directory:
    mp3 = pathlib.Path(directory) / "stereo.mp3"
    subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi",
                    "-i", "sine=frequency=440:sample_rate=48000:duration=1",
                    "-ac", "2", "-c:a", "libmp3lame", str(mp3)], check=True)
    subprocess.run([sys.argv[1], str(mp3), "mp3"], check=True)
    m4a = pathlib.Path(directory) / "stereo.m4a"
    subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi",
                    "-i", "sine=frequency=440:sample_rate=48000:duration=1",
                    "-ac", "2", "-c:a", "aac", str(m4a)], check=True)
    subprocess.run([sys.argv[1], str(m4a), "fallback"], check=True)
    for duration, expectation in ((600, "valid"), (601, "over")):
        audio = pathlib.Path(directory) / f"{duration}.flac"
        subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-y", "-f", "lavfi",
                        "-i", "anullsrc=r=16000:cl=mono", "-t", str(duration),
                        "-c:a", "flac", str(audio)], check=True)
        subprocess.run([sys.argv[1], str(audio), expectation], check=True)

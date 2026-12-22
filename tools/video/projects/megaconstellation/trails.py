"""Photo-mode subs -> a growing star and satellite trail clip (star-trail "lighten" stacking: the sky stays dark, the trails stay).

    python trails.py <folder of sub_*.fits> <out.mp4> [frames per sub, 2] [trim: match the app frame of fov=62, 1]

Every trail keeps the brightest value it ever had; the background is the mean sky. The last frames hold the finished picture.
"""
import glob, math, subprocess, sys
import numpy as np
PED, W, H = 128.0, 1500, 1000
TRAIL = 0.011                      # brightness of the trails against the sky's 0.042


def read(p):
    b = open(p, "rb").read()
    e = 0
    while b[e:e + 8] != b"END     ": e += 80
    off = (e // 2880 + 1) * 2880
    a = np.frombuffer(b, ">i2", 3 * W * H, off).astype(np.float32) + 32768 - PED
    return a.reshape(3, H, W)[:, ::-1].transpose(1, 2, 0)      # row 1 of a FITS is the bottom


def main():
    subs = sorted(glob.glob(sys.argv[1] + "/sub_*.fits")); out = sys.argv[2]
    per = int(sys.argv[3]) if len(sys.argv) > 3 else 2
    # the app frame (vertical 62 deg, 16:9) inside the lens's 36 mm / 14 mm frame
    half = math.tan(math.radians(31)) / (18 / 14) * (W / 2)
    y0, y1, x0, x1 = (int(round(v)) for v in (H / 2 - half, H / 2 + half, W / 2 - half * 16 / 9, W / 2 + half * 16 / 9))
    cut = lambda a: a[y0:y1, x0:x1]
    some = np.stack([cut(read(p)) for p in subs[::max(1, len(subs) // 40)]])
    top = some[:, : (y1 - y0) // 2]
    noise = 1.48 * np.median(np.abs(top[1:] - top[:-1] - np.median(top[1:] - top[:-1]))) / math.sqrt(2)      # of one sub, in the sky
    med = np.median(some, axis=0); keep = np.abs(some - med) < 3 * noise + 0.1 * med
    med = np.where(keep, some, 0).sum(axis=0) / np.maximum(keep.sum(axis=0), 1)      # the sky and the land without trails
    sky = np.median(med[: med.shape[0] // 2], axis=(0, 1))
    gain = sky.mean() / sky * np.array([0.95, 0.98, 1.08])       # the sky neutral, a little blue
    mid = cut(read(subs[len(subs) // 2])) - med; hot = mid.max(axis=2) > 10 * noise       # the colour of the trails: nearly white, a little warm
    tint = mid[hot].mean(axis=0); tgain = tint.mean() / tint * np.array([1.03, 1.0, 0.95])
    def tone(t):
        v = np.maximum((med * gain * 0.042 + t * tgain * TRAIL) / sky.mean(), 0)      # sky = 0.042
        lum = v.max(axis=2, keepdims=True); k = np.log1p(9 * lum) / np.log1p(9 * 3.0) / np.maximum(lum, 1e-6)
        return np.clip(np.clip(v * k, 0, 1) ** 0.95 * 255, 0, 255).astype(np.uint8)
    h, w = y1 - y0, x1 - x0
    ff = subprocess.Popen(["ffmpeg", "-v", "error", "-y", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", f"{w}x{h}", "-r", "60", "-i", "-", "-vf",
                           "scale=1280:720:flags=lanczos,format=yuv420p", "-c:v", "libx264", "-preset", "fast", "-crf", "14", out], stdin=subprocess.PIPE)
    trail = np.zeros_like(med); prev = tone(trail).astype(np.float32); n = 0
    for p in subs:
        trail = np.maximum(trail, np.maximum(cut(read(p)) - med - 4.5 * noise, 0))
        cur = tone(trail).astype(np.float32)
        for i in range(1, per + 1):
            ff.stdin.write((prev + (cur - prev) * i / per + 0.5).astype(np.uint8).tobytes()); n += 1
        prev = cur
    ff.stdin.close(); ff.wait()
    print(f"{out}: {len(subs)} subs, {n} frames, cut {w}x{h}, sky level {sky.round(1)}, noise {noise:.1f}, mean of the last frame {prev.mean():.1f}, of the first {tone(np.zeros_like(med)).mean():.1f}")


main()

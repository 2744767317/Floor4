# -*- coding: utf-8 -*-
import glob
import os
import re
import time
import traceback

import numpy as np

# =========================================================
# 路径：按需改这里
# =========================================================
ROOT = r"/data_16t/wxl/flat_correction_new/多点增益校正"
WORK_DIR = os.path.join(ROOT, "multipoint_compare_out")

TEN_FLAT_ROOT = r"/data_16t/wxl/flat_correction_new/data/ten_flat"
OBJECT_RAW_DIR = r"/data_16t/wxl/flat_correction_new/data/Walnut_65kV_80uA_126.8mm_720_Al2mm"

# =========================================================
# 原始数据
# =========================================================
NUM_ANGLES = 720
NUM_ROWS = 2048
NUM_COLS = 2048
RAW_DTYPE = "uint16"
HEADER_BYTES = 0
ENDIAN = "<"
RAW_PATTERNS = ["*.raw", "*.RAW", "*.bin", "*.BIN", "*.dat", "*.DAT"]
IGNORE_TOP_ROWS = 100          # 计算显示窗宽时忽略顶部若干行
EPS = 1e-6
CLIP_MAX_TRANS = 1.0
MP_MIN_DELTA = 1e-6            # 相邻两档像素强度差 <= 该值视为退化像素, 该段取 G=1

# =========================================================
# 对比图设置
# =========================================================
SHOW_ANGLE_INDEX = 0           # 投影对比使用第几个角度
RECON_ROW = 1020               # 重建对比使用的 detector row
DO_RECON_COMPARE = True        # False 则只出投影对比
DISPLAY_PCT_LOW = 0.5          # 投影(原始强度, 不取对数)窗宽: 以"校正后"图的百分位确定, 前后共用同一窗
DISPLAY_PCT_HIGH = 99.8
PROJ_WIN_FIXED = None          # 想手动指定投影窗宽窗位时填 (vmin, vmax), 单位同raw强度, 如 (3000, 45000); None 则用百分位
RECON_PCT_LOW = 2.0            # 重建窗宽: 以"校正后"切片在圆形FOV内的百分位确定
RECON_PCT_HIGH = 99.8
RECON_ZOOM_FRAC = 0.40         # 第3行: 中心放大区域占切片边长的比例(环伪影以旋转中心为圆心)
FIG_DPI = 130
SAVE_RECON_NPY = True

# =========================================================
# LEAP 几何参数 (同你的教师代码, fast_single_row: 单 row 当作中心 2D sinogram 近似)
# =========================================================
ANGULAR_RANGE_DEG = 360.0
START_ANGLE_DEG = 0.0
PIXEL_HEIGHT = 0.075
PIXEL_WIDTH = 0.075
SOD = 126.8
SDD = 350.0
CENTER_COL_OFFSET_PX = 0.0
TAU_MM = 0.260
TILT_DEG = 0.0

NUM_X = 512
NUM_Y = 512
NUM_Z = 1
VOXEL_W = 0.075
VOXEL_H = 0.075
OFFSET_X = 0.0
OFFSET_Y = 0.0
OFFSET_Z = 0.0
GPU_ID = 0
DO_FLIP_AXIS1 = False          # 翻转 detector 列方向

# =========================================================
# 缓存
# =========================================================
REUSE_IF_EXISTS = False        # True 且 FORCE_REBUILD=False 时复用平均后的开场图缓存
FORCE_REBUILD = True


# =========================================================
# 文件读取
# =========================================================
def _natural_key(s):
    return [int(t) if t.isdigit() else t.lower() for t in re.split(r"(\d+)", s)]


def list_raw_files(directory):
    files = []
    for p in RAW_PATTERNS:
        files += glob.glob(os.path.join(directory, p))
    return sorted(set(files), key=lambda p: _natural_key(os.path.basename(p)))


def _np_dtype():
    return np.dtype(RAW_DTYPE).newbyteorder(ENDIAN)


def _check_size(path):
    need = HEADER_BYTES + NUM_ROWS * NUM_COLS * _np_dtype().itemsize
    size = os.path.getsize(path)
    if size < need:
        raise ValueError(f"{path}: 文件 {size} 字节 < 期望 {need} 字节 "
                         f"(rows={NUM_ROWS}, cols={NUM_COLS}, {RAW_DTYPE}, header={HEADER_BYTES})")


def read_frame(path):
    _check_size(path)
    a = np.fromfile(path, dtype=_np_dtype(), count=NUM_ROWS * NUM_COLS, offset=HEADER_BYTES)
    return a.reshape(NUM_ROWS, NUM_COLS).astype(np.float32)


def read_row(path, row):
    """只读一行(memmap), 用于快速取 720 个角度的同一 detector row"""
    mm = np.memmap(path, dtype=_np_dtype(), mode="r", offset=HEADER_BYTES, shape=(NUM_ROWS, NUM_COLS))
    out = np.array(mm[row], dtype=np.float32)
    del mm
    return out


# =========================================================
# 开场图像: 每个子文件夹取平均
# =========================================================
def load_flat_levels():
    subs = sorted([d for d in os.listdir(TEN_FLAT_ROOT) if os.path.isdir(os.path.join(TEN_FLAT_ROOT, d))],
                  key=_natural_key)
    if not subs:
        raise ValueError(f"{TEN_FLAT_ROOT} 下没有子文件夹")
    os.makedirs(WORK_DIR, exist_ok=True)
    cache = os.path.join(WORK_DIR, "flat_levels_cache.npz")
    names, imgs, nfr = [], [], []

    if REUSE_IF_EXISTS and not FORCE_REBUILD and os.path.isfile(cache):
        z = np.load(cache, allow_pickle=False)
        if list(z["names"]) == subs and tuple(z["shape"]) == (NUM_ROWS, NUM_COLS):
            print(f"复用开场图缓存: {cache}")
            names, nfr = list(z["names"]), list(z["nframes"])
            imgs = [z["imgs"][i] for i in range(len(names))]

    if not imgs:
        for d in subs:
            files = list_raw_files(os.path.join(TEN_FLAT_ROOT, d))
            if not files:
                print(f"[跳过] {d}: 没有 raw 文件")
                continue
            acc = np.zeros((NUM_ROWS, NUM_COLS), np.float64)
            for f in files:
                _check_size(f)
                acc += np.fromfile(f, dtype=_np_dtype(), count=NUM_ROWS * NUM_COLS,
                                   offset=HEADER_BYTES).reshape(NUM_ROWS, NUM_COLS)
            imgs.append((acc / len(files)).astype(np.float32))
            names.append(d)
            nfr.append(len(files))
            print(f"  平均 {d}: {len(files)} 帧")
        np.savez(cache, names=np.array(names), nframes=np.array(nfr), shape=np.array([NUM_ROWS, NUM_COLS]),
                 imgs=np.stack(imgs))

    mus = [float(im.mean(dtype=np.float64)) for im in imgs]
    order = np.argsort(mus)
    names = [names[i] for i in order]
    nfr = [nfr[i] for i in order]
    imgs = [imgs[i] for i in order]
    mus = [mus[i] for i in order]
    if len(imgs) < 2:
        raise ValueError("至少需要 2 档开场图像")
    for a, b, na, nb in zip(mus[:-1], mus[1:], names[:-1], names[1:]):
        if b <= a:
            raise ValueError(f"两档开场平均强度相同: {na} / {nb}")
    print(f"共 {len(imgs)} 档开场图像 (按平均强度升序):")
    for i, (n, k, m) in enumerate(zip(names, nfr, mus)):
        print(f"  {i + 1:2d}. {n:<30s} {k:4d} 帧   μ = {m:.3f}")
    if mus[0] > 0.05 * mus[-1]:
        print("[警告] 最低档平均强度超过最高档的 5%, 它可能不是 0 µA 暗场; 论文方法要求最低点为暗场")
    if len(imgs) < 7:
        print(f"[提示] 论文建议至少 7 档开场图像, 当前 {len(imgs)} 档")
    return names, imgs, mus


# =========================================================
# 多点分段线性校正 (论文式 1-3)
# =========================================================
class MultiPointFlatField:
    """level_images: N 个同尺寸 2D 数组(升序); level_means: 对应全图平均强度 μ"""

    def __init__(self, level_images, level_means, min_delta=MP_MIN_DELTA):
        N = len(level_images)
        H, W = level_images[0].shape
        self.N, self.H, self.W = N, H, W
        self.mu = np.asarray(level_means, np.float64)
        self.G = np.empty((N - 1, H, W), np.float32)
        self.O = np.empty((N - 1, H, W), np.float32)
        self.thresholds = [np.asarray(level_images[k], np.float32) for k in range(1, N - 1)]
        self.degenerate = np.zeros((H, W), bool)
        for k in range(N - 1):
            d_mu = self.mu[k + 1] - self.mu[k]
            d_i = np.asarray(level_images[k + 1], np.float64) - level_images[k]
            ok = d_i > min_delta                                        # 式(1)分母必须为正
            g = np.where(ok, d_mu / np.where(ok, d_i, 1.0), 1.0)
            self.G[k] = g
            self.O[k] = self.mu[k + 1] - g * np.asarray(level_images[k + 1], np.float64)   # 式(2)
            self.degenerate |= ~ok
        self._ii = np.arange(H)[:, None]
        self._jj = np.arange(W)[None, :]

    def correct(self, v):
        """v: (H,W) 或 (A,H,W); 式(3): I_C = I_R * G_k + O_k"""
        v = np.asarray(v, np.float32)
        if v.shape[-2:] != (self.H, self.W):
            raise ValueError(f"尺寸不一致: {v.shape} vs {(self.H, self.W)}")
        idx = np.zeros(v.shape, np.intp)
        for t in self.thresholds:          # 越过 I_k(x,y) 就进入下一段; 低于最低/高于最高档按首/末段外推
            idx += (v >= t)
        g = self.G[idx, self._ii, self._jj]
        o = self.O[idx, self._ii, self._jj]
        return v * g + o


def to_attenuation(trans):
    return -np.log(np.clip(trans, EPS, CLIP_MAX_TRANS)).astype(np.float32)


# =========================================================
# LEAP 重建 (失败时返回 None, 只出投影对比)
# =========================================================
def leap_recon_pair(sinos):
    """sinos: [attenuation sinogram (A, cols), ...] -> 对应的重建切片列表"""
    from leapctype import tomographicModels
    leap = tomographicModels()
    A = sinos[0].shape[0]
    phis = (START_ANGLE_DEG + np.arange(A) * ANGULAR_RANGE_DEG / A).astype(np.float32)
    center_col = (NUM_COLS - 1) / 2.0 + CENTER_COL_OFFSET_PX
    leap.set_conebeam(A, 1, NUM_COLS, PIXEL_HEIGHT, PIXEL_WIDTH, 0.0, center_col, phis, SOD, SDD)
    if TAU_MM and hasattr(leap, "set_tau"):
        leap.set_tau(TAU_MM)
    if TILT_DEG and hasattr(leap, "set_tiltAngle"):
        leap.set_tiltAngle(TILT_DEG)
    leap.set_volume(NUM_X, NUM_Y, NUM_Z, VOXEL_W, VOXEL_H, OFFSET_X, OFFSET_Y, OFFSET_Z)
    if hasattr(leap, "set_gpu"):
        leap.set_gpu(GPU_ID)
    elif hasattr(leap, "set_GPU"):
        leap.set_GPU(GPU_ID)
    out = []
    for s in sinos:
        if DO_FLIP_AXIS1:
            s = s[:, ::-1]
        g = np.ascontiguousarray(s[:, None, :], np.float32)
        f = leap.allocate_volume()
        leap.FBP(g, f)
        out.append(np.array(f[0], np.float32))
    return out


# =========================================================
# 画图
# =========================================================
def _window(img, plo, phi, mask=None, skip_top=0):
    a = img[skip_top:] if mask is None else img[mask]
    return float(np.percentile(a, plo)), float(np.percentile(a, phi))


def make_figure(proj_before, proj_after, rec_before, rec_after, info, out_png):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    rows = 1 if rec_before is None else 3
    fig, axes = plt.subplots(rows, 3, figsize=(18, 6 * rows), squeeze=False)

    def show(ax, img, vmin, vmax, title, cmap="gray"):
        im = ax.imshow(img, cmap=cmap, vmin=vmin, vmax=vmax, interpolation="nearest")
        ax.set_title(title, fontsize=12)
        ax.axis("off")
        fig.colorbar(im, ax=ax, fraction=0.046, pad=0.02)

    # --- 行1: 投影 ---
    if PROJ_WIN_FIXED is not None:
        vmin, vmax = PROJ_WIN_FIXED
    else:
        vmin, vmax = _window(proj_after, DISPLAY_PCT_LOW, DISPLAY_PCT_HIGH, skip_top=IGNORE_TOP_ROWS)
    show(axes[0, 0], proj_before, vmin, vmax,
         f"Projection #{info['angle']}: BEFORE (raw, no gain correction)\nwindow [{vmin:.1f}, {vmax:.1f}]")
    show(axes[0, 1], proj_after, vmin, vmax,
         f"Projection #{info['angle']}: AFTER (multi-point, {info['N']} levels)\nwindow [{vmin:.1f}, {vmax:.1f}]")
    d = proj_before - proj_after
    dv = float(np.percentile(np.abs(d[IGNORE_TOP_ROWS:]), 99.5)) or 1e-6
    show(axes[0, 2], d, -dv, dv, f"Difference (raw - corrected)\nwindow [{-dv:.1f}, {dv:.1f}]", cmap="coolwarm")

    # --- 行2/3: 重建 ---
    if rec_before is not None:
        ny, nx = rec_after.shape
        yy, xx = np.ogrid[:ny, :nx]
        mask = (yy - ny / 2.0) ** 2 + (xx - nx / 2.0) ** 2 <= (0.45 * min(ny, nx)) ** 2
        rmin, rmax = _window(rec_after, RECON_PCT_LOW, RECON_PCT_HIGH, mask=mask)
        show(axes[1, 0], rec_before, rmin, rmax, f"Recon row {info['row']}: BEFORE (raw, scalar-normalized only)")
        show(axes[1, 1], rec_after, rmin, rmax, "Recon: AFTER (multi-point)")
        rd = rec_before - rec_after
        rdv = float(np.percentile(np.abs(rd[mask]), 99.5)) or 1e-9
        show(axes[1, 2], rd, -rdv, rdv, "Recon difference (before - after)", cmap="coolwarm")

        h = int(RECON_ZOOM_FRAC * min(ny, nx) / 2)
        sl = (slice(ny // 2 - h, ny // 2 + h), slice(nx // 2 - h, nx // 2 + h))
        zmask = mask[sl]
        zmin, zmax = _window(rec_after[sl], RECON_PCT_LOW, RECON_PCT_HIGH, mask=zmask)
        show(axes[2, 0], rec_before[sl], zmin, zmax, "Center zoom: BEFORE")
        show(axes[2, 1], rec_after[sl], zmin, zmax, "Center zoom: AFTER")
        zd = float(np.percentile(np.abs(rd[sl]), 99.5)) or 1e-9
        show(axes[2, 2], rd[sl], -zd, zd, "Center zoom: difference", cmap="coolwarm")

    fig.suptitle("Multi-point piecewise-linear flat-field correction (Lifton & Liu 2019)", fontsize=14, y=0.995)
    fig.tight_layout(rect=[0, 0, 1, 0.96])
    fig.savefig(out_png, dpi=FIG_DPI)
    plt.close(fig)


# =========================================================
# 主流程
# =========================================================
def main():
    t0 = time.time()
    os.makedirs(WORK_DIR, exist_ok=True)

    names, imgs, mus = load_flat_levels()
    flat_top = imgs[-1]

    obj_files = list_raw_files(OBJECT_RAW_DIR)
    if not obj_files:
        raise ValueError(f"{OBJECT_RAW_DIR} 中没有 raw 文件")
    if len(obj_files) != NUM_ANGLES:
        print(f"[警告] 物体投影文件数 {len(obj_files)} != NUM_ANGLES {NUM_ANGLES}, 以实际文件数为准")
    n_ang = len(obj_files)
    ai = min(max(SHOW_ANGLE_INDEX, 0), n_ang - 1)

    # ---------- 单张投影 ----------
    print("构建多点校正参数(整幅)...")
    mp = MultiPointFlatField(imgs, mus)
    nd = int(mp.degenerate.sum())
    if nd:
        print(f"[警告] {nd} 个像素({nd / mp.degenerate.size:.4%})相邻档间响应不递增(死点/饱和/噪声), 对应段取 G=1")

    raw = read_frame(obj_files[ai])
    i_c = mp.correct(raw)
    ratio = float(np.percentile(raw[IGNORE_TOP_ROWS:], 99.5) / max(np.percentile(flat_top[IGNORE_TOP_ROWS:], 99.5), 1e-6))
    print(f"物体投影空气区强度 / 最高档开场 ≈ {ratio:.3f}  (应接近 1; 差距大说明最高档不是物体扫描条件)")
    # 投影显示: 校正前=原始强度, 校正后=多点校正后的强度 I_C (均不取对数、不归一化、不截断)
    proj_before = raw
    proj_after = i_c.astype(np.float32)
    del mp

    # ---------- 单层重建 ----------
    rec_before = rec_after = None
    if DO_RECON_COMPARE:
        try:
            r = RECON_ROW
            print(f"读取 {n_ang} 个角度的 row {r} ...")
            sino_raw = np.stack([read_row(f, r) for f in obj_files])[:, None, :]       # (A,1,W)
            row_levels = [im[r:r + 1] for im in imgs]
            mp_row = MultiPointFlatField(row_levels, mus)
            scale = mus[-1] - mus[0]
            s_before = to_attenuation((sino_raw - mus[0]) / scale)[:, 0, :]      # 仅全局标量归一化, 无逐像素校正
            s_after = to_attenuation((mp_row.correct(sino_raw) - mus[0]) / scale)[:, 0, :]
            print("LEAP 重建...")
            rec_before, rec_after = leap_recon_pair([s_before, s_after])
            if SAVE_RECON_NPY:
                np.save(os.path.join(WORK_DIR, "recon_before_raw.npy"), rec_before)
                np.save(os.path.join(WORK_DIR, "recon_after_multipoint.npy"), rec_after)
                np.save(os.path.join(WORK_DIR, "sino_before_raw.npy"), s_before)
                np.save(os.path.join(WORK_DIR, "sino_after_multipoint.npy"), s_after)
        except Exception as e:
            print(f"[警告] 重建对比失败, 仅输出投影对比: {type(e).__name__}: {e}")
            traceback.print_exc()
            rec_before = rec_after = None

    out_png = os.path.join(WORK_DIR, "compare_before_after_multipoint.png")
    make_figure(proj_before, proj_after, rec_before, rec_after,
                dict(angle=ai, N=len(imgs), row=RECON_ROW), out_png)
    print(f"完成 ({time.time() - t0:.1f}s), 对比图: {out_png}")


if __name__ == "__main__":
    main()

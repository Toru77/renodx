#!/usr/bin/env python3
"""Evaluate LDR-FLIP error between a reference PNG and a test PNG."""

import argparse
import sys

import flip_evaluator as flip
import numpy as np
from PIL import Image


def load_rgb(path: str) -> np.ndarray:
    img = Image.open(path).convert("RGB")
    return np.asarray(img, dtype=np.float32) / 255.0


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Compute NVIDIA LDR-FLIP metrics and Magma heatmap PNG."
    )
    parser.add_argument("reference", help="Path to reference PNG image.")
    parser.add_argument("test", help="Path to test PNG image.")
    parser.add_argument("out_heatmap", help="Output path for FLIP Magma heatmap PNG.")
    args = parser.parse_args()

    ref = load_rgb(args.reference)
    test = load_rgb(args.test)
    if ref.shape != test.shape:
        # Resize test to reference dimensions if water layer differs in resolution.
        test_img = Image.open(args.test).convert("RGB").resize((ref.shape[1], ref.shape[0]), Image.BILINEAR)
        test = np.asarray(test_img, dtype=np.float32) / 255.0

    flip_map, mean_err, _ = flip.evaluate(ref, test, "LDR")
    flip_2d = np.squeeze(np.asarray(flip_map, dtype=np.float32))
    if flip_2d.ndim == 3:
        flip_2d = flip_2d[..., 0]
    flat = flip_2d.reshape(-1)
    sorted_vals = np.sort(flat)
    cumsum = np.cumsum(sorted_vals)
    total = float(cumsum[-1])
    if total > 0.0:
        idx = int(np.searchsorted(cumsum, 0.5 * total))
        weighted_median = float(sorted_vals[min(idx, len(sorted_vals) - 1)])
    else:
        weighted_median = 0.0
    q1 = float(np.percentile(flat, 25))
    q3 = float(np.percentile(flat, 75))
    max_err = float(np.max(flat))

    print(f"mean={mean_err:.6f}")
    print(f"weighted_median={weighted_median:.6f}")
    print(f"q1={q1:.6f}")
    print(f"q3={q3:.6f}")
    print(f"max={max_err:.6f}")

    # Convert FLIP error map [0..1] to Magma RGB PNG using matplotlib or flip_evaluator LUT.
    magma_rgb = None
    if hasattr(flip, "index_to_color"):
        try:
            candidate = np.asarray(flip.index_to_color(flip_2d))
            if candidate.ndim == 3 and candidate.shape[-1] == 3:
                magma_rgb = candidate if candidate.dtype == np.uint8 else (np.clip(candidate, 0.0, 1.0) * 255.0).astype(np.uint8)
        except Exception:
            magma_rgb = None
    if magma_rgb is None:
        try:
            import matplotlib.cm as cm
            magma_rgb = (cm.magma(np.clip(flip_2d, 0.0, 1.0))[..., :3] * 255.0).astype(np.uint8)
        except Exception:
            gray = (np.clip(flip_2d, 0.0, 1.0) * 255.0).astype(np.uint8)
            magma_rgb = np.stack([gray, gray, gray], axis=-1)

    Image.fromarray(magma_rgb).save(args.out_heatmap)
    return 0


if __name__ == "__main__":
    sys.exit(main())

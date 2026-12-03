"""Exercise all six conversions on one reference and measure the resulting surfaces."""

from __future__ import annotations

import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

import numpy as np
from PIL import Image, ImageDraw

from head_geometry import Frame, Mesh, Surface, length, same_indexed_topology, triangle_normals, wrap, write_obj
from head_morphs import preserve_poses, read_morphs
from wrap_head import Head, convert, landmarks, load_head, read_mesh


def sample_surface(mesh: Mesh) -> tuple[np.ndarray, np.ndarray]:
    faces = mesh.vertices[mesh.triangles]
    weights = np.array([[1/3, 1/3, 1/3], [0.7, 0.15, 0.15], [0.15, 0.7, 0.15], [0.15, 0.15, 0.7]])
    samples = np.einsum("kj,ijc->ikc", weights, faces).reshape(-1, 3)
    return samples, np.repeat(length(triangle_normals(faces)), len(weights))


def measures(reference: Head, result: Mesh) -> dict[str, dict[str, float]]:
    """Use the same spatial regions on both surfaces and weight samples by area."""
    mesh = reference.neutral

    def point(name: str) -> np.ndarray:
        return mesh.vertices[reference.landmarks[name]]

    chin = point("chin")
    nose = point("nose_tip")
    lips = (point("upper_lip_center") + point("lower_lip_center")) * 0.5
    eyes = (point("left_eye_inner") + point("right_eye_inner")) * 0.5
    half_width = (mesh.vertices[:, 0].max() - mesh.vertices[:, 0].min()) * 0.5
    eye_x_low = min(abs(point("left_eye_inner")[0]), abs(point("right_eye_inner")[0]))
    eye_x_high = max(abs(point("left_eye_outer")[0]), abs(point("right_eye_outer")[0]))
    lip_x = max(abs(point("left_mouth")[0]), abs(point("right_mouth")[0]))
    forward = chin[1] - 0.7 * half_width

    def distances(a: Mesh, b: Mesh) -> dict[str, tuple[float, float]]:
        points, area = sample_surface(a)
        x, y, z = points.T
        distance = length(points - Surface(b).closest(points)[0])
        regions = {
            "head": z > chin[2] - 0.35,
            "face": (z > chin[2] - 0.35) & (y > forward),
            "jaw": (z > chin[2] - 0.35) & (z < lips[2] - 0.35) & (y > forward),
            "lips": (np.abs(x - lips[0]) < lip_x + 0.40) & (np.abs(z - lips[2]) < 0.95) & (y > forward),
            "nose": (np.abs(x - nose[0]) < 1.7) & (z > nose[2] - 1.0) & (z < eyes[2] - 0.5) & (y > forward),
            "eyes": (np.abs(x - eyes[0]) > eye_x_low - 0.4) & (np.abs(x - eyes[0]) < eye_x_high + 0.4) &
                    (np.abs(z - eyes[2]) < 0.9) & (y > forward),
        }
        summary = {}
        for name, mask in regions.items():
            good = mask & (area > 0)
            if not np.any(good):
                raise ValueError(f"no surface samples in {name}")
            values, weights = distance[good], area[good]
            order = np.argsort(values)
            index = np.searchsorted(np.cumsum(weights[order]), 0.95 * weights.sum())
            summary[name] = (float(np.average(values, weights=weights)), float(values[order[index]]))
        return summary

    forward_metrics = distances(mesh, result)
    reverse_metrics = distances(result, mesh)
    return {name: {
        "mean": (forward_metrics[name][0] + reverse_metrics[name][0]) * 0.5,
        "p95": max(forward_metrics[name][1], reverse_metrics[name][1]),
    } for name in forward_metrics}


def silhouette(reference: Head, result: Mesh) -> list[float]:
    """Compare the head outline from the same orthographic directions."""
    first = reference.neutral
    vertices = np.concatenate([first.vertices, result.vertices])
    unit = 700 / np.linalg.norm(np.ptp(vertices, axis=0))
    cutoff = reference.neutral.vertices[reference.landmarks["chin"], 2] - 0.35
    scores = []
    for radians in np.deg2rad([0., 45., 90.]):
        direction = np.array([np.cos(radians), -np.sin(radians), 0.0])
        origin = np.floor(np.min(vertices @ direction) * unit) - 2
        width = int(np.ceil(np.max(vertices @ direction) * unit - origin)) + 3
        height = int(np.ceil((np.max(vertices[:, 2]) - cutoff) * unit)) + 1

        def raster(mesh: Mesh) -> np.ndarray:
            canvas = Image.new("1", (width, height))
            draw = ImageDraw.Draw(canvas)
            pts = np.c_[mesh.vertices @ direction * unit - origin, (mesh.vertices[:, 2] - cutoff) * unit]
            for corners in pts[mesh.triangles]:
                if corners[:, 1].max() >= 0:
                    draw.polygon(list(map(tuple, corners)), fill=1)
            return np.asarray(canvas)

        a, b = raster(first), raster(result)
        scores.append(float(np.count_nonzero(a & b) / np.count_nonzero(a | b)))
    return scores


def run(exe: Path, profile_path: Path, output: Path, layout_only: bool, native_input: Path | None = None,
        input_shape: int | None = None) -> None:
    profile = json.loads(profile_path.read_text(encoding="utf-8-sig"))
    root = profile_path.parent
    ref = profile["reference"]
    reference_path = (root / ref["mesh"]).resolve(strict=True)
    table = profile["templates"]
    if not layout_only and "vanilla" not in table:
        raise ValueError("the native vanilla female Head Part and TRI must be configured for the two NIF returns")
    if native_input is not None and ("vanilla" not in table or native_input.suffix.lower() != ".nif"):
        raise ValueError("--native-input needs a vanilla NIF and a vanilla template")
    if input_shape is not None and native_input is None:
        raise ValueError("--source-shape requires --native-input")
    output.mkdir(parents=True, exist_ok=False)
    model: dict[str, Path] = {}
    summary: dict[str, dict] = {}
    with TemporaryDirectory(prefix="reference-check-", dir=output) as directory:
        work = Path(directory)
        ref_mesh = read_mesh(exe, reference_path, work, "reference", ref.get("shape"))
        reference = Head(ref_mesh, landmarks(ref_mesh, ref["landmarks"]), Frame(np.eye(3), np.zeros(3)))
        heads = {name: load_head(exe, root / entry["neutral"], work, name, entry.get("shape"),
                                 reference, entry["landmarks"], same_frame=entry.get("same_frame", False))
                 for name, entry in table.items() if name in ("hph", "ube", "vanilla")}
        comparison = reference
        if native_input is not None:
            vanilla = heads["vanilla"]
            block = input_shape if input_shape is not None else table["vanilla"].get("shape")
            native = read_mesh(exe, native_input, work, "native-input", block)
            if not same_indexed_topology(native, vanilla.neutral):
                raise ValueError("--native-input does not have the configured vanilla vertex layout")
            comparison = Head(vanilla.frame.to_shared(native), vanilla.landmarks, reference.frame)
        for name, head in heads.items():
            aligned = head.frame.to_shared(head.neutral)
            summary[f"{name}_neutral"] = {
                "errors": measures(comparison, aligned), "outline": silhouette(comparison, aligned),
            }

        def record(route: str, fitted: Mesh, file: Path, parent: Path) -> None:
            info = {
                "path": file.name,
                "source_sha256": sha256(parent.read_bytes()).hexdigest(),
                "sha256": sha256(file.read_bytes()).hexdigest(),
                "errors": measures(comparison, fitted),
                "outline": silhouette(comparison, fitted),
            }
            if same_indexed_topology(comparison.neutral, fitted):
                shifts = length(fitted.vertices - comparison.neutral.vertices)
                info["indexed_rmse"] = float(np.sqrt(np.mean(shifts * shifts)))
            summary[route] = info
            print(f"{route}: face mean {info['errors']['face']['mean']:.5f}; "
                  f"outline {[round(s, 4) for s in info['outline']]}", flush=True)

        def route(name: str, source_family: str, start: Path, target_family: str,
                  source_shape: int | None = None) -> None:
            file = output / f"{name}.nif"
            evidence = convert(exe, profile_path, source_family, start, target_family, file, input_shape=source_shape)
            (output / f"{name}.txt").write_text(evidence + "\n", encoding="utf-8")
            resolved = read_mesh(exe, file, work, name, table[target_family].get("shape"))
            record(name, heads[target_family].frame.to_shared(resolved), file, start)
            model[name] = file

        input_family, input_path = ("vanilla", native_input) if native_input else ("reference", reference_path)
        for family in ("hph", "ube"):
            route(f"reference_to_{family}", input_family, input_path, family, input_shape)
        route("hph_to_ube", "hph", model["reference_to_hph"], "ube")
        route("ube_to_hph", "ube", model["reference_to_ube"], "hph")
        for family in ("hph", "ube"):
            start = model[f"reference_to_{family}"]
            if not layout_only:
                route(f"{family}_to_vanilla", family, start, "vanilla")
                continue
            imported = read_mesh(exe, start, work, f"{family}-roundtrip", table[family].get("shape"))
            fitted, protected = wrap(heads[family].frame.to_shared(imported), ref_mesh,
                                     heads[family].landmarks, reference.landmarks, 0.75)
            modes = [morph for path in ref.get("tri", []) for morph in read_morphs(root / path, ref_mesh)]
            corrected, _ = preserve_poses(ref_mesh, fitted.vertices, protected, modes, (0.25, 0.5, 0.75, 1.0))
            route_name = f"{family}_to_reference_layout"
            file = output / f"{route_name}.obj"
            write_obj(file, Mesh(corrected, ref_mesh.triangles))
            record(route_name, Mesh(corrected, ref_mesh.triangles), file, start)
    (output / "geometry-report.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    if layout_only:
        print("The two reference-layout returns are OBJ geometry checks. Native vanilla NIF returns require the game asset.")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("converter", type=Path)
    parser.add_argument("profile", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--reference-layout", action="store_true", help="evaluate OBJ returns when the vanilla NIF is unavailable")
    parser.add_argument("--native-input", type=Path, help="start both paths from this vanilla NIF")
    parser.add_argument("--source-shape", type=int, help="head shape block in a multi-shape native input")
    args = parser.parse_args()
    try:
        run(args.converter.resolve(strict=True), args.profile.resolve(strict=True), args.output.resolve(),
            args.reference_layout, args.native_input.resolve(strict=True) if args.native_input else None,
            args.source_shape)
    except (KeyError, OSError, ValueError) as error:
        print(f"Error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

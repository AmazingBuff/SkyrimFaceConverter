"""Fit a complete head on a specified standard Skyrim head part."""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from hashlib import sha256
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

import numpy as np

from head_features import FeatureGuide, fit_features, refine_feature_depth
from head_geometry import Frame, Mesh, align, read_obj, same_indexed_topology, wrap, write_obj
from head_morphs import constraints, preserve_poses, read_morphs
from head_transfer import transport_indexed


@dataclass(frozen=True)
class Head:
    neutral: Mesh
    landmarks: dict[str, int]
    frame: Frame


def execute(executable: Path, *args: Path | str) -> str:
    result = subprocess.run([executable, *args], capture_output=True, text=True, encoding="utf-8")
    if result.returncode:
        raise ValueError((result.stderr or result.stdout).strip())
    return result.stdout.strip()


def read_mesh(executable: Path, file: Path, work: Path, tag: str,
              shape: int | None = None) -> Mesh:
    if file.suffix.lower() == ".obj":
        return read_obj(file)
    if file.suffix.lower() != ".nif":
        raise ValueError(f"expected a NIF or OBJ at {file}")
    obj = work / f"{tag}.obj"
    selector = ["--shape", str(shape)] if shape is not None else []
    execute(executable, "extract", file, obj, *selector)
    return read_obj(obj)


def landmarks(mesh: Mesh, values: dict[str, int]) -> dict[str, int]:
    if "chin" not in values or len(values) < 3 or any(
        type(index) is not int or not 0 <= index < len(mesh.vertices) for index in values.values()
    ):
        raise ValueError("expected valid landmark indices including chin")
    return values


def load_head(executable: Path, path: Path, work: Path, tag: str, selection: int | None,
              reference: Head, specified: dict[str, int], *, same_frame: bool = False) -> Head:
    mesh = read_mesh(executable, path, work, tag, selection)
    labels = landmarks(mesh, specified)
    shared = sorted(labels.keys() & reference.landmarks.keys())
    if len(shared) < 3:
        raise ValueError(f"not enough shared landmarks for {path}")
    if same_frame:
        frame = Frame(np.eye(3), np.zeros(3))
    else:
        frame = align(mesh.vertices[[labels[key] for key in shared]],
                      reference.neutral.vertices[[reference.landmarks[key] for key in shared]])
    return Head(mesh, labels, frame)


def convert(executable: Path, profile_path: Path, source_family: str, source_path: Path,
            target_family: str, output: Path, *, input_shape: int | None = None) -> str:
    profile = json.loads(profile_path.read_text(encoding="utf-8-sig"))
    root = profile_path.parent
    template_table = profile["templates"]
    ref = profile["reference"]
    destination = template_table[target_family]
    target_path = (root / destination["neutral"]).resolve(strict=True)
    target_block = destination.get("shape")
    tri_files = [(root / item).resolve(strict=True) for item in destination["tri"]]
    if not tri_files:
        raise ValueError("the target needs its base TRI and any additional morphs to preserve")
    refinement = float(destination.get("refinement", 0.55))
    pose_samples = int(destination.get("pose_samples", 4))
    if not 0 <= refinement <= 1 or pose_samples < 4:
        raise ValueError("refinement must be in [0, 1] and pose_samples must be at least four")
    if output.suffix.lower() != ".nif" or output.exists():
        raise ValueError(f"output must be a new NIF: {output}")
    if input_shape is not None and source_path.suffix.lower() != ".nif":
        raise ValueError("--source-shape requires a NIF source")
    output.parent.mkdir(parents=True, exist_ok=True)
    source_hash = sha256(source_path.read_bytes()).hexdigest()
    try:
        with TemporaryDirectory(prefix="skyrim-head-wrap-", dir=output.parent) as folder:
            work = Path(folder)
            reference_mesh = read_mesh(executable, root / ref["mesh"], work, "reference", ref.get("shape"))
            reference = Head(reference_mesh, landmarks(reference_mesh, ref["landmarks"]),
                             Frame(np.eye(3), np.zeros(3)))
            if source_family == "reference":
                source, source_block = reference, ref.get("shape")
                family = ref
            else:
                family = template_table[source_family]
                source_block = family.get("shape")
                source = load_head(executable, root / family["neutral"], work, "source-neutral", source_block,
                                   reference, family["landmarks"], same_frame=family.get("same_frame", False))
            input_block = source_block if input_shape is None else input_shape
            input_mesh = read_mesh(executable, source_path, work, "source", input_block)
            if not same_indexed_topology(input_mesh, source.neutral):
                raise ValueError(f"source does not have the {source_family} indexed layout")
            # FaceGen can reorder faces while retaining the head part's vertex indices.
            input_mesh = Mesh(input_mesh.vertices, source.neutral.triangles)

            target = load_head(executable, target_path, work, "target-neutral", target_block,
                               reference, destination["landmarks"], same_frame=destination.get("same_frame", False))
            source_shape = source.frame.to_shared(input_mesh)
            target_shape = target.frame.to_shared(target.neutral)
            feature_fit = "features" in family and "features" in destination
            if feature_fit:
                source_guide = FeatureGuide.from_profile(family["features"])
                target_guide = FeatureGuide.from_profile(destination["features"])
                source_rest = source.frame.to_shared(source.neutral)
                source_tri = root / family["tri"][0]
                requested, protected = transport_indexed(
                    source_shape, source_rest, target_shape, source.landmarks, target.landmarks, refinement,
                    source_guide, target_guide, source_tri, tri_files[0],
                )
                requested = fit_features(source_shape, source_rest, target_shape, requested, source_guide,
                                         target_guide, source_tri, tri_files[0])
                requested = refine_feature_depth(source_shape, target_shape, requested)
            else:
                requested, protected = wrap(source_shape, target_shape, source.landmarks, target.landmarks, refinement)
            positions = target.frame.from_shared(requested.vertices)
            morphs = [morph for file in tri_files for morph in read_morphs(file, target.neutral)]
            weights = tuple(sorted({index / pose_samples for index in range(1, pose_samples + 1)} |
                                   {0.25, 0.5, 0.75, 1.0}))
            fitted, stabilized_faces = preserve_poses(target.neutral, positions, protected, morphs, weights)
            fitted_obj = work / "fitted.obj"
            write_obj(fitted_obj, Mesh(fitted, target.neutral.triangles))
            weights_path = work / "protected.txt"
            np.savetxt(weights_path, np.c_[np.arange(len(protected)), ~protected], fmt="%d %d")

            candidate = work / "head.nif"
            shape = ["--target-shape", str(target_block)] if target_block is not None else []
            execute(executable, "copy", fitted_obj, target_path, candidate, *shape, "--base-tri", tri_files[0])
            shape = ["--shape", str(target_block)] if target_block is not None else []
            verification = []
            if input_shape is not None:
                verification.append(f"Read source NIF shape block {input_shape}.")
            if feature_fit:
                verification.append("Transferred the source sculpt using correspondences on the stock meshes.")
                verification.append("Used separate surface correspondences for the eyelid margins and lips.")
            for index, asset in enumerate(tri_files):
                flag = "--base-tri" if index == 0 else "--morph-tri"
                verification.append(f"{asset}\n" + execute(executable, "verify", target_path, candidate,
                                    *shape, "--weights", weights_path, flag, asset))
            if len(weights) > 4:
                written = read_mesh(executable, candidate, work, "readback", target_block)
                bad = constraints(target.neutral, written.vertices, morphs, weights)
                if bad:
                    example = bad[0]
                    raise ValueError(f"written NIF fails the dense pose check at triangle {example.face} ({example.pose})")
                verification.append(f"Read-back pose check passed at all {len(weights)} amplitudes.")
            if sha256(source_path.read_bytes()).hexdigest() != source_hash:
                raise ValueError("source changed during the fit")
            digest = sha256(candidate.read_bytes()).hexdigest()
            os.link(candidate, output)
            return "\n".join([
                f"Source {source_path} SHA-256 {source_hash}",
                f"Target {target_path}",
                f"Local pose safeguards applied to {stabilized_faces} triangles; {int(protected.sum())} neck vertices locked.",
                f"Checked {len(morphs)} affecting-surface morphs at {len(weights)} amplitudes.",
                *verification,
                f"Output {output} SHA-256 {digest}",
            ])
    except struct.error as error:
        raise ValueError(f"invalid TRI morph data: {error}") from error


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("converter", type=Path)
    parser.add_argument("profile", type=Path)
    parser.add_argument("source_family", help="reference or a template key in the profile")
    parser.add_argument("source", type=Path)
    parser.add_argument("target_family")
    parser.add_argument("output", type=Path)
    parser.add_argument("--source-shape", type=int, help="head shape block in a multi-shape input NIF")
    args = parser.parse_args()
    try:
        print(convert(args.converter.resolve(strict=True), args.profile.resolve(strict=True),
                      args.source_family, args.source.resolve(strict=True), args.target_family,
                      args.output.resolve(), input_shape=args.source_shape))
    except (KeyError, OSError, ValueError) as error:
        print(f"Error: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

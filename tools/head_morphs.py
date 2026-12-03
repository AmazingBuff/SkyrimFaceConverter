"""Keep the fitted mesh compatible with the target's existing FaceGen morphs."""

from __future__ import annotations

from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path
import struct

import numpy as np
from scipy.optimize import minimize
from scipy.sparse import coo_matrix, eye
from scipy.sparse.csgraph import connected_components
from scipy.sparse.linalg import factorized, spsolve

from head_geometry import Indices, Mask, Mesh, Points, length, spatial_laplacian, triangle_normals, weld


@dataclass(frozen=True)
class Morph:
    name: str
    deltas: np.ndarray
    faces: Indices


def read_morphs(path: Path, mesh: Mesh) -> list[Morph]:
    data = path.read_bytes()
    magic, vertices, tris, quads, vertex_labels, surface_labels, uvs, flags, diff, stat, k, *_ = (
        struct.unpack_from("<8s14I", data))
    if magic != b"FRTRI003" or vertices != len(mesh.vertices):
        raise ValueError(f"incorrect TRI format or vertex count in {path}")
    base = np.frombuffer(data, "<f4", vertices * 3, 64).reshape(-1, 3)
    stat_positions = np.frombuffer(data, "<f4", k * 3, 64 + vertices * 12).reshape(-1, 3)
    offset = 64 + 12 * (vertices + k) + 12 * tris + 16 * quads

    def label() -> str:
        nonlocal offset
        size = struct.unpack_from("<I", data, offset)[0]
        start = offset + 4
        offset = start + size
        if offset > len(data):
            raise ValueError(f"truncated morph label in {path}")
        return data[start:offset].split(b"\0", 1)[0].decode("ascii", errors="replace")

    for _ in range(vertex_labels):
        offset += 4
        label()
    for _ in range(surface_labels):
        offset += 16
        label()
    if flags & 1:
        offset += 8 * vertices if uvs == 0 else 8 * uvs + 12 * tris + 16 * quads

    morphs = []

    def add(name: str, delta: np.ndarray) -> None:
        if not np.isfinite(delta).all():
            raise ValueError(f"non-finite morph {name} in {path}")
        affected = np.flatnonzero(np.any(delta[mesh.triangles] != 0, axis=(1, 2)))
        if len(affected):
            morphs.append(Morph(f"{path.name}/{name}", delta, affected))

    for _ in range(diff):
        name = label()
        scale = np.float32(struct.unpack_from("<f", data, offset)[0])
        offset += 4
        short = np.frombuffer(data, "<i2", vertices * 3, offset).astype(np.float32).reshape(-1, 3)
        offset += 6 * vertices
        add(name, scale * short)

    consumed = 0
    for _ in range(stat):
        name = label()
        count = struct.unpack_from("<I", data, offset)[0]
        offset += 4
        indices = np.frombuffer(data, "<u4", count, offset)
        offset += 4 * count
        if count > vertices or consumed + count > k or np.any(indices >= vertices):
            raise ValueError(f"invalid static morph record {name} in {path}")
        delta = np.zeros((vertices, 3), dtype=np.float32)
        delta[indices] = stat_positions[consumed:consumed + count] - base[indices]
        consumed += count
        add(name, delta)
    if consumed != k:
        raise ValueError(f"incomplete static morph records in {path}")
    return morphs


@dataclass(frozen=True)
class PoseConstraint:
    face: int
    delta: np.ndarray
    normal: Points
    minimum: float
    pose: str


def constraints(mesh: Mesh, result: Points, morphs: list[Morph],
                weights: tuple[float, ...], *, strongest: bool = False,
                face_mask: Mask | None = None) -> list[PoseConstraint]:
    """Find inverted or nearly collapsed faces, using the NIF's float precision."""
    original = mesh.vertices.astype(np.float32)[mesh.triangles]
    fitted = result.astype(np.float32)[mesh.triangles]
    rejected = np.zeros(len(mesh.triangles), dtype=bool)
    violations: dict[int, PoseConstraint] = {}
    worst = np.zeros(len(mesh.triangles))

    def check(selected: Indices, delta: np.ndarray, margin: float, pose: str) -> None:
        base_pose = (original[selected] + delta).astype(np.float64)
        result_pose = (fitted[selected] + delta).astype(np.float64)
        ref = triangle_normals(base_pose)
        out = triangle_normals(result_pose)
        area_squared = np.einsum("ij,ij->i", ref, ref)
        signed = np.einsum("ij,ij->i", ref, out) - margin * area_squared
        bad = np.flatnonzero((area_squared > 0) & (signed <= 0))
        if strongest and len(bad):
            triangle = result_pose[bad]
            spans = np.maximum(length(triangle[:, 1] - triangle[:, 0]), length(triangle[:, 2] - triangle[:, 0]))
            scale = np.maximum(spans * np.sqrt(area_squared[bad]), 1e-25)
            score = signed[bad] / scale
            chosen = score <= worst[selected[bad]]
            bad = bad[chosen]
            worst[selected[bad]] = score[chosen]
        for index in bad:
            face = int(selected[index])
            if strongest or not rejected[face]:
                violations[face] = PoseConstraint(face, delta[index].copy(), ref[index].copy(),
                                                  float(margin * area_squared[index]), pose)
        rejected[selected[bad]] = True

    selected = np.arange(len(mesh.triangles)) if face_mask is None else np.flatnonzero(face_mask)
    check(selected, np.zeros((len(selected), 3, 3), dtype=np.float32), 0.02, "neutral")
    for morph in morphs:
        selected = morph.faces
        if face_mask is not None:
            selected = selected[face_mask[selected]]
        if not strongest:
            selected = selected[~rejected[selected]]
        if len(selected) == 0:
            continue
        delta = morph.deltas[mesh.triangles[selected]]
        for weight in weights:
            check(selected, np.float32(weight) * delta, 0.0, f"{morph.name} at {weight:.0%}")
    return list(violations.values())


def project_constraints(current: Points, inverse: Indices, triangles: Indices, pinned: Mask,
                        violations: list[PoseConstraint]) -> None:
    """Apply the smallest local correction along each violated area gradient."""
    for violation in violations:
        indices = inverse[triangles[violation.face]]
        a, b, c = (current[indices].astype(np.float32) + violation.delta).astype(np.float64)
        normal = violation.normal
        signed_area = np.dot(np.cross(b - a, c - a), normal)
        # Leave room for a second rounding when the pose is evaluated.
        deficit = 1.1 * violation.minimum + 0.001 * np.dot(normal, normal) - signed_area
        if deficit <= 0:
            continue
        gb = np.cross(c - a, normal)
        gc = np.cross(normal, b - a)
        gradient = np.array([-gb - gc, gb, gc])
        gradient[pinned[indices]] = 0
        denominator = np.sum(gradient * gradient)
        if denominator > 1e-32:
            # An update smaller than one NIF position unit in the last place may be rounded away.
            precision = np.max(np.spacing(np.abs(current[indices]).astype(np.float32)))
            gain = max(deficit / denominator, 2 * precision / np.sqrt(denominator))
            correction = gradient * gain
            np.add.at(current, indices, correction)


def stabilize_pose_set(mesh: Mesh, requested: Points, protected: Mask, morphs: list[Morph],
                       weights: tuple[float, ...], refine: bool = False) -> tuple[Points, Mask]:
    welded = weld(mesh)
    inverse = welded.indices
    unique = welded.mesh.vertices
    triangles = welded.mesh.triangles
    pinned = np.zeros(len(unique), dtype=bool)
    pinned[inverse[protected]] = True
    first = np.unique(inverse, return_index=True)[1]
    desired = requested[first] - unique
    desired[pinned] = 0
    current = unique + desired
    corrected = np.zeros(len(mesh.triangles), dtype=bool)
    coupled = np.zeros_like(corrected)
    fidelity = eye(len(unique), format="csr") + spatial_laplacian(welded.graph, 0.40)
    rhs = fidelity @ desired

    # Place small triangle patches with stable offsets before correcting the last local violations.
    for step in range(40):
        bad = constraints(mesh, current[inverse], morphs, weights)
        if not bad:
            return current[inverse], corrected
        faces = np.asarray([item.face for item in bad], dtype=np.int64)
        corrected[faces] = True
        local_pass = (refine and step % 8 != 7) or (not refine and step >= 6)
        if local_pass and len(faces) <= 65:
            project_constraints(current, inverse, mesh.triangles, pinned, bad)
            continue
        if np.all(coupled[faces]):
            pinned[triangles[faces].ravel()] = True
        coupled[faces] = True
        tri = triangles[coupled]
        edges = np.concatenate([tri[:, [0, 1]], tri[:, [1, 2]], tri[:, [0, 2]]])
        count, labels = connected_components(coo_matrix((np.ones(len(edges)), tuple(edges.T)),
                                                        shape=(len(unique), len(unique))), directed=False)
        assign = coo_matrix((np.ones(len(unique)), (np.arange(len(unique)), labels)),
                            shape=(len(unique), count)).tocsr()
        movable = np.ones(count, dtype=bool)
        movable[labels[pinned]] = False
        projection = assign[:, movable]
        system = (projection.T @ fidelity @ projection).tocsc()
        current = unique + projection @ spsolve(system, projection.T @ rhs)
    detail = ", ".join(f"{item.face}: {item.pose}" for item in bad[:4])
    raise ValueError(f"could not stabilize {len(bad)} posed triangles while fitting this head ({detail})")


def stabilize_patches(mesh: Mesh, requested: Points, protected: Mask,
                      morphs: list[Morph], weights: tuple[float, ...]) -> tuple[Points, Mask]:
    coarse = tuple(w for w in weights if w in (0.25, 0.5, 0.75, 1.0))
    if not coarse or coarse == weights:
        return stabilize_pose_set(mesh, requested, protected, morphs, weights)

    # Start from the stable quarter-step fit so the intermediate poses need only local corrections.
    fitted, first = stabilize_pose_set(mesh, requested, protected, morphs, coarse)
    fitted, second = stabilize_pose_set(mesh, fitted, protected, morphs, weights, refine=True)
    return fitted, first | second


def solve_area_step(current: Points, desired: Points, triangles: Indices, pinned: Mask, movable: Indices,
                    solve: Callable[[Points], Points], entries: list[PoseConstraint],
                    multipliers: Points) -> bool:
    """Minimize a smooth displacement subject to linearized signed pose areas."""
    faces = np.asarray([item.face for item in entries])
    corners = triangles[faces]
    normal = np.asarray([item.normal for item in entries])
    delta = np.asarray([item.delta for item in entries])
    posed = (current[corners].astype(np.float32) + delta).astype(np.float64)
    area = np.sum(triangle_normals(posed) * normal, axis=1)
    a, b, c = posed.transpose(1, 0, 2)
    gb = np.cross(c - a, normal)
    gc = np.cross(normal, b - a)
    gradient = np.stack([-gb - gc, gb, gc], axis=1)
    gradient[pinned[corners]] = 0
    scale = np.sqrt(np.sum(gradient * gradient, axis=(1, 2)))
    keep = np.flatnonzero(scale > 1e-24)
    if len(keep) == 0:
        return False

    selected = corners[keep]
    directions = gradient[keep] / scale[keep, None, None]
    axes = np.arange(3)
    rows = np.repeat(np.arange(len(keep)), 9)
    cols = (3 * selected[:, :, None] + axes).ravel()
    dofs = (3 * movable[:, None] + axes).ravel()
    matrix = coo_matrix((directions.ravel(), (rows, cols)), shape=(len(keep), 3 * len(current))).tocsr()[:, dofs]
    transpose = matrix.T.tocsr()
    anchor = 0.88 * desired + 0.12 * current
    # A small positive area and distance margin account for float32 NIF rounding.
    margin = np.asarray([item.minimum for item in entries]) + 0.0025 * np.sum(normal * normal, axis=1)
    rhs = (margin[keep] - area[keep]) / scale[keep] + 2.5e-6
    rhs += np.sum(directions * (current[selected] - anchor[selected]), axis=(1, 2))

    def objective(values: Points) -> tuple[float, Points]:
        shift = solve((transpose @ values).reshape(-1, 3)).ravel()
        change = matrix @ shift
        return float(values @ (0.5 * change - rhs)), change - rhs

    optimum = minimize(objective, multipliers[keep], method="L-BFGS-B", jac=True, bounds=[(0, None)] * len(keep),
                       options={"maxiter": 260, "gtol": 1.5e-7, "ftol": 1e-14, "maxcor": 24})
    step = solve((transpose @ optimum.x).reshape(-1, 3))
    if not np.isfinite(step).all():
        return False
    multipliers[keep] = optimum.x
    current[movable] = anchor[movable] + step
    return True


def preserve_poses(mesh: Mesh, requested: Points, protected: Mask,
                   morphs: list[Morph], weights: tuple[float, ...]) -> tuple[Points, int]:
    welded = weld(mesh)
    inverse = welded.indices
    triangles = welded.mesh.triangles
    first = np.unique(inverse, return_index=True)[1]
    pinned = np.isin(np.arange(len(first)), inverse[protected])
    desired = requested[first].copy()
    desired[pinned] = welded.mesh.vertices[pinned]
    current = desired.copy()
    movable = np.flatnonzero(~pinned)
    if len(movable) == 0:
        return desired[inverse], 0
    stiffness = spatial_laplacian(welded.graph, 0.30)[movable][:, movable]
    solve = factorized((eye(len(movable)) + 0.42 * stiffness).tocsc())

    corrections = np.zeros(len(triangles), dtype=bool)
    seen: dict[tuple[int, str, bytes], PoseConstraint] = {}
    multipliers = np.empty(0)
    best = current.copy()
    smallest = len(triangles) + 1
    for step in range(11):
        bad = constraints(mesh, current[inverse], morphs, weights, strongest=True)
        if not bad:
            return current[inverse], int(corrections.sum())
        if len(bad) < smallest:
            smallest, best = len(bad), current.copy()
        if step >= 2 and len(bad) <= 20:
            # Only faces sharing a corrected vertex can change after a local projection.
            local = current.copy()
            few = bad
            for _ in range(12):
                affected = np.asarray([item.face for item in few])
                corrections[affected] = True
                vertices = np.unique(triangles[affected])
                region = np.isin(triangles, vertices).any(axis=1)
                project_constraints(local, inverse, mesh.triangles, pinned, few)
                few = constraints(mesh, local[inverse], morphs, weights, face_mask=region)
                if not few:
                    return local[inverse], int(corrections.sum())
        for item in bad:
            corrections[item.face] = True
            seen[(item.face, item.pose, item.delta.tobytes())] = item
        multipliers = np.pad(multipliers, (0, len(seen) - len(multipliers)))
        if not solve_area_step(current, desired, triangles, pinned, movable, solve, list(seen.values()), multipliers):
            break

    # Keep the progress already made if a sculpt needs the stiffer patch repair.
    fitted, patched = stabilize_patches(mesh, best[inverse], protected, morphs, weights)
    return fitted, int(np.count_nonzero(corrections | patched))

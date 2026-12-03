"""Transfer source shape changes through the stock heads' correspondence."""

from __future__ import annotations

from pathlib import Path

import numpy as np
from scipy.sparse import eye
from scipy.sparse.linalg import factorized

from head_features import FeatureGuide, barycentric, uv_correspondence
from head_geometry import (
    Mask, Mesh, Surface, length, neck_influence, smooth_step, spatial_laplacian, vertex_normals, weld, wrap,
)


def transport_indexed(source: Mesh, source_neutral: Mesh, target: Mesh,
                      source_marks: dict[str, int], target_marks: dict[str, int], refinement: float,
                      source_guide: FeatureGuide, target_guide: FeatureGuide,
                      source_tri: Path, target_tri: Path) -> tuple[Mesh, Mask]:
    """Find correspondences on neutral meshes and evaluate them on the actual source."""
    registered, protected = wrap(source_neutral, target, source_marks, target_marks, refinement)
    welded = weld(target)
    first = np.unique(welded.indices, return_index=True)[1]
    points = registered.vertices[first]
    surface = Surface(source_neutral)
    hits, cells = surface.closest(points)
    corners = source_neutral.triangles[cells]
    weights = barycentric(source_neutral.vertices[corners], hits)
    source_offsets = source.vertices - source_neutral.vertices
    motion = np.sum(source_offsets[corners] * weights[:, :, None], axis=1)

    if source_guide.uv_group and source_guide.uv_group == target_guide.uv_group:
        uv_points = uv_correspondence(source_neutral, source_neutral, target, first, source_tri, target_tri)
        uv_motion = uv_correspondence(Mesh(source_offsets, source.triangles), source_neutral, target,
                                      first, source_tri, target_tri)
        # A shared UV chart provides more stable features. Use the surface
        # correspondence where the UV lookup lands on a different local surface.
        confidence = smooth_step((0.82 - length(uv_points - points)) / 0.47)
        motion += confidence[:, None] * (uv_motion - motion)

    taper = neck_influence(welded, target.vertices[target_marks["chin"], 2])[:, None]
    laplacian = spatial_laplacian(welded.graph, 0.30)
    smooth = factorized((eye(len(points)) + 0.40 * laplacian).tocsc())
    current = points + smooth(motion) * taper
    actual_surface = Surface(source)
    for _ in range(2):
        hits, cells = actual_surface.closest(current)
        actual_normals = actual_surface.normals[cells]
        normals = vertex_normals(welded.mesh.triangles, current)
        agreement = np.sum(normals * actual_normals, axis=1)
        offset = hits - current
        confidence = smooth_step((agreement - 0.25) / 0.55) * smooth_step((0.80 - length(offset)) / 0.45)
        # Recover surface relief without moving the correspondence tangentially.
        depth = actual_normals * np.sum(offset * actual_normals, axis=1)[:, None]
        current += 0.84 * smooth(depth * confidence[:, None]) * taper
    return Mesh(current[welded.indices], target.triangles), protected

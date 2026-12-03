"""Regression checks for geometry-preserving FaceGen pose safeguards."""

from __future__ import annotations

import numpy as np

from head_geometry import Mesh
from head_morphs import Morph, constraints, preserve_poses


def main() -> None:
    base = np.array([
        [0., 0., 0.], [1., 0., 0.], [2., 0., 0.],
        [0., 1., 0.], [1., 1., 0.], [2., 1., 0.],
        [5., 0., 0.], [6., 0., 0.], [5., 1., 0.],
    ])
    triangles = np.array([[0, 1, 4], [0, 4, 3], [1, 2, 5], [1, 5, 4], [6, 7, 8]])
    mesh = Mesh(base, triangles)
    deltas = np.zeros_like(base, dtype=np.float32)
    deltas[4, 1] = -0.72
    affected = np.flatnonzero(np.any(deltas[triangles] != 0, axis=(1, 2)))
    morphs = [Morph("test-lid-close", deltas, affected)]
    weights = tuple(index / 8 for index in range(1, 9))
    wanted = base.copy()
    wanted[4, 1] -= 0.43
    wanted[6:, 2] += 0.29
    pins = np.array([True, True, True, False, False, False, False, False, False])

    standard = constraints(mesh, wanted, morphs, weights)
    strongest = constraints(mesh, wanted, morphs, weights, strongest=True)
    expected = {issue.face for issue in standard}
    assert expected and expected == {issue.face for issue in strongest}
    assert any(item.pose == "test-lid-close at 100%" for item in strongest)
    region = np.arange(len(triangles)) != min(expected)
    selected = constraints(mesh, wanted, morphs, weights, face_mask=region)
    assert {issue.face for issue in selected} == expected - {min(expected)}

    fitted, changed = preserve_poses(mesh, wanted, pins, morphs, weights)
    assert changed > 0
    assert not constraints(mesh, fitted, morphs, weights)
    np.testing.assert_array_equal(fitted[pins], base[pins])
    np.testing.assert_allclose(fitted[6:], wanted[6:])
    assert 0.72 < fitted[4, 1] < 0.92
    print("Pose safeguards kept the unaffected sculpt and solved all sampled triangle areas.")


if __name__ == "__main__":
    main()

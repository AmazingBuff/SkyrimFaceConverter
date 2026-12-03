"""Exercise the converter CLI using generated SE meshes and optional local samples."""

import argparse
import math
import struct
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def run(executable, *args, failure=None):
    result = subprocess.run([executable, *args], text=True, capture_output=True, check=False)
    if failure is None:
        require(result.returncode == 0, f"{args}: {result.stdout}{result.stderr}")
    else:
        require(result.returncode != 0 and failure in result.stderr, f"{args}: {result.stdout}{result.stderr}")
    return result.stdout


def shape_id(executable, path, name):
    shapes = run(executable, "inspect", path).splitlines()[1:]
    blocks = [shape.split("\t")[0] for shape in shapes if shape.split("\t")[-1] == name]
    require(len(blocks) == 1, f"expected one {name} in {path}")
    return blocks[0]


def export_positions(executable, nif, path, block):
    run(executable, "extract", nif, path, "--shape", block)
    with path.open(encoding="ascii") as obj:
        return [tuple(float(value) for value in line.split()[1:4]) for line in obj if line.startswith("v ")]


def compare_grid(vertices, cells, variant, offset, lock_boundary=False):
    require(len(vertices) == (cells + 1) ** 2, "target grid vertex count changed")
    scale = 2 + variant
    for index, position in enumerate(vertices):
        row, column = divmod(index, cells + 1)
        u, v = column / cells, row / cells
        pinned = lock_boundary and (row in (0, cells) or column in (0, cells))
        expected = (10 * variant + scale * u, -3 * variant + scale * v, 15 * variant + (0 if pinned else offset(u, v)))
        require(all(math.isclose(before, after, abs_tol=5e-5) for before, after in zip(position, expected)),
                f"variant {variant} vertex {index}: {position} != {expected}")


def write_morph_fixture(path, center_x):
    cells = 2
    vertices = [(i % 3, i // 3, -10) for i in range(9)]
    triangles = []
    for row in range(cells):
        for column in range(cells):
            a = row * 3 + column
            triangles.extend(((a, a + 1, a + 4), (a, a + 4, a + 3)))

    label = b"Width\0"
    static_label = b"ChinDetail\0"
    with path.open("wb") as stream:
        stream.write(struct.pack("<8s14I", b"FRTRI003", len(vertices), len(triangles), 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0))
        for vertex in vertices:
            stream.write(struct.pack("<3f", *vertex))
        stream.write(struct.pack("<3f", 1, 1.05, -10))
        for triangle in triangles:
            stream.write(struct.pack("<3I", *triangle))
        stream.write(struct.pack("<I", len(label)) + label + struct.pack("<f", 0.001))
        for index in range(len(vertices)):
            stream.write(struct.pack("<3h", center_x if index == 4 else 0, 0, 0))
        stream.write(struct.pack("<I", len(static_label)) + static_label + struct.pack("<2I", 1, 4))


def generated_matrix(executable, generator, folder):
    run(generator, folder)
    cells = (2, 3, 5)
    neutral = [folder / f"neutral_{index}.nif" for index in range(3)]
    sculpt = [folder / f"sculpt_{index}.nif" for index in range(3)]
    blocks = [shape_id(executable, path, "FixtureHead") for path in neutral]

    for target, target_cells in enumerate(cells):
        scale = 2 + target
        x0, y0, z0 = 10 * target, -3 * target, 15 * target
        scan = folder / f"scan_{target}.obj"
        scan.write_text(f"v {x0} {y0} {z0 + 0.125}\nv {x0 + scale} {y0} {z0 + 0.125}\n"
                        f"v {x0} {y0 + scale} {z0 + 0.125}\nv {x0 + scale} {y0 + scale} {z0 + 0.125}\n"
                        "f 1 2 4\nf 1 4 3\n", encoding="ascii")
        output = folder / f"obj_{target}.nif"
        run(executable, "fit", scan, neutral[target], output, "--target-shape", blocks[target], "--lock-boundary")
        run(executable, "verify", neutral[target], output, "--shape", blocks[target])
        vertices = export_positions(executable, output, folder / f"obj_{target}.obj", blocks[target])
        compare_grid(vertices, target_cells, target, lambda u, v: 0.125, lock_boundary=True)

        for source, source_cells in enumerate(cells):
            output = folder / f"nif_{source}_{target}.nif"
            shape_options = ["--source-shape", blocks[source], "--target-shape", blocks[target]]
            if source == target:
                run(executable, "copy", sculpt[source], neutral[target], output, *shape_options)
            else:
                pairs = folder / f"pair_{source}_{target}.txt"
                pairs.write_text(f"0 0\n{source_cells} {target_cells}\n"
                                 f"{source_cells * (source_cells + 1)} {target_cells * (target_cells + 1)}\n"
                                 f"{(source_cells + 1) ** 2 - 1} {(target_cells + 1) ** 2 - 1}\n", encoding="ascii")
                mapping = folder / f"pair_{source}_{target}.sfmap"
                run(executable, "map", neutral[source], neutral[target], mapping, *shape_options, "--landmarks", pairs)
                run(executable, "fit", sculpt[source], neutral[target], output, *shape_options,
                    "--neutral", neutral[source], "--neutral-shape", blocks[source], "--mapping", mapping)

            run(executable, "verify", neutral[target], output, "--shape", blocks[target])
            vertices = export_positions(executable, output, folder / f"nif_{source}_{target}.obj", blocks[target])
            compare_grid(vertices, target_cells, target, lambda u, v: scale * (0.15 + 0.10 * u - 0.05 * v))

    run(executable, "verify", neutral[0], folder / "altered_material.nif", "--shape", blocks[0], failure="outside the selected head")
    stale = folder / "stale.nif"
    run(executable, "fit", sculpt[0], neutral[2], stale, "--source-shape", blocks[0], "--target-shape", blocks[2],
        "--neutral", neutral[0], "--neutral-shape", blocks[0], "--mapping", folder / "pair_0_1.sfmap", failure="exact source reference and target")
    require(not stale.exists(), "failed conversion created an output")

    high_scan = folder / "high_scan.obj"
    high_scan.write_text("v 0 0 0.9\nv 2 0 0.9\nv 0 2 0.9\nv 2 2 0.9\nf 1 2 4\nf 1 4 3\n", encoding="ascii")
    limited = folder / "limited.nif"
    run(executable, "fit", high_scan, neutral[0], limited, "--target-shape", blocks[0], "--lock-boundary", "--max-distance", "1.0")
    vertices = export_positions(executable, limited, folder / "limited.obj", blocks[0])
    compare_grid(vertices, cells[0], 0, lambda u, v: 0.30, lock_boundary=True)

    landmark_scan = folder / "landmark_scan.obj"
    landmark_scan.write_text(
        "v 0 0 0\nv 2 0 0\nv 0 2 0\nv 2 2 0\nv 1.24 1 0\nf 1 2 5\nf 2 4 5\nf 4 3 5\nf 3 1 5\n",
        encoding="ascii",
    )
    landmarks = folder / "landmark_scan.txt"
    landmarks.write_text("0 0\n1 2\n2 6\n3 8\n4 4 mouth # optional fitting label\n", encoding="ascii")
    fitted_landmark = folder / "fitted_landmark.nif"
    run(executable, "fit", landmark_scan, neutral[0], fitted_landmark, "--target-shape", blocks[0],
        "--landmarks", landmarks, "--lock-boundary")
    vertices = export_positions(executable, fitted_landmark, folder / "fitted_landmark.obj", blocks[0])
    require(vertices[4][0] > 1.18, "the feature vertex moved to the nearest surface instead of its paired vertex")
    require(all(vertices[i] == (i % 3, i // 3, 0) for i in range(9) if i != 4), "landmark fit moved a locked border")

    base_tri = folder / "fixture_base.tri"
    write_morph_fixture(base_tri, 30)
    strict_fit = folder / "fixture_base_fit.nif"
    result = run(executable, "fit", landmark_scan, neutral[0], strict_fit, "--target-shape", blocks[0],
        "--landmarks", landmarks, "--lock-boundary", "--base-tri", base_tri)
    require(strict_fit.read_bytes() == fitted_landmark.read_bytes(), "morph verification changed the NIF payload")
    require("TRI base positions match" in result and "Checked 8 individual morph poses" in result,
        "expected both the difference and stat morph samples to be evaluated")
    indexed_copy = folder / "fixture_copy_from_obj.nif"
    run(executable, "copy", folder / "fitted_landmark.obj", neutral[0], indexed_copy,
        "--target-shape", blocks[0], "--base-tri", base_tri)
    require(indexed_copy.read_bytes() == strict_fit.read_bytes(), "indexed OBJ copy changed the fitted geometry")
    bad_copy = folder / "fixture_bad_obj_copy.nif"
    run(executable, "copy", landmark_scan, neutral[0], bad_copy, "--target-shape", blocks[0],
        failure="source and target vertex layouts differ")
    require(not bad_copy.exists(), "indexed OBJ copy published an output with a different layout")
    result = run(executable, "verify", neutral[0], strict_fit, "--shape", blocks[0], "--morph-tri", base_tri)
    require("Checked 8 individual morph poses" in result, "expected posed geometry to be checked after reopening the NIF")
    run(executable, "verify", sculpt[0], sculpt[0], "--shape", blocks[0], "--base-tri", base_tri,
        failure="target positions differ from the TRI base")

    pose_failure = folder / "fixture_pose_failure.tri"
    write_morph_fixture(pose_failure, 850)
    run(executable, "verify", neutral[0], neutral[0], "--shape", blocks[0], "--base-tri", pose_failure)
    run(executable, "verify", neutral[0], strict_fit, "--shape", blocks[0], "--morph-tri", pose_failure,
        failure="TRI morph 'Width' at 100% adds a flipped or collapsed triangle")
    rejected_fit = folder / "fixture_pose_failure.nif"
    run(executable, "fit", landmark_scan, neutral[0], rejected_fit, "--target-shape", blocks[0],
        "--landmarks", landmarks, "--lock-boundary", "--base-tri", pose_failure, failure="TRI morph 'Width' at 100%")
    require(not rejected_fit.exists(), "fitting published a NIF with a failed morph test")

    wrong_label = folder / "invalid_label.txt"
    wrong_label.write_text("0 0\n1 2\n2 6\n4 4 typo\n", encoding="ascii")
    run(executable, "fit", landmark_scan, neutral[0], folder / "invalid_label.nif", "--target-shape", blocks[0],
        "--landmarks", wrong_label, failure="unknown landmark label")

    partial_scan = folder / "partial_scan.obj"
    partial_scan.write_text(
        "v 20 -6 30\nv 24 -6 30\nv 20 -2 30\nv 24 -2 30\nv 21.92 -4.4 30\nf 1 2 5\nf 2 4 5\nf 4 5 3\nf 3 1 5\n",
        encoding="ascii",
    )
    partial_pairs = folder / "partial_scan.txt"
    partial_pairs.write_text("0 0\n1 5\n2 30\n3 35\n4 14\n", encoding="ascii")
    partial_map = folder / "partial_scan.sfmap"
    run(executable, "map", partial_scan, neutral[2], partial_map, "--target-shape", blocks[2],
        "--landmarks", partial_pairs, "--lock-boundary")
    partial_fit = folder / "partial_fit.nif"
    run(executable, "fit", partial_scan, neutral[2], partial_fit, "--target-shape", blocks[2], "--mapping", partial_map)
    vertices = export_positions(executable, partial_fit, folder / "partial_fit.obj", blocks[2])
    require(vertices[20][0] > 21.61, "a rejected triangle froze the vertex beside a supported feature")
    require(vertices[0] == (20, -6, 30), "landmark fallback moved a locked border")

    relative_fit = folder / "partial_relative.nif"
    run(executable, "fit", partial_scan, neutral[2], relative_fit, "--target-shape", blocks[2],
        "--neutral", partial_scan, "--mapping", partial_map)
    vertices = export_positions(executable, relative_fit, folder / "partial_relative.obj", blocks[2])
    compare_grid(vertices, cells[2], 2, lambda u, v: 0.0)
    print("12 generated conversions passed, including analytical positions, NIF metadata, boundary locks, and stale map rejection.")


def public_samples(executable, cache, folder):
    downloads = cache / "downloads"
    controls = cache / "verification"
    vanilla = downloads / "malehead.nif"
    citrus = downloads / "CitrusFemHead.nif"
    scan = folder / "scan.nif"
    tri = downloads / "malehead.tri"
    tri_options = ["--tri", tri] if tri.exists() else []
    run(executable, "fit", downloads / "LeePerrySmith.obj", vanilla, scan,
        "--landmarks", controls / "scan_to_vanilla_landmarks.txt", "--weights", controls / "vanilla_face_weights.txt", "--max-distance", "2.8")
    report = run(executable, "verify", vanilla, scan, "--weights", controls / "vanilla_face_weights.txt", *tri_options)
    if tri_options:
        require("Found 44 morphs. Triangle indices match." in report, "the stock TRI was not fully checked")
    print(report.strip())

    direct = folder / "citrus_direct.nif"
    mapping = folder / "citrus.sfmap"
    reused = folder / "citrus_reused.nif"
    flags = ["--landmarks", controls / "vanilla_to_citrus_landmarks.txt", "--weights", controls / "citrus_muzzle_weights.txt", "--max-distance", "3.5"]
    run(executable, "fit", scan, citrus, direct, "--neutral", vanilla, *flags)
    run(executable, "map", vanilla, citrus, mapping, *flags)
    run(executable, "fit", scan, citrus, reused, "--neutral", vanilla, "--mapping", mapping)
    require(direct.read_bytes() == reused.read_bytes(), "reused mapping did not reproduce the direct conversion")
    print(run(executable, "verify", citrus, reused, "--weights", controls / "citrus_muzzle_weights.txt").strip())
    if tri_options:
        run(executable, "verify", citrus, reused, *tri_options, failure="TRI has 898 vertices")

    textured_target = downloads / "maleheadAllTextures.nif"
    copied = folder / "copied.nif"
    run(executable, "copy", scan, textured_target, copied)
    run(executable, "verify", textured_target, copied)

    facegen = downloads / "facegen.nif"
    block = shape_id(executable, facegen, "YASLykaiosMaleHead")
    extracted = folder / "facegen.obj"
    shifted = folder / "facegen_shifted.obj"
    run(executable, "extract", facegen, extracted, "--shape", block)
    with extracted.open(encoding="ascii") as original, shifted.open("w", encoding="ascii") as changed:
        for line in original:
            if line.startswith("v "):
                tag, x, y, z = line.split()
                line = f"{tag} {x} {y} {float(z) + 0.02:.12g}\n"
            changed.write(line)
    fitted_facegen = folder / "facegen_fitted.nif"
    run(executable, "fit", shifted, facegen, fitted_facegen, "--target-shape", block, "--lock-boundary", "--max-distance", "0.05")
    print(run(executable, "verify", facegen, fitted_facegen, "--shape", block).strip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("fixture_generator", type=Path)
    parser.add_argument("--sample-cache", type=Path)
    arguments = parser.parse_args()
    with TemporaryDirectory(prefix="face-acceptance-", dir=Path.cwd()) as temporary:
        folder = Path(temporary)
        generated_matrix(arguments.executable.resolve(), arguments.fixture_generator.resolve(), folder)
        if arguments.sample_cache is not None:
            public_samples(arguments.executable.resolve(), arguments.sample_cache.resolve(), folder)


if __name__ == "__main__":
    main()

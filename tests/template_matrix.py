"""Convert and verify all routes for local vanilla, HPH, and UBE assets."""

import argparse
import json
import re
from pathlib import Path
from tempfile import TemporaryDirectory

from acceptance import run


FAMILIES = ("vanilla", "hph", "ube")


def resolve_file(root, filename):
    path = (root / filename).resolve(strict=True)
    if not path.is_file():
        raise ValueError(f"expected a file at {path}")
    return path


def shape_option(entry, key, flag):
    return [flag, str(entry[key])] if key in entry else []


def alignment_options(source, target, pairs):
    source_points = source.get("landmarks", {})
    target_points = target.get("target_landmarks", target.get("landmarks", {}))
    if not source_points and not target_points:
        return []
    shared = sorted(source_points.keys() & target_points.keys())
    if len(shared) < 3:
        raise ValueError(f"{pairs.name} needs at least three matching landmark names")
    mouth = set(target.get("mouth_landmarks", ()))
    pairs.write_text("".join(f"{source_points[name]} {target_points[name]}{' mouth' if name in mouth else ''}\n"
                             for name in shared), encoding="ascii")
    return ["--landmarks", pairs]


def target_options(root, target):
    options = []
    if target.get("lock_boundary", True):
        options.append("--lock-boundary")
    if "weights" in target:
        options.extend(("--weights", resolve_file(root, target["weights"])))
    if "max_distance" in target:
        options.extend(("--max-distance", str(target["max_distance"])))
    return options


def convert_case(executable, root, prefix, source_name, source, target_name, target, standard_heads):
    output = prefix.with_suffix(".nif")
    destination = resolve_file(root, target.get("target", target["neutral"]))
    target_shape = shape_option(target, "target_shape", "--target-shape")
    if "target" not in target and not target_shape:
        target_shape = shape_option(target, "neutral_shape", "--target-shape")
    verify_shape = ["--shape", target_shape[1]] if target_shape else []
    fit_options = target_options(root, target)
    tri_files = target.get("tri", [])
    base_tri = ["--base-tri", resolve_file(root, tri_files[0])] if standard_heads else []

    if source_name == "obj":
        align = alignment_options(source, target, prefix.with_suffix(".txt"))
        run(executable, "fit", resolve_file(root, source["mesh"]), destination, output, *target_shape, *align, *fit_options, *base_tri)
    else:
        sculpt = resolve_file(root, source["sculpt"])
        select_sculpt = shape_option(source, "sculpt_shape", "--source-shape")
        if source_name == target_name and "target" not in target and (standard_heads or "weights" not in target):
            run(executable, "copy", sculpt, destination, output, *select_sculpt, *target_shape)
        else:
            neutral = resolve_file(root, source["neutral"])
            mapping = prefix.with_suffix(".sfmap")
            align = alignment_options(source, target, prefix.with_suffix(".txt"))
            run(executable, "map", neutral, destination, mapping,
                *shape_option(source, "neutral_shape", "--source-shape"), *target_shape, *align, *fit_options)
            run(executable, "fit", sculpt, destination, output, *select_sculpt, *target_shape,
                "--neutral", neutral, *shape_option(source, "neutral_shape", "--neutral-shape"), "--mapping", mapping, *base_tri)

    verify_options = verify_shape
    if "weights" in target:
        verify_options += ["--weights", resolve_file(root, target["weights"])]
    first_tri = base_tri if standard_heads else (["--tri", resolve_file(root, tri_files[0])] if tri_files else [])
    summary = run(executable, "verify", destination, output, *verify_options, *first_tri).strip()
    if not re.search(r"Moved [1-9][0-9]* vertices\.", summary):
        raise AssertionError(f"{output.name} did not move any vertices")
    for tri in tri_files[1:]:
        flag = "--morph-tri" if standard_heads else "--tri"
        summary += "\n" + run(executable, "verify", destination, output, *verify_options, flag, resolve_file(root, tri)).strip()
    return summary


def run_matrix(executable, manifest_file, output_directory, standard_heads=False):
    root = manifest_file.resolve().parent
    manifest = json.loads(manifest_file.read_text(encoding="utf-8-sig"))
    entries = manifest["templates"]
    families = tuple(family for family in FAMILIES if family in entries)
    if not families or (entries.keys() - set(FAMILIES)):
        raise ValueError("templates must specify at least one of vanilla, hph, and ube")
    if standard_heads:
        for family in families:
            if "target" in entries[family] or not entries[family].get("tri"):
                raise ValueError(f"{family} requires its neutral Head Part NIF and base TRI in standard mode")
    sources = {"obj": manifest["external"], **{family: entries[family] for family in families if "sculpt" in entries[family]}}
    output_directory.mkdir(parents=True, exist_ok=False)
    report = [f"SKIP {family}: no head part assets configured" for family in FAMILIES if family not in entries]
    for message in report:
        print(message)
    failures = 0
    for target in families:
        for source, entry in sources.items():
            case = f"{source}_to_{target}"
            try:
                summary = convert_case(executable, root, output_directory / case, source, entry, target, entries[target], standard_heads)
                report.append(f"PASS {case}\n{summary}")
            except (AssertionError, OSError, ValueError, KeyError) as error:
                failures += 1
                report.append(f"FAIL {case}\n{error}")
            print(report[-1])
    (output_directory / "verification.txt").write_text("\n\n".join(report) + "\n", encoding="utf-8")
    return failures


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("manifest", type=Path)
    parser.add_argument("output_directory", type=Path, nargs="?", help="keep the converted files and report in a new directory")
    parser.add_argument("--standard-heads", action="store_true", help="require neutral Head Part NIFs and verify their TRI morphs")
    args = parser.parse_args()
    executable = args.executable.resolve(strict=True)
    if args.output_directory is not None:
        failures = run_matrix(executable, args.manifest, args.output_directory, args.standard_heads)
    else:
        with TemporaryDirectory(prefix="face-template-matrix-", dir=Path.cwd()) as temporary:
            failures = run_matrix(executable, args.manifest, Path(temporary) / "results", args.standard_heads)
    raise SystemExit(bool(failures))

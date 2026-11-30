"""Check separate wall and fluid bodies through both fill-pipe exports."""
import csv
import io
import json
import math
from pathlib import Path
import re
import subprocess
import sys
import tempfile

exe, fixtures = sys.argv[1:]
pipe = Path(fixtures) / "straight_annular_pipe.step"


def fill_pipe(*output_args, source=pipe, material=7, check=True):
    return subprocess.run([exe, "fill-pipe", source, "--host", "solid:1",
                           "--material", str(material), "--density-g-cm3", "0.997",
                           *output_args], check=check, capture_output=True, text=True)

with tempfile.TemporaryDirectory() as directory:
    base = Path(directory)
    step = base / "filled.step"
    report = base / "filled.json"
    deck = base / "filled.i"
    fill_pipe("--out-step", step)
    subprocess.run([exe, "inspect", step, "--report", report], check=True)
    solids = json.loads(report.read_text())["solids"]
    assert len(solids) == 2
    fluid, wall = sorted(solids, key=lambda s: s["volume"])
    assert math.isclose(fluid["volume"], math.pi * 6**2 * 40, rel_tol=1e-8)
    assert math.isclose(wall["volume"], math.pi * (10**2 - 6**2) * 40, rel_tol=1e-8)

    result = fill_pipe("--out", deck)
    cells = deck.read_text().split("c Surface Cards")[0]
    assert re.search(r"^\d+ 7 -0\.997 ", cells, re.MULTILINE)
    wall_cell = re.search(r"^(\d+) 1 0 ", cells, re.MULTILINE)
    assert wall_cell
    assert "warning material_density_missing" in result.stderr
    assert f"MCNP cell {wall_cell[1]} uses material 1" in result.stderr

    fill_pipe("--phase", "solid", "--out", deck)
    assert re.search(r"^\d+ 7 -0\.997 ", deck.read_text(), re.MULTILINE)

    material_map = base / "materials.json"
    material_map.write_text(json.dumps([{
        "name": "steel wall", "label": "Open CASCADE STEP translator 8.0 1",
        "material": 12, "density": -7.85,
    }]))
    result = fill_pipe("--material-map", material_map, "--out", deck)
    assert "material_density_missing" not in result.stderr
    cells = deck.read_text().split("c Surface Cards")[0]
    assert re.search(r"^\d+ 12 -7\.85 ", cells, re.MULTILINE)
    assert re.search(r"^\d+ 7 -0\.997 ", cells, re.MULTILINE)

    original = subprocess.run([exe, "inspect", pipe, "--report", "-"],
                              check=True, capture_output=True, text=True)
    circuit = "medium:bore:" + json.loads(original.stdout)["solids"][0]["component_instance_id"]
    reference = base / "volumes.json"
    reference.write_text(json.dumps([
        {"material": 7, "expected_cm3": 5.0},
        {"material": 7, "circuit": circuit, "expected_cm3": 5.0},
        {"material": 9, "circuit": "missing branch", "expected_cm3": 1.25},
    ]))
    def rows(result):
        return {(int(row["material"]), row["circuit"]): row
                for row in csv.DictReader(io.StringIO(result.stdout))}

    before = rows(subprocess.run([exe, "inventory", pipe, "--expected", reference],
                                 check=True, capture_output=True, text=True))
    assert math.isclose(float(before[1, ""]["modeled_cm3"]), wall["volume"] / 1000)
    assert before[1, ""]["zero_density_bodies"] == "1"
    assert before[1, ""]["expected_cm3"] == ""
    assert before[1, ""]["assignment_source"] == "Document default (1)"
    assert float(before[7, ""]["difference_cm3"]) == -5
    after = rows(fill_pipe("--inventory", "--material-map", material_map, "--expected", reference))
    generated = after[7, circuit]
    assert generated["modeled_cm3"] == after[7, ""]["modeled_cm3"]
    assert math.isclose(float(generated["modeled_cm3"]), math.pi * 6**2 * 40 / 1000)
    assert math.isclose(float(generated["difference_cm3"]), fluid["volume"] / 1000 - 5)
    assert generated["assignment_source"] == "Generated medium (1)"
    assert after[12, ""]["assignment_source"] == "STEP material map (1)"
    assert after[12, ""]["zero_density_bodies"] == "0"
    assert after[9, "missing branch"]["assignment_source"] == "Missing from model"
    assert float(after[9, "missing branch"]["difference_cm3"]) == -1.25
    for invalid in ([{"material": 7, "expected_cm3": -1}],
                    [{"material": 7, "expected_cm3": 1, "circut": "typo"}],
                    [{"material": 7, "expected_cm3": 1}] * 2):
        reference.write_text(json.dumps(invalid))
        failed = fill_pipe("--inventory", "--expected", reference, check=False)
        assert failed.returncode and not failed.stdout

    # Rejection must preserve an earlier export in either format.
    for flag, path in [("--out", deck), ("--out-step", step)]:
        original = path.read_bytes()
        for number, args in [(1, []), (12, ["--material-map", material_map])]:
            result = fill_pipe(flag, path, *args, material=number, check=False)
            assert result.returncode and "material_id_in_use" in result.stderr
            assert path.read_bytes() == original

    rejected = base / "rejected.step"
    result = fill_pipe("--out-step", rejected, source=Path(fixtures) / "box.step", check=False)
    assert result.returncode and not rejected.exists()

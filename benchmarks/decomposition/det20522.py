"""Extract a placed occurrence from the DET-20522-A CATIA qualification model.

List paths with --inventory. Pass one of those paths to --occurrence and
--out to retain the complete subtree and its original chain of placements.
"""
import argparse
from array import array
from collections import defaultdict
import csv
import hashlib
import mmap
from pathlib import Path
import re


QUALIFIED_SHA256 = "c8d394f35deccf6acc2a837299dd6a250189f5b5e9e261d7c6a3cd7f4a2e6787"
QUOTED = re.compile(rb"'(?:[^']|'')*'")
REFERENCES = re.compile(rb"#(\d+)")


def references(record):
    return [int(field) for field in REFERENCES.findall(QUOTED.sub(b"''", record))]


class Assembly:
    def __init__(self, model):
        self.model = model
        self.offsets = array("I", [0])
        for match in re.finditer(rb"(?m)^#(\d+)=", model):
            number = int(match[1])
            if number >= len(self.offsets):
                self.offsets.extend(array("I", [0]) * (number + 1 - len(self.offsets)))
            self.offsets[number] = match.start()

        self.children = defaultdict(list)
        self.shapes = {}
        self.representations = defaultdict(list)
        self.geometry_links = defaultdict(list)
        self.placements = {}
        entities = re.compile(rb"(?m)^#\d+=(NEXT_ASSEMBLY_USAGE_OCCURRENCE|PRODUCT_DEFINITION_SHAPE|"
                              rb"SHAPE_DEFINITION_REPRESENTATION|SHAPE_REPRESENTATION_RELATIONSHIP|"
                              rb"CONTEXT_DEPENDENT_SHAPE_REPRESENTATION)\(")
        for match in entities.finditer(model):
            number = int(model[match.start() + 1:model.find(b"=", match.start())])
            fields = references(self.record(number))[1:]
            kind = match[1]
            if kind == b"NEXT_ASSEMBLY_USAGE_OCCURRENCE":
                parent, child = fields
                self.children[parent].append((number, child))
            elif kind == b"PRODUCT_DEFINITION_SHAPE":
                self.shapes[fields[0]] = number
            elif kind == b"SHAPE_DEFINITION_REPRESENTATION":
                self.representations[fields[0]].append((number, fields[1]))
            elif kind == b"SHAPE_REPRESENTATION_RELATIONSHIP":
                self.geometry_links[fields[0]].append(number)
            else:
                self.placements[fields[1]] = number
        roots = set(self.children) - {child for edges in self.children.values() for _, child in edges}
        self.root, = roots

    def record(self, number):
        start = self.offsets[number]
        end = self.model.find(b";\r\n", start)
        if not start or end < 0:
            raise ValueError(f"Missing STEP entity #{number}")
        return self.model[start:end + 1]

    def part_name(self, definition):
        formation = references(self.record(definition))[1]
        product = references(self.record(formation))[1]
        return QUOTED.search(self.record(product))[0][1:-1].decode("latin-1")

    def occurrences(self, definition, path):
        yield path, definition
        for usage, child in self.children.get(definition, []):
            yield from self.occurrences(child, f"{path}/{usage}")

    def extract(self, path, output):
        root, *chain = map(int, path.split("/"))
        if root != self.root:
            raise ValueError(f"The path must start at root #{self.root}")
        pending = []
        seen_definitions = set()

        def include_definition(definition):
            for link, rep in self.representations[self.shapes[definition]]:
                pending.append(link)
                pending.extend(self.geometry_links[rep])

        def include_subtree(definition):
            if definition in seen_definitions:
                return
            seen_definitions.add(definition)
            include_definition(definition)
            for usage, child in self.children.get(definition, []):
                pending.append(self.placements[self.shapes[usage]])
                include_subtree(child)

        current = root
        for usage in chain:
            include_definition(current)
            current = dict(self.children[current])[usage]
            pending.append(self.placements[self.shapes[usage]])
        include_subtree(current)

        selected = set()
        while pending:
            number = pending.pop()
            if number in selected:
                continue
            selected.add(number)
            pending.extend(references(self.record(number))[1:])
        with output.open("xb") as stream:
            stream.write(self.model[:self.model.find(b"DATA;") + 5] + b"\n")
            for number in sorted(selected):
                stream.write(self.record(number) + b"\n")
            stream.write(b"ENDSEC;\nEND-ISO-10303-21;\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("step", type=Path)
    parser.add_argument("--inventory", type=Path)
    parser.add_argument("--occurrence", help="root/usage/usage path from the inventory")
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if bool(args.occurrence) != bool(args.out) or not (args.inventory or args.out):
        parser.error("supply --inventory or both --occurrence and --out")
    with args.step.open("rb") as source, mmap.mmap(source.fileno(), 0, access=mmap.ACCESS_READ) as model:
        if hashlib.sha256(model).hexdigest() != QUALIFIED_SHA256:
            parser.error("this benchmark expects the qualified DET-20522-A source revision")
        assembly = Assembly(model)
        if args.inventory:
            with args.inventory.open("x", newline="") as stream:
                writer = csv.writer(stream, delimiter="\t")
                writer.writerow(["occurrence", "definition", "part_name", "child_occurrences"])
                for path, definition in assembly.occurrences(assembly.root, str(assembly.root)):
                    writer.writerow([path, definition, assembly.part_name(definition),
                                     len(assembly.children.get(definition, []))])
        if args.out:
            assembly.extract(args.occurrence, args.out)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Melowsyne Unipessoal Lda
# Author: Sascha G. Eurich <se@melowsyne.com>
#
# Erzeugt include/fountainer/datapoints/generated.hpp aus der EINEN Quelle
# der Wahrheit der Firmware (components/datapoints/dp_list.def) plus dem
# CLIENT-seitigen Poll-Policy-Overlay (tools/client_poll_policy.json).
#
# Warum ein Overlay?  Die Poll-Klasse ist eine Desktop-/Backend-Entscheidung
# und keine Firmware-Semantik (Konzept §13.3) — dp_list.def bleibt sauber.
#
# Aufruf:
#   python3 tools/generate_datapoints.py \
#       --dp-list ../fountainer_firmware/src/components/datapoints/dp_list.def
#
# Das Ergebnis wird EINGECHECKT: der Build braucht keinen Zugriff auf den
# Firmware-Baum. test_datapoint_catalog.cpp prueft den Schema-Hash.
from __future__ import annotations

import argparse
import hashlib
import json
import math
import re
import sys
from pathlib import Path

# Eine DP(...)-Zeile der dp_list.def: Name, Typ, Zugriff, Persistenz,
# NVS-ID, Default, Min, Max, Deadband.
DP_RE = re.compile(
    r"^DP\(\s*"
    r"(?P<name>[A-Za-z0-9_]+)\s*,\s*"
    r"(?P<type>[A-Z0-9]+)\s*,\s*"
    r"(?P<access>RO|RW|WO)\s*,\s*"
    r"(?P<persist>VOLATILE|NVS|STATIC)\s*,\s*"
    r"(?P<id>\d+)\s*,\s*"
    r"(?P<default>[^,]+?)\s*,\s*"
    r"(?P<min>[^,]+?)\s*,\s*"
    r"(?P<max>[^,]+?)\s*,\s*"
    r"(?P<deadband>[^)]+?)\s*\)"
)
# Optionale UI-Annotation am Zeilenende: /*@ key=value ... @*/
ANNOTATION_RE = re.compile(r"/\*@(?P<body>.*?)@\*/")

# Firmware-Typ -> C++-Werttyp der typisierten dp::-Konstante.
CPP_TYPE = {
    "BOOL": "bool",
    "U8": "std::uint8_t",
    "U16": "std::uint16_t",
    "U32": "std::uint32_t",
    "U64": "std::uint64_t",
    "I8": "std::int8_t",
    "I16": "std::int16_t",
    "I32": "std::int32_t",
    "F32": "float",
    "ENUM": "std::uint8_t",
    "STR": "std::string",
}
# Schreibweisen der dp_list.def -> Enumeratoren von DatapointType, Access
# und Persistence im generierten Code.
ENUM_TYPE = {
    "BOOL": "Bool", "U8": "U8", "U16": "U16", "U32": "U32", "U64": "U64",
    "I8": "I8", "I16": "I16", "I32": "I32", "F32": "F32",
    "ENUM": "Enum", "STR": "Str",
}
ENUM_ACCESS = {"RO": "ReadOnly", "RW": "ReadWrite", "WO": "WriteOnly"}
ENUM_PERSIST = {"VOLATILE": "Volatile", "NVS": "Nvs", "STATIC": "Static"}
# Zulaessige Werte des Poll-Policy-Overlays (Enumeratoren von PollClass).
POLL_CLASSES = {"Realtime", "Status", "Config", "OnConnect", "Disabled"}


def parse_number(token: str) -> float:
    """dp_list.def-Zahl -> float.  'NAN' und '0.05f' sind beide gueltig."""
    token = token.strip().rstrip("fF")
    if token.upper() == "NAN":
        return math.nan
    return float(token)


def parse_annotation(line: str) -> dict:
    """/*@ unit=bar dec=2 map=state fmt=datetime @*/ -> dict."""
    match = ANNOTATION_RE.search(line)
    if not match:
        return {}
    out = {}
    for token in match.group("body").split():
        if "=" not in token:
            continue
        key, _, value = token.partition("=")
        out[key] = value
    return out


# Liest alle DP(...)-Zeilen der dp_list.def in Dateireihenfolge und liefert
# je Datenpunkt ein dict mit Wire-Vertrag (Name, Typ, Zugriff, Persistenz,
# NVS-ID, Default, Min, Max, Deadband) und UI-Annotationen (unit, decimals,
# map, format; ohne Angabe "" bzw. -1). Zeilen, die nicht mit "DP("
# beginnen, werden uebergangen; eine nicht parsbare DP-Zeile oder ein
# unbekannter Typ bricht den Lauf ab.
def parse_dp_list(path: Path) -> list[dict]:
    points = []
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line.startswith("DP("):
            continue
        match = DP_RE.match(line)
        if not match:
            raise SystemExit(f"dp_list.def: unparsable line: {line}")
        annotation = parse_annotation(line)
        if match.group("type") not in CPP_TYPE:
            raise SystemExit(f"dp_list.def: unknown type {match.group('type')!r}")
        points.append(
            {
                "name": match.group("name"),
                "type": match.group("type"),
                "access": match.group("access"),
                "persist": match.group("persist"),
                "nvs_id": int(match.group("id")),
                "default": parse_number(match.group("default")),
                "min": parse_number(match.group("min")),
                "max": parse_number(match.group("max")),
                "deadband": parse_number(match.group("deadband")),
                "unit": annotation.get("unit", ""),
                "decimals": int(annotation["dec"]) if "dec" in annotation else -1,
                "map": annotation.get("map", ""),
                "format": annotation.get("fmt", ""),
            }
        )
    return points


def schema_hash(points: list[dict]) -> str:
    """Stabil ueber alles, was den WIRE-Vertrag beeinflusst (ohne Poll-Policy
    und ohne UI-Annotationen — die sind Client-Kosmetik)."""
    hasher = hashlib.sha256()
    for point in points:
        fields = (
            point["name"], point["type"], point["access"], point["persist"],
            str(point["nvs_id"]), repr(point["min"]), repr(point["max"]),
        )
        hasher.update(("\x1f".join(fields) + "\x1e").encode("utf-8"))
    return hasher.hexdigest()[:32]


# Zahl als C++-double-Literal: NaN (keine Grenze / kein Wert) wird zur
# Konstante kDatapointUnbounded, ganzzahlige Werte bekommen ".0", alles
# andere die kuerzeste exakte Darstellung.
def cpp_double(value: float) -> str:
    if math.isnan(value):
        return "kDatapointUnbounded"
    if value == int(value) and abs(value) < 1e15:
        return f"{int(value)}.0"
    return repr(value)


# Text als C++-Stringliteral; escaped werden nur Backslash und
# Anfuehrungszeichen (Steuerzeichen kommen in dp_list.def nicht vor).
def cpp_string(value: str) -> str:
    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


# Erzeugt den kompletten Text von generated.hpp: Schema-Hash und Anzahl,
# enum DatapointId (Index = Position in dp_list.def), Deskriptortabelle
# und die typisierten dp::-Konstanten. Die Poll-Klasse kommt aus dem
# Overlay (Eintrag je Datenpunkt, sonst dessen "default", sonst "Status").
# Bricht ab, wenn das Overlay unbekannte Datenpunkte oder eine unbekannte
# Poll-Klasse nennt. source ist nur der Dateiname fuer den Dateikopf.
def render(points: list[dict], policy: dict, source: str) -> str:
    default_class = policy.get("default", "Status")
    overrides = policy.get("datapoints", {})
    unknown = set(overrides) - {p["name"] for p in points}
    if unknown:
        raise SystemExit(
            "client_poll_policy.json nennt unbekannte Datenpunkte: "
            + ", ".join(sorted(unknown))
        )

    # Dateikopf, Includes und die globalen Konstanten.
    lines: list[str] = []
    out = lines.append
    out("// SPDX-License-Identifier: Apache-2.0")
    out("// Copyright (c) 2026 Melowsyne Unipessoal Lda")
    out("// Author: Sascha G. Eurich <se@melowsyne.com>")
    out("//")
    out("// Generierter Datenpunktkatalog (IDs, Deskriptortabelle, typisierte dp::-Konstanten).")
    out("// GENERIERT — NICHT VON HAND AENDERN.")
    out(f"// Quelle:  {source}")
    out("// Overlay: tools/client_poll_policy.json (Client-Poll-Policy)")
    out("// Neu erzeugen: python3 tools/generate_datapoints.py --dp-list <pfad>")
    out("#pragma once")
    out("")
    out("#include <array>")
    out("#include <cstddef>")
    out("#include <cstdint>")
    out("#include <limits>")
    out("#include <string_view>")
    out("")
    out("#include <fountainer/datapoints/datapoint.hpp>")
    out("")
    out("namespace fountainer {")
    out("")
    out("// Aendert sich, sobald ein Datenpunkt hinzukommt, verschwindet oder")
    out("// seinen Typ/Zugriff/Wertebereich aendert (UI-Annotationen zaehlen nicht).")
    out(f'inline constexpr std::string_view kDatapointSchemaHash = "{schema_hash(points)}";')
    out(f"inline constexpr std::size_t kDatapointCount = {len(points)};")
    out("")
    out("inline constexpr double kDatapointUnbounded =")
    out("    std::numeric_limits<double>::quiet_NaN();")
    out("")
    out("// Stabile Reihenfolge == Reihenfolge in dp_list.def == Index in der")
    out("// Deskriptortabelle. NICHT als persistenter Schluessel verwenden —")
    out("// dafuer ist der Wire-Name da.")
    out("enum class DatapointId : std::uint16_t {")
    for index, point in enumerate(points):
        out(f"    {point['name']} = {index},")
    out("};")
    out("")
    # Deskriptortabelle: eine Zeile je Datenpunkt. Das Zeilenformat wird
    # auch von tools/fake_device.py per regulaerem Ausdruck gelesen.
    out("inline constexpr std::array<DatapointDescriptor, kDatapointCount>")
    out("    kDatapointDescriptors = {{")
    for index, point in enumerate(points):
        poll = overrides.get(point["name"], default_class)
        if poll not in POLL_CLASSES:
            raise SystemExit(f"unbekannte Poll-Klasse {poll!r} fuer {point['name']}")
        meta = (
            f"{{{cpp_string(point['unit'])}, {point['decimals']}, "
            f"{cpp_double(point['deadband'])}, {cpp_string(point['map'])}, "
            f"{cpp_string(point['format'])}}}"
        )
        out(f"        // [{index:3d}] {point['name']}")
        out(
            f"        {{{index}, {cpp_string(point['name'])}, "
            f"DatapointType::{ENUM_TYPE[point['type']]}, "
            f"Access::{ENUM_ACCESS[point['access']]}, "
            f"Persistence::{ENUM_PERSIST[point['persist']]}, "
            f"{point['nvs_id']}, {cpp_double(point['default'])}, "
            f"{cpp_double(point['min'])}, {cpp_double(point['max'])}, "
            f"{meta}, PollClass::{poll}}},"
        )
    out("    }};")
    out("")
    # descriptor() kann erst hier definiert werden, weil es die Tabelle
    # braucht; danach die typisierten Konstanten im Namespace dp.
    out("template <typename T, Access A, Persistence P>")
    out("constexpr const DatapointDescriptor&")
    out("Datapoint<T, A, P>::descriptor() const noexcept")
    out("{")
    out("    return kDatapointDescriptors[index];")
    out("}")
    out("")
    out("// Typisierte Konstanten — die Default-API (Konzept §10.1).")
    out("//   client.datapoints().read(dp::Fon_Current_Pressure)  -> Result<float>")
    out("namespace dp {")
    out("")
    for index, point in enumerate(points):
        cpp_type = CPP_TYPE[point["type"]]
        access = ENUM_ACCESS[point["access"]]
        persist = ENUM_PERSIST[point["persist"]]
        out(
            f"inline constexpr Datapoint<{cpp_type}, Access::{access}, "
            f"Persistence::{persist}>"
        )
        out(f"    {point['name']}{{{index}, {cpp_string(point['name'])}}};")
    out("")
    out("}  // namespace dp")
    out("")
    out("}  // namespace fountainer")
    return "\n".join(lines) + "\n"


# Kommandozeile: dp_list.def und Overlay einlesen, Header rendern und
# schreiben. Mit --check wird nichts geschrieben, sondern nur mit der
# eingecheckten Datei verglichen. Exit-Code 0 = geschrieben bzw. aktuell,
# 1 = veraltet (--check), 2 = dp_list.def nicht gefunden.
def main() -> int:
    repo = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--dp-list",
        type=Path,
        default=repo.parent / "fountainer_firmware/src/components/datapoints/dp_list.def",
        help="Pfad zur dp_list.def der Firmware",
    )
    parser.add_argument("--policy", type=Path, default=repo / "tools/client_poll_policy.json")
    parser.add_argument(
        "--out", type=Path, default=repo / "include/fountainer/datapoints/generated.hpp"
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="nur pruefen, ob die eingecheckte Datei aktuell ist (Exit 1 sonst)",
    )
    args = parser.parse_args()

    if not args.dp_list.is_file():
        print(f"dp_list.def nicht gefunden: {args.dp_list}", file=sys.stderr)
        return 2

    points = parse_dp_list(args.dp_list)
    policy = json.loads(args.policy.read_text(encoding="utf-8"))
    rendered = render(points, policy, args.dp_list.name)

    if args.check:
        current = args.out.read_text(encoding="utf-8") if args.out.is_file() else ""
        if current != rendered:
            print(f"{args.out} ist NICHT aktuell — neu generieren.", file=sys.stderr)
            return 1
        print(f"{args.out}: aktuell ({len(points)} Datenpunkte)")
        return 0

    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(rendered, encoding="utf-8")
    print(f"{args.out}: {len(points)} Datenpunkte, schema {schema_hash(points)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

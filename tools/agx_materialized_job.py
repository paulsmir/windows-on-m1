"""Canonical, bounded capture of one materialized m1n1 AGX render job.

This is an evidence format, not a Windows-facing ABI.  It preserves the exact
bytes that m1n1 submitted successfully so the KMD translation layer can be
compared against a known-good AGX-side contract without guessing fields.
"""

import hashlib
import io
import json
import struct
import zipfile
from bisect import bisect_right

from tools.agx_frame_fixture import _canonical_zip_bytes


MAX_MATERIALIZED_OBJECTS = 512
MAX_MATERIALIZED_BYTES = 64 * 1024 * 1024

# These encodings are part of the materialized-job producer in m1n1's
# agx/context.py and agx/render.py.  They are deliberately not a generic
# "try clearing high bits" heuristic.
BM_PAGE_SIZE = 0x8000
TA_GPU_VA_FLAG_MASKS = (
    0x8000_0000_0000_0000,
    0x3000_0000_0000_0000,
    0x0004_0000_0000_0000,
)


class MaterializedJobError(RuntimeError):
    """The materialized job cannot be represented safely and completely."""


def _integer(value, name):
    if isinstance(value, bool):
        raise MaterializedJobError(f"{name} must be an integer")
    try:
        result = int(value)
    except (TypeError, ValueError) as exc:
        raise MaterializedJobError(f"{name} must be an integer") from exc
    if result < 0:
        raise MaterializedJobError(f"{name} must not be negative")
    return result


def _plain_flags(flags):
    result = {}
    for key, value in sorted(dict(flags or {}).items(), key=lambda item: str(item[0])):
        result[str(key)] = _integer(value, f"map flag {key}")
    return result


def _roots(values, name):
    roots = tuple(_integer(value, f"{name} root") for value in values)
    if not roots:
        raise MaterializedJobError(f"{name} queue roots are empty")
    if len(roots) > 8:
        raise MaterializedJobError(f"{name} queue roots exceed the bounded limit")
    return roots


def capture_materialized_job(
    *,
    objects,
    read_physical,
    ta_roots,
    d3_roots,
    context_id,
    queue_index,
    chip_generation,
    firmware_version,
):
    """Return canonical zip bytes for one already materialized render job."""

    materialized = tuple(objects)
    if not materialized or len(materialized) > MAX_MATERIALIZED_OBJECTS:
        raise MaterializedJobError("materialized object count is outside limits")
    ta_roots = _roots(ta_roots, "TA")
    d3_roots = _roots(d3_roots, "3D")
    context_id = _integer(context_id, "context_id")
    queue_index = _integer(queue_index, "queue_index")
    if not chip_generation or not firmware_version:
        raise MaterializedJobError("AGX identity is incomplete")

    entries = []
    members = {}
    seen = set()
    total_bytes = 0
    addresses = set()
    for obj in sorted(materialized, key=lambda item: (int(item._ctx), int(item._addr))):
        if bool(getattr(obj, "_dead", False)):
            raise MaterializedJobError("dead object exists in materialized job")
        ctx = _integer(obj._ctx, "object context")
        address = _integer(obj._addr, "object GPU address")
        physical = _integer(obj._paddr, "object physical address")
        size = _integer(obj._size, "object size")
        if size == 0 or size > MAX_MATERIALIZED_BYTES:
            raise MaterializedJobError("object size limit exceeded")
        identity = (ctx, address)
        if identity in seen:
            raise MaterializedJobError("duplicate object GPU address")
        seen.add(identity)
        addresses.add(address)
        total_bytes += size
        if total_bytes > MAX_MATERIALIZED_BYTES:
            raise MaterializedJobError("materialized job size limit exceeded")

        cached = getattr(obj, "_data", None)
        data = bytes(cached) if cached is not None else bytes(read_physical(physical, size))
        if len(data) != size:
            raise MaterializedJobError("short physical read while capturing object")
        member = f"objects/ctx{ctx:02x}_{address:012x}.bin"
        members[member] = data
        entries.append({
            "context_id": ctx,
            "gpu_va": address,
            "physical_address": physical,
            "size": size,
            "name": str(getattr(obj, "_name", "unnamed")),
            "map_flags": _plain_flags(getattr(obj, "_map_flags", {})),
            "member": member,
            "sha256": hashlib.sha256(data).hexdigest(),
        })

    for root in ta_roots + d3_roots:
        if root not in addresses:
            raise MaterializedJobError(f"queue root {root:#x} is not a captured object")

    manifest = {
        "format": "apple-agx-materialized-job",
        "version": 2,
        "chip_generation": str(chip_generation),
        "firmware_version": str(firmware_version),
        "context_id": context_id,
        "queue_index": queue_index,
        "ta_roots": list(ta_roots),
        "d3_roots": list(d3_roots),
        "object_count": len(entries),
        "total_bytes": total_bytes,
        "objects": entries,
    }
    members["manifest.json"] = json.dumps(
        manifest, sort_keys=True, separators=(",", ":")
    ).encode("utf-8")
    return _canonical_zip_bytes(members)


def validate_materialized_job(payload):
    """Validate and return the manifest of a captured materialized job."""

    try:
        archive = zipfile.ZipFile(io.BytesIO(bytes(payload)))
    except (TypeError, ValueError, zipfile.BadZipFile) as exc:
        raise MaterializedJobError("materialized job is not a zip archive") from exc
    with archive:
        names = archive.namelist()
        if len(names) != len(set(names)) or "manifest.json" not in names:
            raise MaterializedJobError("materialized job member set is invalid")
        try:
            manifest = json.loads(archive.read("manifest.json"))
        except (KeyError, UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise MaterializedJobError("materialized job manifest is invalid") from exc
        if not isinstance(manifest, dict):
            raise MaterializedJobError("materialized job manifest is invalid")
        if (manifest.get("format") != "apple-agx-materialized-job" or
                manifest.get("version") not in (1, 2)):
            raise MaterializedJobError("materialized job format is unsupported")
        entries = manifest.get("objects")
        if not isinstance(entries, list) or not entries or len(entries) > MAX_MATERIALIZED_OBJECTS:
            raise MaterializedJobError("materialized object count is outside limits")
        if manifest.get("object_count") != len(entries):
            raise MaterializedJobError("materialized object count mismatch")

        expected_members = {"manifest.json"}
        addresses = set()
        identities = set()
        total_bytes = 0
        for item in entries:
            if not isinstance(item, dict):
                raise MaterializedJobError("materialized object entry is invalid")
            ctx = _integer(item.get("context_id"), "object context")
            address = _integer(item.get("gpu_va"), "object GPU address")
            if manifest["version"] >= 2:
                _integer(item.get("physical_address"), "object physical address")
            size = _integer(item.get("size"), "object size")
            member = item.get("member")
            digest = item.get("sha256")
            if not isinstance(member, str) or not member.startswith("objects/"):
                raise MaterializedJobError("materialized object member is invalid")
            if not isinstance(digest, str) or len(digest) != 64:
                raise MaterializedJobError("materialized object hash is invalid")
            identity = (ctx, address)
            if identity in identities or member in expected_members:
                raise MaterializedJobError("duplicate materialized object")
            identities.add(identity)
            addresses.add(address)
            expected_members.add(member)
            total_bytes += size
            if size == 0 or size > MAX_MATERIALIZED_BYTES or total_bytes > MAX_MATERIALIZED_BYTES:
                raise MaterializedJobError("materialized job size limit exceeded")
            try:
                data = archive.read(member)
            except KeyError as exc:
                raise MaterializedJobError("materialized job member set is invalid") from exc
            if len(data) != size:
                raise MaterializedJobError("materialized object size mismatch")
            if hashlib.sha256(data).hexdigest() != digest:
                raise MaterializedJobError("materialized object hash mismatch")

        if set(names) != expected_members:
            raise MaterializedJobError("materialized job member set is invalid")
        if manifest.get("total_bytes") != total_bytes:
            raise MaterializedJobError("materialized total byte count mismatch")
        for queue_name in ("ta_roots", "d3_roots"):
            roots = manifest.get(queue_name)
            if not isinstance(roots, list):
                raise MaterializedJobError("materialized queue roots are invalid")
            roots = _roots(roots, queue_name)
            if any(root not in addresses for root in roots):
                raise MaterializedJobError("materialized queue root is missing")
        return manifest


def analyze_exact_relocations(payload):
    """Return exact captured-object GPU-VA references and root reachability.

    AGX structures also contain packed, flagged, and physical addresses.  This
    analyzer intentionally reports only unmodified 64-bit GPU virtual addresses;
    callers must not treat the absence of an edge as proof that no relationship
    exists.  The result is nevertheless sufficient to identify the directly
    relocatable part of a known-good materialized submission without guessing.
    """

    manifest = validate_materialized_job(payload)
    by_address = {}
    by_physical = {}
    for item in manifest["objects"]:
        address = item["gpu_va"]
        if address in by_address:
            raise MaterializedJobError(
                "duplicate GPU address makes relocation analysis ambiguous"
            )
        by_address[address] = item
        if manifest["version"] >= 2:
            physical = item["physical_address"]
            if physical in by_physical:
                raise MaterializedJobError(
                    "duplicate physical address makes relocation analysis ambiguous"
                )
            by_physical[physical] = item

    relocations = []
    relocation_keys = set()
    adjacency = {address: set() for address in by_address}

    def add_relocation(source, offset, address_space, target, encoding,
                       target_offset=0, encoding_bits=0):
        key = (source["gpu_va"], offset, address_space, target["gpu_va"], encoding)
        if key in relocation_keys:
            return
        relocation_keys.add(key)
        relocations.append({
            "source_context_id": source["context_id"],
            "source_gpu_va": source["gpu_va"],
            "source_name": source["name"],
            "offset": offset,
            "address_space": address_space,
            "encoding": encoding,
            "encoding_bits": encoding_bits,
            "target_context_id": target["context_id"],
            "target_gpu_va": target["gpu_va"],
            "target_offset": target_offset,
            "target_name": target["name"],
        })
        adjacency[source["gpu_va"]].add(target["gpu_va"])

    def make_ranges(entries, field):
        ordered = sorted((item[field], item) for item in entries)
        return tuple(start for start, _item in ordered), tuple(
            item for _start, item in ordered
        )

    def find_containing(address, ranges, field):
        starts, entries = ranges
        index = bisect_right(starts, address) - 1
        if index >= 0:
            item = entries[index]
            start = item[field]
            if address < start + item["size"]:
                return item, address - start
        return None, 0

    objects = manifest["objects"]
    gpu_ranges = make_ranges(objects, "gpu_va")
    physical_ranges = (
        make_ranges(objects, "physical_address")
        if manifest["version"] >= 2 else ((), ())
    )
    with zipfile.ZipFile(io.BytesIO(bytes(payload))) as archive:
        for source in objects:
            data = archive.read(source["member"])
            for offset in range(max(0, len(data) - 7)):
                target_address = struct.unpack_from("<Q", data, offset)[0]
                target, target_offset = find_containing(
                    target_address, gpu_ranges, "gpu_va"
                )
                address_space = "gpu_va"
                if target is None:
                    target, target_offset = find_containing(
                        target_address, physical_ranges, "physical_address"
                    )
                    address_space = "physical"
                if target is None:
                    if source["name"] == "WorkCommandTA":
                        for flag_mask in TA_GPU_VA_FLAG_MASKS:
                            if target_address & flag_mask != flag_mask:
                                continue
                            candidate = target_address & ~flag_mask
                            target, target_offset = find_containing(
                                candidate, gpu_ranges, "gpu_va"
                            )
                            if target is not None:
                                add_relocation(
                                    source, offset, "gpu_va", target,
                                    "ta_flagged_gpu_va", target_offset,
                                    target_address ^ candidate,
                                )
                                break
                    continue
                add_relocation(
                    source, offset, address_space, target,
                    "exact_u64", target_offset,
                )

            if source["name"] in ("BM PageList", "BM BlockList"):
                page_targets = {
                    item["gpu_va"] // BM_PAGE_SIZE: item
                    for item in objects
                    if item["gpu_va"] % BM_PAGE_SIZE == 0
                }
                for offset in range(0, len(data) - 3, 4):
                    page_number = struct.unpack_from("<I", data, offset)[0]
                    target = page_targets.get(page_number)
                    if target is not None:
                        add_relocation(
                            source, offset, "gpu_va", target,
                            "gpu_va_page_32k_u32",
                        )

    roots = tuple(manifest["ta_roots"] + manifest["d3_roots"])
    reachable = set(roots)
    pending = list(roots)
    while pending:
        source_address = pending.pop()
        for target_address in adjacency[source_address]:
            if target_address not in reachable:
                reachable.add(target_address)
                pending.append(target_address)

    reachable_objects = []
    unreachable_objects = []
    for item in manifest["objects"]:
        summary = {
            "context_id": item["context_id"],
            "gpu_va": item["gpu_va"],
            "name": item["name"],
        }
        if item["gpu_va"] in reachable:
            reachable_objects.append(summary)
        else:
            unreachable_objects.append(summary)

    return {
        "format": "apple-agx-exact-relocation-analysis",
        "version": 1,
        "object_count": manifest["object_count"],
        "relocation_count": len(relocations),
        "relocations": relocations,
        "reachable_object_count": len(reachable_objects),
        "reachable_objects": reachable_objects,
        "unreachable_objects": unreachable_objects,
    }


def _template_object_id(item):
    return f"ctx{item['context_id']:02x}_{item['gpu_va']:016x}"


def build_relocation_template(payload):
    """Build a canonical relocatable archive for the submitted object graph."""

    capture = validate_materialized_job(payload)
    analysis = analyze_exact_relocations(payload)
    reachable = {item["gpu_va"] for item in analysis["reachable_objects"]}
    objects = [item for item in capture["objects"] if item["gpu_va"] in reachable]
    by_address = {item["gpu_va"]: item for item in objects}
    members = {}
    template_objects = []
    with zipfile.ZipFile(io.BytesIO(bytes(payload))) as archive:
        for item in objects:
            data = archive.read(item["member"])
            member = f"objects/{_template_object_id(item)}.bin"
            members[member] = data
            template_objects.append({
                "id": _template_object_id(item),
                "context_id": item["context_id"],
                "original_gpu_va": item["gpu_va"],
                "original_physical_address": item.get("physical_address"),
                "size": item["size"],
                "name": item["name"],
                "map_flags": item["map_flags"],
                "member": member,
                "sha256": hashlib.sha256(data).hexdigest(),
            })

    relocations = []
    for item in analysis["relocations"]:
        if (item["source_gpu_va"] not in reachable or
                item["target_gpu_va"] not in reachable):
            continue
        source = by_address[item["source_gpu_va"]]
        target = by_address[item["target_gpu_va"]]
        relocations.append({
            "source_id": _template_object_id(source),
            "source_offset": item["offset"],
            "target_id": _template_object_id(target),
            "target_offset": item["target_offset"],
            "address_space": item["address_space"],
            "encoding": item["encoding"],
            "encoding_bits": item["encoding_bits"],
        })

    manifest = {
        "format": "apple-agx-relocation-template",
        "version": 1,
        "chip_generation": capture["chip_generation"],
        "firmware_version": capture["firmware_version"],
        "context_id": capture["context_id"],
        "queue_index": capture["queue_index"],
        "ta_roots": capture["ta_roots"],
        "d3_roots": capture["d3_roots"],
        "object_count": len(template_objects),
        "relocation_count": len(relocations),
        "objects": template_objects,
        "relocations": relocations,
    }
    members["manifest.json"] = json.dumps(
        manifest, sort_keys=True, separators=(",", ":")
    ).encode("utf-8")
    return _canonical_zip_bytes(members)


def validate_relocation_template(payload):
    """Validate and return one canonical relocation-template manifest."""

    try:
        archive = zipfile.ZipFile(io.BytesIO(bytes(payload)))
    except (TypeError, ValueError, zipfile.BadZipFile) as exc:
        raise MaterializedJobError("relocation template is not a zip archive") from exc
    with archive:
        try:
            manifest = json.loads(archive.read("manifest.json"))
        except (KeyError, UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise MaterializedJobError("relocation template manifest is invalid") from exc
        if (not isinstance(manifest, dict) or
                manifest.get("format") != "apple-agx-relocation-template" or
                manifest.get("version") != 1):
            raise MaterializedJobError("relocation template format is unsupported")
        objects = manifest.get("objects")
        relocations = manifest.get("relocations")
        if (not isinstance(objects, list) or not objects or
                manifest.get("object_count") != len(objects)):
            raise MaterializedJobError("relocation template object set is invalid")
        if (not isinstance(relocations, list) or
                manifest.get("relocation_count") != len(relocations)):
            raise MaterializedJobError("relocation template relocation set is invalid")
        ids = set()
        addresses = set()
        expected_members = {"manifest.json"}
        by_id = {}
        for item in objects:
            object_id = item.get("id")
            address = _integer(item.get("original_gpu_va"), "original GPU address")
            size = _integer(item.get("size"), "template object size")
            member = item.get("member")
            if (not isinstance(object_id, str) or object_id in ids or
                    address in addresses or size == 0 or
                    not isinstance(member, str) or member in expected_members):
                raise MaterializedJobError("relocation template object is invalid")
            ids.add(object_id)
            addresses.add(address)
            expected_members.add(member)
            by_id[object_id] = item
            try:
                data = archive.read(member)
            except KeyError as exc:
                raise MaterializedJobError("relocation template member is missing") from exc
            if len(data) != size or hashlib.sha256(data).hexdigest() != item.get("sha256"):
                raise MaterializedJobError("relocation template object data is invalid")
        if set(archive.namelist()) != expected_members:
            raise MaterializedJobError("relocation template member set is invalid")
        allowed_encodings = {"exact_u64", "ta_flagged_gpu_va", "gpu_va_page_32k_u32"}
        for relocation in relocations:
            source = by_id.get(relocation.get("source_id"))
            target = by_id.get(relocation.get("target_id"))
            offset = _integer(relocation.get("source_offset"), "relocation offset")
            encoding = relocation.get("encoding")
            width = 4 if encoding == "gpu_va_page_32k_u32" else 8
            if (source is None or target is None or encoding not in allowed_encodings or
                    offset + width > source["size"]):
                raise MaterializedJobError("relocation template edge is invalid")
        if any(root not in addresses for root in manifest.get("ta_roots", ())):
            raise MaterializedJobError("TA template root is missing")
        if any(root not in addresses for root in manifest.get("d3_roots", ())):
            raise MaterializedJobError("3D template root is missing")
        return manifest


def instantiate_relocation_template(payload, gpu_addresses, physical_addresses=None):
    """Instantiate template bytes at caller-owned GPU and physical addresses."""

    manifest = validate_relocation_template(payload)
    gpu_addresses = dict(gpu_addresses)
    physical_addresses = dict(physical_addresses or {})
    by_id = {item["id"]: item for item in manifest["objects"]}
    relocated_gpu = {}
    relocated_physical = {}
    for item in manifest["objects"]:
        original = item["original_gpu_va"]
        if original not in gpu_addresses:
            raise MaterializedJobError(
                f"missing relocated GPU address for {original:#x}"
            )
        relocated_gpu[item["id"]] = _integer(
            gpu_addresses[original], "relocated GPU address"
        )
        original_physical = item.get("original_physical_address")
        if original_physical in physical_addresses:
            relocated_physical[item["id"]] = _integer(
                physical_addresses[original_physical], "relocated physical address"
            )

    blobs = {}
    with zipfile.ZipFile(io.BytesIO(bytes(payload))) as archive:
        for item in manifest["objects"]:
            blobs[item["id"]] = bytearray(archive.read(item["member"]))

    for relocation in manifest["relocations"]:
        source = by_id[relocation["source_id"]]
        target = by_id[relocation["target_id"]]
        source_blob = blobs[source["id"]]
        offset = relocation["source_offset"]
        target_offset = relocation["target_offset"]
        encoding = relocation["encoding"]
        if relocation["address_space"] == "physical":
            if target["id"] not in relocated_physical:
                raise MaterializedJobError(
                    f"missing relocated physical address for {target['id']}"
                )
            address = relocated_physical[target["id"]] + target_offset
        else:
            address = relocated_gpu[target["id"]] + target_offset

        if encoding == "exact_u64":
            struct.pack_into("<Q", source_blob, offset, address)
        elif encoding == "ta_flagged_gpu_va":
            bits = relocation["encoding_bits"]
            if address & bits:
                raise MaterializedJobError("relocated GPU address overlaps TA flag bits")
            struct.pack_into("<Q", source_blob, offset, address | bits)
        elif encoding == "gpu_va_page_32k_u32":
            if target_offset != 0 or address % BM_PAGE_SIZE:
                raise MaterializedJobError("buffer-manager target is not 32-KiB aligned")
            page_number = address // BM_PAGE_SIZE
            if page_number > 0xFFFF_FFFF:
                raise MaterializedJobError("buffer-manager page number exceeds 32 bits")
            struct.pack_into("<I", source_blob, offset, page_number)
        else:
            raise MaterializedJobError("unsupported relocation encoding")

    return {
        "objects": [
            {
                "id": item["id"],
                "original_gpu_va": item["original_gpu_va"],
                "gpu_va": relocated_gpu[item["id"]],
                "size": item["size"],
                "name": item["name"],
                "data": bytes(blobs[item["id"]]),
            }
            for item in manifest["objects"]
        ],
        "ta_roots": [gpu_addresses[root] for root in manifest["ta_roots"]],
        "d3_roots": [gpu_addresses[root] for root in manifest["d3_roots"]],
    }

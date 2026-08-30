# Fixed G13G Mesa/Asahi pipeline bundles

`tools/mesa_fixed_pipeline_bundle.py` is a host-only provenance packer and
verifier for fixed compute-pipeline artifacts. It does not invoke a GPU, install
a driver, compile Mesa, or claim that a packaged binary is executable on AGX.
It never enables `SupportKernelModeCommandBuffer`.

The immutable contract in `config/mesa-g13g-fixed-pipelines.json` pins:

- Mesa repository `https://gitlab.freedesktop.org/asahilina/mesa.git` at
  `7a4f24061fa56ef7eff12132dd7b1461d5a890d8`;
- target tuple `J313 / G13 / G / V13_5 / compute`;
- compiler component name `mesa-asahi-agx-compiler`; and
- bundle ABI `j313-g13g-mesa-asahi-fixed-compute-pipeline-bundle`, version 1.

## Generator input

Generation consumes a compiler receipt plus the files referenced by it. Paths
are relative to the receipt and may not be symlinks or escape its directory.
Every identity field and SHA-256 is mandatory; unknown fields are rejected.

```json
{
  "schema_version": 1,
  "mesa_revision": "7a4f24061fa56ef7eff12132dd7b1461d5a890d8",
  "target": {
    "firmware_version": "V13_5",
    "gpu_generation": "G13",
    "gpu_variant": "G",
    "pipeline_stage": "compute",
    "platform": "J313"
  },
  "compiler": {
    "name": "mesa-asahi-agx-compiler",
    "version": "<exact producing compiler version>",
    "executable_sha256": "<64 lowercase hex characters>",
    "build_id_sha256": "<64 lowercase hex characters>"
  },
  "pipelines": [
    {
      "name": "copy_u32",
      "binary": "copy_u32.bin",
      "binary_sha256": "<64 lowercase hex characters>",
      "descriptor_metadata": "copy_u32.descriptor",
      "descriptor_metadata_sha256": "<64 lowercase hex characters>"
    }
  ]
}
```

The descriptor metadata is deliberately opaque. This scaffold preserves its
exact bytes and hash instead of guessing an unpublished compiler descriptor
schema. If the producing compiler cannot provide those exact bytes and their
hash, generation fails closed.

```sh
python3 tools/mesa_fixed_pipeline_bundle.py generate \
  --receipt /path/to/compiler-receipt.json \
  --output /path/to/fixed-pipelines
```

## Generated bundle

The output directory contains:

```text
MANIFEST.json
pipelines/<name>.bin
pipelines/<name>.descriptor
```

`MANIFEST.json` records the contract hash, Mesa source identity, target tuple,
ABI, exact compiler identity, and size/SHA-256 of every binary and descriptor.
It also records `provenance_scope` as `identity-and-hash-only`,
`executable_gpu_semantics_verified` as `false`, and
`support_kernel_mode_command_buffer` as `false`. No timestamps or source paths
are emitted, so identical inputs produce byte-identical bundles.

Verification rejects identity drift, missing or extra files, symlinks, size or
hash changes, incomplete compiler metadata, and capability-claim changes:

```sh
python3 tools/mesa_fixed_pipeline_bundle.py verify \
  --bundle /path/to/fixed-pipelines
```

Both commands emit one `MESA_PIPELINE_RESULT` line. A rejected operation exits
nonzero and emits `MESA_PIPELINE_RESULT=rejected`.

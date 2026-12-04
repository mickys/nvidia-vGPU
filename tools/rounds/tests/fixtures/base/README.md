# PT-29 domain baselines

`old-builder.xml` and `old-slot.xml` are outputs from the pure `domain_xml`
function in `windrivers2/tools/vgpu_rounds.py` at
`f74631c9d5462737539717b9a405e8a3484c58fe`. An offline Python AST extraction
evaluated only that function and its constants. The configuration and UUIDs
came from the PT-18 `../host/edi-inventory.jsonl` replies. The builder input
uses c01's mdev and the support media path from the old builder flow. The slot
input uses c01's configuration, a work disk, and no media. Both use the old
VGA default without a managed partition.

The same PT-18 inventory has libvirt-normalized inactive XML for c00 through
c04. Tests compare against both baselines by removing the one new channel
from the generated XML and comparing every other byte.

`fake-recipe.toml` is a synthetic fixture for the DESIGN v7.4 parser and
fake host. Its Windows build and virtio-win pins follow §16.1. The runner
tool ID and host replies are synthetic. Replace these with the installed
tool ID and recorded host replies when qualifying the native build.

# sheng Android/macOS build candidate

This branch targets the inspected 8 GiB / 256 GB sheng tablet. It starts from device
v1.0.0, pins the core, NativeMetal and UEFI sources, and prepares a separate unixnu
partition with 96 GiB of persistent Data. The tablet has not been repartitioned.

Run package with os=macos, page_size=16k, ram=8gb, init_data=true and data_size_gib=96.
The workflow patches the pinned ShengUfs root selector in its checkout, records the
changed source hash, and limits boot images to 192 MiB.

Python 3.14 streams OS, SystemOS and App from their read-only IPSW disks into a
SHNGROOT v2 Zstandard image. It verifies the shipped RSA3072 policies, original
image hashes, ordered block tables, kernel owner anchor and storage bounds. No
intermediate raw root image or tablet access is required.

Keep images-macos-16k-8gb, root-macos-16k-8gb and installation-seed-macos-16k from
the same successful job. Artifacts expire after one day. Use
scripts/decompress-sheng-root.py with Python 3.14 to decompress and verify the root.

Synthetic Zstandard/container/signature checks and rejection cases passed. macOS
CI and tablet boot remain untested. Recovery boot, root ADB, six GPT copies and
current startup backups were checked on the tablet. Repartitioning, Android
filesystem preparation and a permanent two-system menu are separate steps. The
single-system userdata flashing instructions do not apply. See the Chinese guide
for exact host commands.

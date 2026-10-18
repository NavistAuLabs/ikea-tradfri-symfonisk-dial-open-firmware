#!/usr/bin/env python3
"""
Idempotent injector: patches sdk/gecko_sdk/app/zcl/sample-extensions.xml with
project-specific ZCL cluster extensions tracked under tools/zcl/.

Each fragment file in tools/zcl/*.xml is inserted before the final </configurator>
tag, wrapped in BEGIN/END sentinel comment markers keyed by the fragment's
<define>. On re-run: identical content is left alone; CHANGED fragment content
REPLACES the previously injected block (this is what makes editing a tracked
fragment — e.g. adding a command to the cluster — take effect on the next build;
the original skip-if-present guard silently shipped stale ZCL and cost a link
error against a missing fill function, 2026-07-03).

Legacy migration: blocks injected by the pre-marker version of this script (no
BEGIN/END comments) are located by the fragment's leading XML comment header and
the following </cluster> close, then replaced with a marker-wrapped block.

Usage: python3 tools/apply-zcl-extensions.py <repo-root>
"""
import os
import re
import sys


def marker_pair(sentinel):
    return (f"<!-- BEGIN zcl-extension {sentinel} -->",
            f"<!-- END zcl-extension {sentinel} -->")


SDK_SAMPLE_CLUSTER = re.compile(
    r'[ \t]*<cluster manufacturerCode="0x1002">\s*<name>Sample Mfg Specific Cluster</name>'
    r'.*?</cluster>[ \t]*\n', re.DOTALL)


def drop_sdk_sample_cluster(target_path):
    """The SDK's sample extensions define a demo cluster at 0xFC00 / mfg 0x1002,
    the same (cluster, mfg) pair as our gesture cluster; ZAP codegen crashes on
    the duplicate. Remove the demo (idempotent)."""
    with open(target_path) as f:
        target = f.read()
    new_target = SDK_SAMPLE_CLUSTER.sub("", target, count=1)
    if new_target != target:
        with open(target_path, "w") as f:
            f.write(new_target)
        print(f"  dropped SDK demo cluster 'Sample Mfg Specific Cluster' (0xFC00/0x1002)")


def inject_fragment(target_path, fragment_path):
    with open(fragment_path) as f:
        fragment = f.read().strip("\n")

    m = re.search(r"<define>(\w+)</define>", fragment)
    if not m:
        print(f"  SKIP {fragment_path}: no <define> found, cannot guard idempotency", file=sys.stderr)
        return
    sentinel = m.group(1)  # e.g. SYMFONISK_GESTURE_CLUSTER
    begin, end = marker_pair(sentinel)
    block = f"{begin}\n{fragment}\n{end}"

    with open(target_path) as f:
        target = f.read()

    if begin in target and end in target:
        # Marker-wrapped block exists: replace iff content changed.
        bi = target.index(begin)
        ei = target.index(end) + len(end)
        if target[bi:ei] == block:
            print(f"  up to date: {sentinel} in {os.path.basename(target_path)}")
            return
        new_target = target[:bi] + block + target[ei:]
        with open(target_path, "w") as f:
            f.write(new_target)
        print(f"  replaced (changed): {sentinel} in {os.path.basename(target_path)}")
        return

    if sentinel in target:
        # Legacy un-marked injection: locate by the fragment's leading comment
        # header and the next </cluster> close, then replace with a marked block.
        header_m = re.match(r"\s*(<!--.*?-->)", fragment, re.DOTALL)
        header = header_m.group(1).splitlines()[0].strip() if header_m else None
        start = target.find(header) if header else -1
        if start == -1:
            print(f"  ERROR: {sentinel} present but neither markers nor the fragment's "
                  f"comment header found in {target_path}; remove the stale block manually "
                  f"(the SDK is regenerable) and re-run.", file=sys.stderr)
            sys.exit(1)
        close = "</cluster>"
        ci = target.find(close, start)
        if ci == -1:
            print(f"  ERROR: no </cluster> after legacy block start in {target_path}", file=sys.stderr)
            sys.exit(1)
        new_target = target[:start] + block + target[ci + len(close):]
        with open(target_path, "w") as f:
            f.write(new_target)
        print(f"  migrated legacy block + updated: {sentinel} in {os.path.basename(target_path)}")
        return

    # Fresh injection before the final </configurator>.
    close_tag = "</configurator>"
    idx = target.rfind(close_tag)
    if idx == -1:
        print(f"  ERROR: </configurator> not found in {target_path}", file=sys.stderr)
        sys.exit(1)
    new_target = target[:idx] + block + "\n" + target[idx:]
    with open(target_path, "w") as f:
        f.write(new_target)
    print(f"  injected: {sentinel} into {os.path.basename(target_path)}")


def main():
    if len(sys.argv) != 2:
        print(f"Usage: {sys.argv[0]} <repo-root>", file=sys.stderr)
        sys.exit(1)

    root = sys.argv[1]
    target = os.path.join(root, "sdk", "gecko_sdk", "app", "zcl", "sample-extensions.xml")
    fragments_dir = os.path.join(root, "tools", "zcl")

    if not os.path.exists(target):
        print(f"ERROR: SDK not found at expected path: {target}", file=sys.stderr)
        print("Run tools/fetch-toolchain.sh first.", file=sys.stderr)
        sys.exit(1)

    fragments = sorted(
        os.path.join(fragments_dir, f)
        for f in os.listdir(fragments_dir)
        if f.endswith(".xml")
    )

    if not fragments:
        print("No ZCL extension fragments found in tools/zcl/")
        return

    print(f"Applying ZCL extensions to {os.path.relpath(target, root)}:")
    drop_sdk_sample_cluster(target)
    for frag in fragments:
        inject_fragment(target, frag)


if __name__ == "__main__":
    main()

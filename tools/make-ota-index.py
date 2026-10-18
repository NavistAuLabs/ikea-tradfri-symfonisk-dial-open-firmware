#!/usr/bin/env python3
"""Write a zigbee2mqtt OTA override-index entry for one Zigbee OTA file.

fileVersion / manufacturerCode / imageType / size come from the OTA header
itself (Zigbee OTA header, little-endian), never from arguments. No modelId:
the dial's modelId follows its mode, so the private manufacturer+imageType
pair is the match key. Entries for other imageTypes already in the output
file are kept.

  make-ota-index.py dial-v0.15.0.ota --url-base https://.../download/v0.15.0/ -o index.json
  make-ota-index.py dial-v0.15.0.ota --local -o build/ota/index.json
"""
import argparse
import hashlib
import json
import os
import struct

MAGIC = 0x0BEEF11E


def parse_header(data):
    magic, _hver, _hlen, _fc, manuf, itype, fver, _stack, _s, total = struct.unpack_from(
        "<IHHHHHIH32sI", data)
    if magic != MAGIC:
        raise ValueError(f"not a Zigbee OTA file (magic {magic:#010x})")
    if total != len(data):
        raise ValueError(f"header totalImageSize {total} != file size {len(data)}")
    return {"fileVersion": fver, "manufacturerCode": manuf, "imageType": itype, "fileSize": total}


def make_entry(path, url_base=None):
    data = open(path, "rb").read()
    name = os.path.basename(path)
    url = url_base.rstrip("/") + "/" + name if url_base else "ota/" + name
    return {"url": url, "force": False, **parse_header(data),
            "sha512": hashlib.sha512(data).hexdigest()}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("ota")
    ap.add_argument("-o", "--output", required=True)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--url-base")
    g.add_argument("--local", action="store_true", help="relative url ota/<file>")
    a = ap.parse_args()
    entry = make_entry(a.ota, None if a.local else a.url_base)
    keep = []
    if os.path.exists(a.output):
        keep = [e for e in json.load(open(a.output)) if e.get("imageType") != entry["imageType"]]
    with open(a.output, "w") as f:
        json.dump([entry] + keep, f, indent=2)
        f.write("\n")


if __name__ == "__main__":
    main()

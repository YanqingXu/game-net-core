#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Apply a verified, symmetric diagnostic overlay to an isolated source tree."""
from __future__ import annotations

import argparse
import difflib
import hashlib
import json
from pathlib import Path
import shutil

HUB = Path("src/experimental/io_uring/IoUringTcpConnectionHub.cc")
BLOBS = {
    "95cf9d4073faccebf63978d8442c47ce1a7abb58": "baseline",
    "cbb23586be46f5d9b1967ac504a5564689421df5": "candidate",
}


def instrument(source: Path) -> dict:
    source = Path(source).resolve()
    path = source / HUB
    original = path.read_bytes()
    blob = hashlib.sha1(b"blob " + str(len(original)).encode() + b"\0" + original).hexdigest()
    if blob not in BLOBS:
        raise ValueError(f"unexpected or already instrumented Hub source: {blob}")
    text = original.decode("utf-8")
    replacements = []

    def replace(name: str, before: str, after: str) -> None:
        nonlocal text
        count = text.count(before)
        if count != 1:
            raise ValueError(f"{name}: expected one anchor, found {count}")
        text = text.replace(before, after, 1)
        replacements.append(dict(name=name, count=count, before=before, after=after))

    replace("include", '#include "gamenet/experimental/io_uring/IoUringTcpConnectionHub.h"',
            '#include "gamenet/experimental/io_uring/IoUringTcpConnectionHub.h"\n'
            '#include "hub_diagnostic.h"\n'
            '#if !GAMENET_HUB_DIAGNOSTIC\n'
            '#error "Hub diagnostic overlay requires GAMENET_HUB_DIAGNOSTIC=1"\n'
            '#endif')
    replace("first-closing", "        route.phase = RoutePhase::Closing;\n",
            "        route.phase = RoutePhase::Closing;\n"
            "        gamenet_hub_diagnostic::firstClosing(route.identity.slot, route.identity.generation);\n")
    for label, member in (("receive", "receive"), ("send", "send")):
        before = f"            route->{member}Identity = {{}};\n            route->retry{member.title()}Cancel = false;\n"
        after = before + (
            "            gamenet_hub_diagnostic::event(gamenet_hub_diagnostic::Kind::Terminal,\n"
            "                route->identity.slot, route->identity.generation,\n"
            "                (route->receiveIdentity.valid() ? 1U : 0U) |\n"
            "                (route->sendIdentity.valid() ? 2U : 0U));\n")
        replace(label + "-terminal", before, after)
    replace("eof", "        if (notice.bytesTransferred() == 0) {\n",
            "        if (notice.bytesTransferred() == 0) {\n"
            "            gamenet_hub_diagnostic::event(gamenet_hub_diagnostic::Kind::Eof,\n"
            "                route.identity.slot, route.identity.generation);\n")
    replace("attempt", "    void finalizeReadyRoutes() {\n",
            "    void finalizeReadyRoutes() {\n        gamenet_hub_diagnostic::attempt();\n")
    replace("scan", "        finalizing_ = true;\n        bool progress = true;\n",
            "        finalizing_ = true;\n        gamenet_hub_diagnostic::Scan diagnosticScan;\n"
            "        bool progress = true;\n")
    replace("pass-and-visit",
            "        while (progress && phase_ == IoUringTcpHubPhase::Running) {\n"
            "            progress = false;\n"
            "            for (std::size_t index = 0; index < slots_.size(); ++index) {\n",
            "        while (progress && phase_ == IoUringTcpHubPhase::Running) {\n"
            "            diagnosticScan.pass();\n"
            "            progress = false;\n"
            "            for (std::size_t index = 0; index < slots_.size(); ++index) {\n"
            "                diagnosticScan.visit();\n")
    replace("finalize", "        auto route = std::move(slots_[index].route);\n        if (!route) return;\n",
            "        auto route = std::move(slots_[index].route);\n        if (!route) return;\n"
            "        gamenet_hub_diagnostic::finalize(route->identity.slot, route->identity.generation);\n")
    replace("callback", "                route->closeConsumer(route->identity, route->closeReason);\n",
            "                gamenet_hub_diagnostic::event(gamenet_hub_diagnostic::Kind::Callback,\n"
            "                    route->identity.slot, route->identity.generation);\n"
            "                route->closeConsumer(route->identity, route->closeReason);\n")
    # Reversing every exact substitution must reconstruct the pinned input.
    restored = text
    for replacement in reversed(replacements):
        if restored.count(replacement["after"]) != 1:
            raise ValueError("overlay is not exactly reversible")
        restored = restored.replace(replacement["after"], replacement["before"], 1)
    if restored.encode("utf-8") != original:
        raise ValueError("overlay changed code beyond the declared observations")
    output = text.encode("utf-8")
    header = Path(__file__).with_name("hub_diagnostic.h")
    patch = "".join(difflib.unified_diff(original.decode().splitlines(True),
                                       text.splitlines(True), fromfile=str(HUB),
                                       tofile=str(HUB) + ".diagnostic"))
    backup = path.with_suffix(path.suffix + ".diagnostic-original")
    backup.write_bytes(original)
    path.with_suffix(path.suffix + ".diagnostic.patch").write_text(patch, encoding="utf-8")
    shutil.copyfile(header, path.with_name(header.name))
    path.write_bytes(output)
    return dict(schema="hub-diagnostic-overlay.v1", arm=BLOBS[blob], original_git_blob=blob,
                original_sha256=hashlib.sha256(original).hexdigest(),
                instrumented_sha256=hashlib.sha256(output).hexdigest(),
                header_sha256=hashlib.sha256(header.read_bytes()).hexdigest(),
                reversible=True, replacements=replacements, patch=patch)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--output-manifest", type=Path)
    args = parser.parse_args()
    manifest = json.dumps(instrument(args.source), indent=2) + "\n"
    if args.output_manifest:
        args.output_manifest.write_text(manifest, encoding="utf-8")
    else:
        print(manifest, end="")

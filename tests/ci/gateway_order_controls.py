# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Reorder complete records in a bounded OL1–OL3 smoke trace."""

from collections.abc import Callable


def command_controls(text: str, request: int, reject: Callable[[str, str], None]) -> list[str]:
    """Reject either late prerequisite and return the other valid interleaving."""
    rows = text.splitlines()

    def stage(name: str) -> str:
        record, = (row for row in rows if row.startswith(name + " ") and f" request={request} " in row)
        return record

    admitted, handler, output = map(stage, ("admitted", "handler", "output"))
    for late in (handler, admitted):
        changed = rows.copy()
        changed.remove(late)
        changed.insert(changed.index(output) + 1, late)
        reject("\n".join(changed), "command order")
    a, b = rows.index(admitted), rows.index(handler)
    rows[a], rows[b] = rows[b], rows[a]
    return rows

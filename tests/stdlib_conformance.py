#!/usr/bin/env python3
"""
Differential standard library and Foundation conformance: rapidc_v6 vs swiftc 6.4.4.

The corpus lives in test_ext_stdlib_conformance.c. Build that file, then:

  stdlib_conformance.py run --corpus <test binary> --compiler <rapidc_v6>
  stdlib_conformance.py run --corpus <test binary> --oracle-only
  stdlib_conformance.py merge <report.json> <report.json> ...
  stdlib_conformance.py embed <case dir> <test_ext_stdlib_conformance.c>

Case format, comparison rules and options are those of conformance_harness.py.
Three things differ here:
  - RegexBuilder is linked as well.
  - A case is invalid if its output changes with the host's time zone or
    locale, so a result never depends on how the machine is set up.
  - A case that dies by a signal must have flushed some output first. One that
    crashes by accident has not, and is invalid.
"""
from __future__ import annotations

import base64
import sys
from typing import Any, Dict

import conformance_harness as base

# Each differs from the usual host in UTC offset, calendar, digits and separators.
SETTINGS = [("Asia/Kathmandu", "ar_EG@calendar=islamic"), ("America/St_Johns", "de_DE")]


class Harness(base.Harness):
    def __init__(self, args: Any, scratch: str):
        super().__init__(args, scratch)
        self.link_flags.append("-lswiftRegexBuilder")

    def oracle_uncached(self, case: base.Case, src: str, work: str) -> Dict[str, Any]:
        result = super().oracle_uncached(case, src, work)
        if "out" not in result:
            return result
        if result["code"] < 0 and not result["out"]:
            return {"invalid": f"oracle program died with signal {-result['code']} before flushing any output"}
        for zone, locale in SETTINGS:
            p = base.spawn(["/usr/bin/env", f"TZ={zone}", f"{work}/oracle", "-AppleLocale", locale],
                           base.RUN_TIMEOUT, work)
            if (p.code, base64.b64encode(p.out).decode()) != (result["code"], result["out"]):
                return {"invalid": f"oracle output changes under TZ={zone}, locale {locale}"}
        return result


if __name__ == "__main__":
    base.Harness = Harness  # type: ignore[misc]
    sys.exit(base.main())

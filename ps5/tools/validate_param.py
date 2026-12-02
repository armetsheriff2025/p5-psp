#!/usr/bin/env python3
"""Validate PS5 sce_sys/param.json metadata against console packaging rules."""

import json
import re
import sys
from pathlib import Path


def validate_param_json(path: Path) -> str:
    """Validate required fields and hardware limits in PS5 param.json.

    Returns the validated Title ID (e.g. PPSA99201) or raises SystemExit on error.
    """
    with path.open("r", encoding="utf-8") as handle:
        data = json.load(handle)

    title_id = data.get("titleId", "")
    concept_id = data.get("conceptId", "")
    content_id = data.get("contentId", "")

    if not re.fullmatch(r"PPSA\d{5}", title_id):
        raise SystemExit(f"titleId must match PPSA#####, got: {title_id!r}")
    if concept_id != title_id[4:]:
        raise SystemExit(f"conceptId {concept_id!r} must match numeric suffix of {title_id!r}")
    if not re.fullmatch(r"[A-Z]{2}\d{4}-PPSA\d{5}_00-[A-Z0-9]{16}", content_id) or title_id not in content_id:
        raise SystemExit(f"contentId is malformed or missing titleId: {content_id!r}")
    if not re.fullmatch(r"\d{2}\.\d{3}\.\d{3}", data.get("contentVersion", "")):
        raise SystemExit("contentVersion must use NN.NNN.NNN format")
    if not re.fullmatch(r"\d{2}\.\d{2}", data.get("masterVersion", "")):
        raise SystemExit("masterVersion must use NN.NN format")
    if data.get("applicationDrmType") != "free":
        raise SystemExit("homebrew applicationDrmType must be 'free'")

    download_size = data.get("downloadDataSize")
    if isinstance(download_size, bool) or not isinstance(download_size, int) or download_size < 0:
        raise SystemExit("downloadDataSize must be a non-negative integer")

    category = data.get("applicationCategoryType")
    badge = data.get("contentBadgeType")
    if (category, badge) != (0, 1):
        raise SystemExit("game/app titles require applicationCategoryType=0 and contentBadgeType=1")

    intents = data.get("gameIntent", {}).get("permittedIntents", [])
    if not any(entry.get("intentType") == "launchActivity" for entry in intents):
        raise SystemExit("gameIntent.permittedIntents must include launchActivity")

    kernel = data.get("kernel")
    if kernel is not None:
        flex_size = kernel.get("flexibleMemorySize")
        # Console enforces [2 MiB, 1 GiB]; requesting > 1 GiB triggers launch error 0x80020016.
        if isinstance(flex_size, bool) or not isinstance(flex_size, int) or not (2097152 <= flex_size <= 1073741824):
            raise SystemExit(f"kernel.flexibleMemorySize out of valid PS5 range [2097152, 1073741824]: {flex_size!r}")

    localized = data.get("localizedParameters", {})
    default_lang = localized.get("defaultLanguage", "")
    title_name = localized.get(default_lang, {}).get("titleName", "")
    if not isinstance(title_name, str) or not title_name.strip() or len(title_name) > 40:
        raise SystemExit("default titleName must be non-empty and <= 40 characters")

    return title_id


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: validate_param.py <path/to/param.json>", file=sys.stderr)
        return 2
    title_id = validate_param_json(Path(sys.argv[1]))
    print(f"OK: {title_id} param.json is valid")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

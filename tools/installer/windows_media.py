"""Windows 11 ARM64 media from Microsoft's own download page, verified by Microsoft's hashes.

Primary source (read 2026-11-11): https://www.microsoft.com/en-us/software-download/windows11arm64
- one "multi-edition ISO for Arm64", language chosen in a second dropdown;
- links are generated per request ("Validating your request ...", API
  GetProductDownloadLinksBySku) and are "valid for 24 hours";
- the page itself publishes "Hash values for the ISO files for Each Language"
  (SHA-256, e.g. "English 64-bit" -> 8992F2D2...);
- use is "governed by the Microsoft Terms of Use for this website".

The request flow behind the links is not a documented API, so this module does not
script it.  It opens the official page for the person running the installer, who
chooses the language there and starts the download; the installer then picks up the
ISO from ~/Downloads and accepts it only if its SHA-256 equals the hash the same
official page publishes for the chosen language.
"""

from __future__ import annotations

import html
import re
from pathlib import Path

PAGE = "https://www.microsoft.com/{locale}/software-download/windows11arm64"
TERMS = "https://www.microsoft.com/en-us/legal/terms-of-use"

# Page label -> (aliases accepted on the command line, page locale used to open it)
LANGUAGES = {
    "English": (("en", "en-us", "english"), "en-us"),
    "English International": (("en-gb", "english-international"), "en-gb"),
    "Arabic": (("ar",), "ar-sa"),
    "Bulgarian": (("bg",), "bg-bg"),
    "Czech": (("cs",), "cs-cz"),
    "Danish": (("da",), "da-dk"),
    "German": (("de",), "de-de"),
    "Greek": (("el",), "el-gr"),
    "Spanish": (("es", "es-es"), "es-es"),
    "Spanish (Mexico)": (("es-mx",), "es-mx"),
    "Estonian": (("et",), "et-ee"),
    "Finnish": (("fi",), "fi-fi"),
    "French Canadian": (("fr-ca",), "fr-ca"),
    "French": (("fr", "fr-fr"), "fr-fr"),
    "Hebrew": (("he",), "he-il"),
    "Croatian": (("hr",), "hr-hr"),
    "Hungarian": (("hu",), "hu-hu"),
    "Italian": (("it",), "it-it"),
    "Japanese": (("ja",), "ja-jp"),
    "Korean": (("ko",), "ko-kr"),
    "Lithuanian": (("lt",), "lt-lt"),
    "Latvian": (("lv",), "lv-lv"),
    "Norwegian": (("nb", "no"), "nb-no"),
    "Dutch": (("nl",), "nl-nl"),
    "Polish": (("pl",), "pl-pl"),
    "Brazilian Portuguese": (("pt-br",), "pt-br"),
    "Portuguese": (("pt", "pt-pt"), "pt-pt"),
    "Romanian": (("ro",), "ro-ro"),
    "Russian": (("ru", "ru-ru"), "ru-ru"),
    "Slovak": (("sk",), "sk-sk"),
    "Slovenian": (("sl",), "sl-si"),
    "Serbian Latin": (("sr", "sr-latn"), "sr-latn-rs"),
    "Swedish": (("sv",), "sv-se"),
    "Thai": (("th",), "th-th"),
    "Turkish": (("tr",), "tr-tr"),
    "Ukrainian": (("uk",), "uk-ua"),
    "Chinese Simplified": (("zh-cn", "zh-hans"), "zh-cn"),
    "Chinese Traditional": (("zh-tw", "zh-hant"), "zh-tw"),
}


class MediaError(RuntimeError):
    pass


def resolve_language(value: str) -> str:
    wanted = value.strip().lower()
    for label, (aliases, _) in LANGUAGES.items():
        if wanted == label.lower() or wanted in aliases:
            return label
    raise MediaError(f"unknown language '{value}'; one of: " + ", ".join(LANGUAGES))


def page_url(label: str) -> str:
    return PAGE.format(locale=LANGUAGES[label][1])


def published_hashes(page_html: str) -> dict[str, str]:
    """Language label -> SHA-256 from the page's 'Hash values ... Each Language' table."""
    marker = re.search(r"Hash values for the ISO files", page_html, re.I)
    if not marker:
        raise MediaError("the page has no 'Hash values for the ISO files' section")
    text = html.unescape(re.sub(r"<[^>]+>", "\n", page_html[marker.end():]))
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    result = {}
    for index, line in enumerate(lines):
        match = re.fullmatch(r"(.+?)\s+64-bit", line)
        if not match:
            continue
        for following in lines[index + 1:index + 3]:
            if re.fullmatch(r"[0-9A-Fa-f]{64}", following):
                result[match.group(1)] = following.upper()
                break
    if not result:
        raise MediaError("no '<language> 64-bit' / SHA-256 rows found")
    return result


def hash_for(page_html: str, label: str) -> str:
    hashes = published_hashes(page_html)
    if label not in hashes:
        raise MediaError(f"the page publishes no hash for '{label}' (has: {', '.join(sorted(hashes))})")
    return hashes[label]


def find_downloaded_iso(downloads: Path, since: float) -> list[Path]:
    """ARM64 ISOs that appeared in the downloads folder after `since` (complete files only)."""
    return sorted((p for p in downloads.glob("*.iso")
                   if p.stat().st_mtime >= since and "arm64" in p.name.lower()),
                  key=lambda p: p.stat().st_mtime)

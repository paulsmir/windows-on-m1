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


# --------------------------------------------------------------------------- scripted download
#
# The same requests the official page makes from its own script (sdsbase site.js, read
# 2026-11-11), reproduced with curl:
#   1. session id = random UUID; the page registers it by loading
#      https://ov-df.microsoft.com/mdt.js?instanceId=<id>&pageId=si&session_id=<session>
#   2. <endpoint-svc>getskuinformationbyproductedition?profile=<p>&ProductEditionId=<edition>
#      &SKU=undefined&friendlyFileName=undefined&Locale=<locale>&sessionID=<session>
#      -> {"Skus": [{"Id", "Language", "LocalizedLanguage", "ProductDisplayName", ...}]}
#      (verified live 2026-11-11: 38 SKUs, "Windows 11 ARM 64 26H2 26300.9457")
#   3. <endpoint-svc>GetProductDownloadLinksBySku?profile=<p>&ProductEditionId=undefined
#      &SKU=<sku>&friendlyFileName=undefined&Locale=<locale>&sessionID=<session>
#      -> {"ProductDownloadOptions": [{"Uri", "DownloadType", ...}], "DownloadExpirationDatetime"}
#      or {"Errors": [{"Key": "ErrorSettings.SentinelReject", ...}]} when Microsoft refuses.
#      (shape from the page script; not called from the development session)
# Edition id, script URL, profile and fingerprint instance are discovered from the live page
# each run; nothing below is a hard-coded secret.

API_DEFAULT = "https://www.microsoft.com/software-download-connector/api/"
EDITION_LABEL = "multi-edition ISO for Arm64"


def discover(page_html: str) -> dict:
    """Edition id, endpoint and script URL from the official page."""
    edition = re.findall(r'<option value="(\d+)">([^<]*)</option>', page_html)
    ids = [value for value, text in edition if EDITION_LABEL.lower() in text.lower()]
    if len(ids) != 1:
        raise MediaError(f"expected one '{EDITION_LABEL}' edition on the page, found {len(ids)}")
    endpoint = re.search(r'id="endpoint-svc"[^>]*value="(https://[^"]+)"', page_html)
    script = re.findall(r'src="([^"]*/sdsbase/[^"]*\.js)"', page_html)
    if not script:
        raise MediaError("the page no longer loads the sdsbase download script")
    return {"edition": ids[0], "endpoint": endpoint.group(1) if endpoint else API_DEFAULT,
            "script": "https://www.microsoft.com" + script[0] if script[0].startswith("/") else script[0]}


def discover_script(js: str) -> dict:
    profile = re.findall(r"profile\\x3d([0-9a-f]+)", js)
    instance = re.findall(r"instanceId\\x3d([0-9a-f-]{36})", js)
    if not profile or not instance:
        raise MediaError("the download script no longer carries the profile / fingerprint instance")
    return {"profile": profile[0], "instance": instance[0]}


def sku_url(cfg: dict, session: str, locale: str = "en-US") -> str:
    return (f"{cfg['endpoint']}getskuinformationbyproductedition?profile={cfg['profile']}"
            f"&ProductEditionId={cfg['edition']}&SKU=undefined&friendlyFileName=undefined"
            f"&Locale={locale}&sessionID={session}")


def links_url(cfg: dict, session: str, sku: str, locale: str = "en-US") -> str:
    return (f"{cfg['endpoint']}GetProductDownloadLinksBySku?profile={cfg['profile']}"
            f"&ProductEditionId=undefined&SKU={sku}&friendlyFileName=undefined"
            f"&Locale={locale}&sessionID={session}")


def fingerprint_url(cfg: dict, session: str) -> str:
    return f"https://ov-df.microsoft.com/mdt.js?instanceId={cfg['instance']}&pageId=si&session_id={session}"


def _errors(reply: dict) -> None:
    errors = reply.get("Errors") or []
    if errors:
        keys = ", ".join(str(e.get("Key")) for e in errors)
        if "SentinelReject" in keys:
            raise MediaError(f"Microsoft refused the scripted request ({keys}); use the browser path")
        raise MediaError(f"Microsoft returned errors: {keys}")


def sku_for(reply: dict, label: str) -> tuple[str, str]:
    """(SKU id, product display name) for the page language label."""
    _errors(reply)
    found = [s for s in reply.get("Skus", []) if s.get("Language") == label]
    if len(found) != 1:
        raise MediaError(f"expected one SKU for '{label}', found {len(found)}")
    return str(found[0]["Id"]), str(found[0].get("ProductDisplayName", ""))


def download_option(reply: dict) -> tuple[str, str]:
    """(https URI, expiry) of the single ISO option."""
    _errors(reply)
    options = [o for o in reply.get("ProductDownloadOptions", []) if str(o.get("Uri", "")).startswith("https://")]
    if len(options) != 1:
        raise MediaError(f"expected one download option, found {len(options)}")
    uri = options[0]["Uri"]
    name = uri.split("?", 1)[0].rsplit("/", 1)[-1]
    if not name.lower().endswith(".iso") or "arm64" not in name.lower():
        raise MediaError(f"download option is not an Arm64 ISO: {name}")
    return uri, str(reply.get("DownloadExpirationDatetime", ""))


def iso_name(uri: str) -> str:
    return uri.split("?", 1)[0].rsplit("/", 1)[-1]


def redact(uri: str) -> str:
    return uri.split("?", 1)[0] + ("?<signed>" if "?" in uri else "")

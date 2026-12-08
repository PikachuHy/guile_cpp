#!/usr/bin/env python3
"""Package the guile-lsp-vscode extension (including bundled pure-Guile server) into a .vsix."""

from __future__ import annotations

import json
import os
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
LSP_DIR = os.path.join(REPO_ROOT, "lsp")

with open(os.path.join(HERE, "package.json"), "r", encoding="utf-8") as f:
    PKG = json.load(f)

NAME = PKG["name"]
VERSION = PKG["version"]
PUBLISHER = PKG["publisher"]
OUT_VSIX = os.path.join(HERE, f"{NAME}-{VERSION}.vsix")

RUNTIME_NODE_PKGS = [
    "vscode-languageclient",
    "vscode-jsonrpc",
    "vscode-languageserver-protocol",
    "vscode-languageserver-types",
    "minimatch",
    "brace-expansion",
    "balanced-match",
    "semver",
]

CONTENT_TYPES_XML = """<?xml version="1.0" encoding="utf-8"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension=".bnf" ContentType="application/octet-stream"/>
  <Default Extension=".cmd" ContentType="application/octet-stream"/>
  <Default Extension=".js" ContentType="application/javascript"/>
  <Default Extension=".json" ContentType="application/json"/>
  <Default Extension=".map" ContentType="application/json"/>
  <Default Extension=".md" ContentType="text/markdown"/>
  <Default Extension=".scm" ContentType="text/plain"/>
  <Default Extension=".sh" ContentType="application/x-sh"/>
  <Default Extension=".txt" ContentType="text/plain"/>
  <Default Extension=".vsixmanifest" ContentType="text/xml"/>
  <Default Extension=".yml" ContentType="text/yaml"/>
</Types>
"""

VSIX_MANIFEST = f"""<?xml version="1.0" encoding="utf-8"?>
<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011" xmlns:d="http://schemas.microsoft.com/developer/vsx-schema-design/2011">
  <Metadata>
    <Identity Language="en-US" Id="{NAME}" Version="{VERSION}" Publisher="{PUBLISHER}" />
    <DisplayName>{PKG["displayName"]}</DisplayName>
    <Description xml:space="preserve">{PKG["description"]}</Description>
    <Tags>guile,scheme,lisp,lsp,__ext_scm,__ext_ss,__ext_sld,__ext_guile</Tags>
    <Categories>Programming Languages</Categories>
    <GalleryFlags>Public</GalleryFlags>
    <Properties>
      <Property Id="Microsoft.VisualStudio.Code.Engine" Value="{PKG["engines"]["vscode"]}" />
      <Property Id="Microsoft.VisualStudio.Code.ExtensionDependencies" Value="" />
      <Property Id="Microsoft.VisualStudio.Code.ExtensionPack" Value="" />
      <Property Id="Microsoft.VisualStudio.Code.ExtensionKind" Value="workspace" />
      <Property Id="Microsoft.VisualStudio.Code.LocalizedLanguages" Value="" />
      <Property Id="Microsoft.VisualStudio.Code.EnabledApiProposals" Value="" />
      <Property Id="Microsoft.VisualStudio.Code.ExecutesCode" Value="true" />
      <Property Id="Microsoft.VisualStudio.Services.GitHubFlavoredMarkdown" Value="true" />
      <Property Id="Microsoft.VisualStudio.Services.Content.Pricing" Value="Free"/>
    </Properties>
    <License>extension/LICENSE.txt</License>
  </Metadata>
  <Installation>
    <InstallationTarget Id="Microsoft.VisualStudio.Code"/>
  </Installation>
  <Dependencies/>
  <Assets>
    <Asset Type="Microsoft.VisualStudio.Code.Manifest" Path="extension/package.json" Addressable="true" />
    <Asset Type="Microsoft.VisualStudio.Services.Content.Details" Path="extension/readme.md" Addressable="true" />
    <Asset Type="Microsoft.VisualStudio.Services.Content.License" Path="extension/LICENSE.txt" Addressable="true" />
  </Assets>
</PackageManifest>
"""


def add_dir(zf: zipfile.ZipFile, src_dir: str, arc_prefix: str) -> int:
    count = 0
    for root, dirs, files in os.walk(src_dir):
        dirs[:] = sorted(d for d in dirs if d not in (".git", "__pycache__"))
        for fname in sorted(files):
            if fname.endswith(".d.ts") or fname.endswith(".ts"):
                continue
            full = os.path.join(root, fname)
            rel = os.path.relpath(full, src_dir)
            arc = os.path.join(arc_prefix, rel).replace(os.sep, "/")
            zf.write(full, arc)
            count += 1
    return count


def collect_runtime_node_pkgs(nm_root: str) -> list[str]:
    """Resolve transitive runtime dependencies from package.json (supports nested npm deps)."""
    queue: list[tuple[str, str | None]] = [
        (dep, None) for dep in (list(PKG.get("dependencies", {}).keys()) or list(RUNTIME_NODE_PKGS))
    ]
    seen: list[str] = []
    seen_set: set[str] = set()
    while queue:
        pkg_name, parent_dir = queue.pop(0)
        if pkg_name in seen_set:
            continue
        pkg_dir = os.path.join(nm_root, pkg_name)
        if os.path.isdir(pkg_dir):
            seen_set.add(pkg_name)
            seen.append(pkg_name)
            target_dir = pkg_dir
        elif parent_dir and os.path.isdir(os.path.join(parent_dir, "node_modules", pkg_name)):
            # Already nested inside parent_dir, which is bundled recursively by add_dir().
            target_dir = os.path.join(parent_dir, "node_modules", pkg_name)
        else:
            raise SystemExit(
                f"ERROR: Missing required runtime dependency '{pkg_name}' in {nm_root}. "
                "Run 'npm install' in editors/vscode first."
            )
        pkg_json = os.path.join(target_dir, "package.json")
        if os.path.isfile(pkg_json):
            with open(pkg_json, "r", encoding="utf-8") as f:
                sub = json.load(f)
            for dep in sub.get("dependencies", {}).keys():
                if dep not in seen_set:
                    queue.append((dep, target_dir))
    return seen


def main() -> None:
    out_dir = os.path.join(HERE, "out")
    for req_js in ("extension.js", "runtime.js"):
        if not os.path.isfile(os.path.join(out_dir, req_js)):
            raise SystemExit(
                f"ERROR: Missing compiled JS '{os.path.join(out_dir, req_js)}'. "
                "Run 'npm run compile' in editors/vscode first."
            )
    nm_root = os.path.join(HERE, "node_modules")
    runtime_pkgs = collect_runtime_node_pkgs(nm_root)

    count = 0
    with zipfile.ZipFile(OUT_VSIX, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr("extension.vsixmanifest", VSIX_MANIFEST)
        zf.writestr("[Content_Types].xml", CONTENT_TYPES_XML)

        single_files = [
            (os.path.join(HERE, "package.json"), "extension/package.json"),
            (os.path.join(HERE, "language-configuration.json"), "extension/language-configuration.json"),
            (os.path.join(HERE, "README.md"), "extension/readme.md"),
            (os.path.join(HERE, "LICENSE"), "extension/LICENSE.txt"),
            (os.path.join(HERE, "syntaxes", "guile.tmLanguage.json"), "extension/syntaxes/guile.tmLanguage.json"),
        ]
        for src, arc in single_files:
            zf.write(src, arc)
            count += 1

        # Bundle all compiled extension JS files (extension.js, runtime.js, ...)
        count += add_dir(zf, out_dir, "extension/out")

        # Bundle the pure-Guile LSP server right inside the VSIX!
        zf.write(os.path.join(LSP_DIR, "main.scm"), "extension/server/main.scm")
        count += 1
        count += add_dir(zf, os.path.join(LSP_DIR, "guile-lsp"), "extension/server/guile-lsp")

        # Bundle all transitive runtime node_modules needed by vscode-languageclient
        for pkg_name in runtime_pkgs:
            pkg_dir = os.path.join(nm_root, pkg_name)
            count += add_dir(zf, pkg_dir, f"extension/node_modules/{pkg_name}")

    size = os.path.getsize(OUT_VSIX)
    print(f"Packaged {OUT_VSIX} ({count} files, {size} bytes)")


if __name__ == "__main__":
    main()

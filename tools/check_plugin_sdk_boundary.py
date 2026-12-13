#!/usr/bin/env python3
"""Compile shipped native plugin sources against only the public SDK, not the engine."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile


def dependencies(path: Path) -> list[Path]:
    # The compiler uses a fixed target name below, so drive letters are not ambiguous.
    _, fields = path.read_text(encoding="utf-8").replace("\\\n", " ").split(":", 1)
    return [
        Path(re.sub(r"\\([ #\\])", r"\1", field).replace("$$", "$")).resolve()
        for field in re.findall(r"(?:\\[ #\\]|[^\s])+", fields)
    ]


def main() -> None:
    repo = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json-include", type=Path,
                        default=repo / "ThirdParty" / "nlohmann_json" / "include")
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    json_include = args.json_include.resolve()
    if not (json_include / "nlohmann" / "json.hpp").is_file():
        parser.error("nlohmann/json.hpp not found; pass its include directory with --json-include")
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    compiler = shlex.split(os.environ.get("CXX", "g++"))
    sdk_source = repo / "Engine" / "PluginSDK" / "Expose"
    plugin_root = repo / "Engine" / "Plugins"
    plugin_specs = sorted(plugin_root.glob("*/*/*.plugin"))
    if not plugin_specs:
        parser.error("no plugin manifests found")

    with tempfile.TemporaryDirectory(prefix="afterlight-sdk-only-") as raw:
        scratch = Path(raw)
        sdk = (scratch / "sdk").resolve()
        sdk.mkdir()
        for p in (*sdk_source.glob("ae_*.h"), sdk_source / "ae_plugin.hpp"):
            shutil.copyfile(p, sdk / p.name)

        work = []
        for manifest in plugin_specs:
            plugin = manifest.parent.resolve()
            # Module descriptors define the source roots in both plugin layouts.
            modules = sorted({p.parent for p in plugin.rglob("*.Build.cs")})
            sources = sorted({p for module in modules for p in module.rglob("*")
                              if p.is_file() and p.suffix in {".cpp", ".cc"} and
                              "Tests" not in p.relative_to(plugin).parts})
            if not sources:
                raise RuntimeError(f"No plugin source: {manifest}")
            includes = sorted({str(p.resolve()) for module in modules
                               for p in module.rglob("*")
                               if p.is_dir() and p.name in {"Internal", "Expose"}})
            includes = [str(sdk), str(json_include), *includes]
            work.extend((plugin, source, includes) for source in sources)

        def check(pair: tuple[int, tuple[Path, Path, list[str]]]) -> str:
            idx, (plugin, source, includes) = pair
            dep = scratch / f"{idx}.d"
            if not source.resolve().is_relative_to(plugin) or any(
                    not Path(p).is_relative_to(plugin) for p in includes[2:]):
                raise RuntimeError(f"{source} points outside its plugin")
            result = subprocess.run(
                [*compiler, "-std=c++23", "-DAE_HAS_RUST=1", "-fsyntax-only",
                 "-MMD", "-MT", "plugin", "-MF", str(dep),
                 *["-I" + p for p in includes], str(source)],
                cwd=repo, capture_output=True, text=True)
            if result.returncode:
                raise RuntimeError(f"{source.relative_to(repo)}:\n{result.stderr}")
            files = dependencies(dep)
            if source.resolve() not in files:
                raise RuntimeError(f"Missing compiler dependency data for {source}")
            for header in files:
                if not any(header.is_relative_to(root) for root in (plugin, sdk, json_include)):
                    raise RuntimeError(f"{source.relative_to(repo)} includes private file {header}")
            return plugin.name

        counts: dict[str, int] = {}
        with ThreadPoolExecutor(max_workers=args.jobs) as pool:
            for name in pool.map(check, enumerate(work)):
                counts[name] = counts.get(name, 0) + 1
        for name, count in sorted(counts.items()):
            print(f"{name}: {count} SDK-only source files")
        print(f"Verified {len(work)} source files from {len(counts)} plugins")


if __name__ == "__main__":
    main()

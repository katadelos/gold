#!/usr/bin/env python3
"""Build and package Gold with a prebuilt Kindle koxtoolchain."""

import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import urllib.request
import zipfile


ROOT = Path(__file__).resolve().parents[1]
TARGETS = {
    "kindle5": "arm-kindle5-linux-gnueabi",
    "kindlepw2": "arm-kindlepw2-linux-gnueabi",
    "kindlehf": "arm-kindlehf-linux-gnueabihf",
}
SOURCES = {
    "sqlite": (
        "https://www.sqlite.org/2026/sqlite-amalgamation-3530400.zip",
        "sqlite-amalgamation-3530400",
    ),
    "fbink": (
        "https://codeload.github.com/NiLuJe/FBInk/tar.gz/886f25f13368859ad8a899b88d04c26e19cda32e",
        "FBInk-886f25f13368859ad8a899b88d04c26e19cda32e",
    ),
    "font8x8": (
        "https://codeload.github.com/NiLuJe/font8x8/tar.gz/fa74831b9076805271cdedc0ee12137aa548e524",
        "font8x8-fa74831b9076805271cdedc0ee12137aa548e524",
    ),
    "stb": (
        "https://codeload.github.com/NiLuJe/stb/tar.gz/dfa32facac4a16184dd66f8e482bf15a678f2bf3",
        "stb-dfa32facac4a16184dd66f8e482bf15a678f2bf3",
    ),
    "libunibreak": (
        "https://codeload.github.com/adah1972/libunibreak/tar.gz/3ce4bfa3129ff3738046a44a6db533d2ce25af2b",
        "libunibreak-3ce4bfa3129ff3738046a44a6db533d2ce25af2b",
    ),
    "hal": (
        "https://codeload.github.com/katadelos/ereader-hal/tar.gz/360732230846ce423d42e2945a377ae7070704a3",
        "ereader-hal-360732230846ce423d42e2945a377ae7070704a3",
    ),
}


def run(*args):
    subprocess.run([str(arg) for arg in args], check=True)


def fetch_sources(output):
    cache = output / "sources"
    cache.mkdir(parents=True, exist_ok=True)
    for name, (url, directory) in SOURCES.items():
        source = cache / directory
        if source.is_dir():
            continue
        archive = cache / (name + (".zip" if url.endswith(".zip") else ".tar.gz"))
        request = urllib.request.Request(url, headers={"User-Agent": "Gold-build"})
        with urllib.request.urlopen(request, timeout=120) as response, archive.open("wb") as file:
            shutil.copyfileobj(response, file)
        if archive.suffix == ".zip":
            with zipfile.ZipFile(archive) as packed:
                if any(
                    Path(item.filename).is_absolute() or ".." in Path(item.filename).parts
                    for item in packed.infolist()
                ):
                    raise ValueError(f"Unsafe archive: {archive}")
                packed.extractall(cache)
        else:
            with tarfile.open(archive) as packed:
                packed.extractall(cache, filter="data")
        if not source.is_dir():
            raise ValueError(f"Missing source directory: {source}")
    return cache


def cmake_project(source, build, common, jobs):
    run("cmake", "-S", source, "-B", build, *common)
    run("cmake", "--build", build, "--parallel", jobs)


def build(args):
    triple = TARGETS[args.platform]
    tools = args.toolchain_root / triple / "bin"
    compiler = tools / (triple + "-gcc")
    strip = tools / (triple + "-strip")
    if not compiler.is_file() or not strip.is_file():
        raise ValueError(f"Missing koxtoolchain for {args.platform}")

    output = args.output
    source = fetch_sources(output)
    prefix = output / "sysroot"
    (prefix / "include").mkdir(parents=True, exist_ok=True)
    (prefix / "lib").mkdir(exist_ok=True)
    toolchain = output / "toolchain.cmake"
    toolchain.write_text(
        f'''set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)
set(CMAKE_C_COMPILER "{compiler}")
set(CMAKE_FIND_ROOT_PATH "{prefix}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
'''
    )
    common = [
        "-G", "Ninja",
        f"-DCMAKE_TOOLCHAIN_FILE={toolchain}",
        "-DCMAKE_BUILD_TYPE=MinSizeRel",
        f"-DCMAKE_PREFIX_PATH={prefix}",
    ]

    sqlite = source / SOURCES["sqlite"][1]
    sqlite_project = output / "sqlite-project"
    sqlite_project.mkdir(exist_ok=True)
    (sqlite_project / "CMakeLists.txt").write_text(
        f'''cmake_minimum_required(VERSION 3.21)
project(gold_sqlite LANGUAGES C)
add_library(sqlite3 STATIC "{sqlite / 'sqlite3.c'}")
target_compile_definitions(sqlite3 PRIVATE SQLITE_THREADSAFE=0 SQLITE_OMIT_LOAD_EXTENSION)
'''
    )
    sqlite_build = output / "sqlite-build"
    cmake_project(sqlite_project, sqlite_build, common, args.jobs)
    shutil.copyfile(sqlite_build / "libsqlite3.a", prefix / "lib/libsqlite3.a")
    shutil.copyfile(sqlite / "sqlite3.h", prefix / "include/sqlite3.h")

    fbink = source / SOURCES["fbink"][1]
    shutil.copytree(source / SOURCES["font8x8"][1], fbink / "font8x8", dirs_exist_ok=True)
    for dependency in ("stb", "libunibreak"):
        shutil.copytree(source / SOURCES[dependency][1], fbink / dependency, dirs_exist_ok=True)
    fbink_project = output / "fbink-project"
    fbink_project.mkdir(exist_ok=True)
    (fbink_project / "CMakeLists.txt").write_text(
        f'''cmake_minimum_required(VERSION 3.21)
project(gold_fbink LANGUAGES C)
add_library(fbink STATIC "{fbink}/fbink.c" "{fbink}/cutef8/utf8.c" "{fbink}/cutef8/dfa.c"
    "{fbink}/libunibreak/src/linebreak.c" "{fbink}/libunibreak/src/linebreakdata.c"
    "{fbink}/libunibreak/src/unibreakdef.c" "{fbink}/libunibreak/src/linebreakdef.c"
    "{fbink}/libunibreak/src/eastasianwidthdef.c")
target_compile_definitions(fbink PRIVATE FBINK_FOR_KINDLE FBINK_MINIMAL FBINK_WITH_BITMAP
    FBINK_WITH_DRAW FBINK_WITH_OPENTYPE FBINK_VERSION="886f25f")
'''
    )
    fbink_build = output / "fbink-build"
    cmake_project(fbink_project, fbink_build, common, args.jobs)
    shutil.copyfile(fbink_build / "libfbink.a", prefix / "lib/libfbink.a")
    shutil.copyfile(fbink / "fbink.h", prefix / "include/fbink.h")

    hal = source / SOURCES["hal"][1]
    run(
        "make", "-C", hal,
        f"CC={compiler}", f"AR={tools / (triple + '-ar')}",
        "CFLAGS=-Os -std=c11 -ffunction-sections -fdata-sections",
        f"-j{args.jobs}", "build/libereader-hal.a",
    )
    shutil.copyfile(hal / "build/libereader-hal.a", prefix / "lib/libereader-hal.a")
    for header in (hal / "include").glob("*.h"):
        shutil.copyfile(header, prefix / "include" / header.name)

    gold_build = output / "gold-build"
    cmake_project(
        ROOT, gold_build,
        [*common, "-DGOLD_DEVICE=ON", f"-DGOLD_RELEASE_VERSION={args.version}"],
        args.jobs,
    )
    package = output / "package"
    package.mkdir(exist_ok=True)
    binary = package / "gold"
    shutil.copy2(gold_build / "gold", binary)
    run(strip, "--strip-unneeded", binary)
    licenses = {
        "FBInk.LICENSE": fbink / "LICENSE",
        "font8x8.README": fbink / "font8x8/README",
        "stb.LICENSE": fbink / "stb/LICENSE",
        "libunibreak.LICENCE": fbink / "libunibreak/LICENCE",
        "ereader-hal.LICENSE": hal / "LICENSE",
        "cJSON.LICENSE": ROOT / "vendor/cjson/LICENSE",
        "libubox.copyright": ROOT / "vendor/libubox/debian/copyright",
        "openlipc.LICENSE": ROOT / "vendor/openlipc/LICENSE.txt",
    }
    dist = output / "dist"
    dist.mkdir(exist_ok=True)
    archive = dist / f"gold-{args.version}-{args.platform}.tar.gz"
    with tarfile.open(archive, "w:gz") as packed:
        packed.add(binary, arcname="gold")
        for name, path in licenses.items():
            packed.add(path, arcname=f"licenses/{name}")
    print(archive)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--platform", choices=TARGETS, required=True)
    parser.add_argument("--toolchain-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--jobs", type=int, default=2)
    args = parser.parse_args()
    if not re.fullmatch(r"[0-9][0-9A-Za-z.+-]*", args.version):
        parser.error("version must be a release version without the v prefix")
    if args.jobs < 1 or args.jobs > 64:
        parser.error("jobs must be between 1 and 64")
    args.output = args.output.resolve()
    args.toolchain_root = args.toolchain_root.resolve()
    args.output.mkdir(parents=True, exist_ok=True)
    build(args)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        raise SystemExit(str(error))

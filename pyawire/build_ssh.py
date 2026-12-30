"""Build the two static archives for the CFFI extension."""

import configparser
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import sysconfig
import tarfile
import tempfile
import urllib.request


def ssh_enabled():
    return os.environ.get("AW_ENABLE_SSH", "").lower() in ("1", "on", "true", "yes")


def fetch_source(wrap, directory):
    source = directory / wrap["directory"]
    if source.is_dir():
        return source

    with tempfile.TemporaryDirectory(dir=directory) as tmp:
        archive = Path(tmp) / wrap["source_filename"]
        print(f"Downloading {wrap['source_url']}", flush=True)
        with urllib.request.urlopen(wrap["source_url"], timeout=90) as response, archive.open("wb") as out:
            shutil.copyfileobj(response, out)
        if hashlib.sha256(archive.read_bytes()).hexdigest() != wrap["source_hash"]:
            raise ValueError(f"SHA-256 mismatch for {archive.name}")
        with tarfile.open(archive) as release:
            # Older Python 3.9 builds lack extraction filters. Only extract
            # archives that matched the pinned release digest above.
            if hasattr(tarfile, "data_filter"):
                release.extractall(tmp, filter="data")
            else:
                release.extractall(tmp)
        (Path(tmp) / source.name).rename(source)
    return source


def msvc_environment(platform):
    # Use the installed MSVC toolchain for the target Python, including x86
    # wheels built on a 64-bit runner.
    vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    installation = subprocess.check_output([
        vswhere, "-latest", "-products", "*", "-requires",
        "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath", "-utf8",
    ], encoding="utf-8").strip()
    if not installation:
        raise RuntimeError("Could not find Visual Studio with MSVC x86/x64 build tools")

    vcvars = Path(installation) / "VC/Auxiliary/Build/vcvarsall.bat"
    target = {"win32": "x86", "win-amd64": "amd64", "win-arm64": "amd64_arm64"}[platform]
    output = subprocess.check_output(
        f'cmd.exe /d /u /c call "{vcvars}" {target} >nul && set', encoding="utf-16le",
    )
    env = {}
    for line in output.splitlines():
        key, separator, value = line.partition("=")
        if key and separator:
            env[key.upper()] = value
    return env


def build_static(project, target, source, directory, args, env):
    build = directory / project
    subprocess.run(["cmake", "-S", source, "-B", build, *args], check=True, env=env)
    subprocess.run(["cmake", "--build", build, "--config", "Release", "--target", target,
                    "--parallel", os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL", "4")], check=True, env=env)


def build_ssh(root, wheel_data=None):
    wraps = {}
    signature = hashlib.sha256(Path(__file__).read_bytes())
    for name in ("mbedtls", "libssh2"):
        path = Path(root) / "subprojects" / (name + ".wrap")
        config = configparser.ConfigParser()
        config.read_string(path.read_text())
        wraps[name] = config["wrap-file"]
        signature.update(path.read_bytes())

    platform = sysconfig.get_platform()
    env = None
    args = ["-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_POSITION_INDEPENDENT_CODE=ON"]
    if sys.platform == "win32":
        generator = os.environ.get("CMAKE_GENERATOR") or "NMake Makefiles"
        args.extend(["-G", generator])
        if generator.startswith("Visual Studio "):
            arch = {"win-amd64": "x64", "win32": "Win32", "win-arm64": "ARM64"}[platform]
            args.extend(["-A", arch])
        else:
            env = msvc_environment(platform)
            signature.update(env["VCTOOLSINSTALLDIR"].encode())
    elif sys.platform == "darwin":
        archs = re.findall(r"-arch\s+(\S+)", os.environ.get("ARCHFLAGS", ""))
        if archs:
            args.append("-DCMAKE_OSX_ARCHITECTURES=" + ";".join(archs))
        if "MACOSX_DEPLOYMENT_TARGET" in os.environ:
            args.append("-DCMAKE_OSX_DEPLOYMENT_TARGET=" + os.environ["MACOSX_DEPLOYMENT_TARGET"])

    for key in ("CC", "CFLAGS", "CMAKE_GENERATOR", "CMAKE_TOOLCHAIN_FILE"):
        signature.update(f"{key}={os.environ.get(key, '')}\n".encode())
    signature.update(str(args).encode())
    directory = Path(__file__).resolve().parent / "build" / "ssh" / platform / signature.hexdigest()[:12]
    directory.mkdir(parents=True, exist_ok=True)
    tls = fetch_source(wraps["mbedtls"], directory)
    ssh = fetch_source(wraps["libssh2"], directory)
    crypto = directory / ("mbedcrypto.lib" if sys.platform == "win32" else "libmbedcrypto.a")
    library = directory / ("libssh2.lib" if sys.platform == "win32" else "libssh2.a")
    args.append(f"-DCMAKE_ARCHIVE_OUTPUT_DIRECTORY_RELEASE={directory}")
    if not crypto.exists():
        build_static("tls-build", "mbedcrypto", tls, directory, args + [
            "-DENABLE_PROGRAMS=OFF", "-DENABLE_TESTING=OFF", "-DMBEDTLS_FATAL_WARNINGS=OFF",
        ], env)
    if not library.exists():
        build_static("ssh-build", "libssh2_static", ssh, directory, args + [
            "-DBUILD_SHARED_LIBS=OFF", "-DBUILD_STATIC_LIBS=ON", "-DBUILD_TESTING=OFF",
            "-DBUILD_EXAMPLES=OFF", "-DCRYPTO_BACKEND=mbedTLS",
            f"-DMBEDTLS_INCLUDE_DIR={tls / 'include'}", f"-DMBEDCRYPTO_LIBRARY={crypto}",
        ], env)

    if wheel_data is not None:
        notices = wheel_data.setdefault("force_include", {})
        notices[str(ssh / "COPYING")] = "awire/licenses/libssh2-COPYING.txt"
        notices[str(tls / "LICENSE")] = "awire/licenses/mbedtls-LICENSE.txt"
    return [str(ssh / "include"), str(tls / "include")], [str(library), str(crypto)]

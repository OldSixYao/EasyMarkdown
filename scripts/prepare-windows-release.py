#!/usr/bin/env python3
"""生成 Windows 更新压缩包、首次安装包和签名更新清单。"""

import argparse
import ctypes
import getpass
import hashlib
import io
import os
import plistlib
import re
import struct
import subprocess
import tempfile
import zipfile
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
INSTALLER_SCRIPT = ROOT / "Windows/Native/Installer/EasyMarkdown.iss"
RELEASE_FILES = (
    "EasyMarkdown.exe",
    "Lexilla-LICENSE.txt",
    "MD4C-LICENSE.md",
    "Scintilla-LICENSE.txt",
    "Unicode-LICENSE.txt",
    "WebP-LICENSE.txt",
    "WebP-PATENTS.txt",
    "SVG-RENDERER-LICENSES.txt",
    "AVIF-LICENSES.txt",
)
MAXIMUM_ARCHIVE_BYTES = 64 * 1024 * 1024
RELEASE_HEADER = b"EasyMarkdown-Windows-Update-v1\n"
NOTES_HEADER = b"EasyMarkdown-Windows-Notes-v1\n"
MAXIMUM_NOTES_BYTES = 4096
MAXIMUM_NOTE_LINES = 8
MAXIMUM_NOTE_LINE_UNITS = 320
SIGNATURE_LINE_SIZE = len(b"signature\t") + 128 + 1
UNSAFE_NOTE_CODEPOINTS = (0x061C, 0x200E, 0x200F, *range(0x2028, 0x202F), *range(0x2066, 0x206A), 0xFEFF)


def architecture(image):
    if len(image) < 64 or image[:2] != b"MZ":
        raise ValueError("应用不是有效的 Windows 可执行文件。")
    offset, = struct.unpack_from("<I", image, 60)
    if offset > len(image) - 24 or image[offset:offset + 4] != b"PE\0\0":
        raise ValueError("应用缺少有效的 Windows 可执行文件头。")
    machine, = struct.unpack_from("<H", image, offset + 4)
    if machine not in (0x8664, 0xAA64):
        raise ValueError("应用必须使用 x64 或 ARM64 架构。")
    return "x64" if machine == 0x8664 else "arm64"


class FileMetadata:
    def __init__(self, executable):
        version = ctypes.WinDLL("version", use_last_error=True)
        version.GetFileVersionInfoSizeW.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_uint32)]
        version.GetFileVersionInfoSizeW.restype = ctypes.c_uint32
        version.GetFileVersionInfoW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p]
        version.GetFileVersionInfoW.restype = ctypes.c_int
        version.VerQueryValueW.argtypes = [ctypes.c_void_p, ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_void_p),
                                           ctypes.POINTER(ctypes.c_uint)]
        version.VerQueryValueW.restype = ctypes.c_int
        size = version.GetFileVersionInfoSizeW(str(executable), None)
        if not size or size > 1024 * 1024:
            raise ValueError("应用缺少有效版本资源。")
        self.buffer = ctypes.create_string_buffer(size)
        if not version.GetFileVersionInfoW(str(executable), 0, size, self.buffer):
            raise ctypes.WinError(ctypes.get_last_error())
        self.query = version.VerQueryValueW

    def read(self, field):
        address = ctypes.c_void_p()
        length = ctypes.c_uint()
        key = "\\StringFileInfo\\040904b0\\" + field
        if not self.query(self.buffer, key, ctypes.byref(address), ctypes.byref(length)) or not length.value:
            return ""
        return ctypes.wstring_at(address, length.value).removesuffix("\0")


def collect_files(directory):
    contents = {}
    size = 0
    for name in RELEASE_FILES:
        path = directory / name
        if not path.is_file() or path.is_symlink() or path.resolve() != path:
            raise ValueError(f"发布目录缺少普通文件 {name}。")
        length = path.stat().st_size
        if not length or length > MAXIMUM_ARCHIVE_BYTES - size:
            raise ValueError(f"发布文件大小不符合要求：{name}")
        with path.open("rb") as file:
            content = file.read(length + 1)
        if len(content) != length:
            raise ValueError(f"打包期间文件发生变化：{name}")
        contents[name] = content
        size += length
    return contents


def embedded_release(image):
    with tempfile.TemporaryDirectory(prefix="EasyMarkdown-version-") as directory:
        executable = Path(directory) / "EasyMarkdown.exe"
        executable.write_bytes(image)
        metadata = FileMetadata(executable)
        return metadata.read("ProductVersion"), metadata.read("FileVersion"), metadata.read("UpdatePublicKey")


def build_archive(files, *, stored=False):
    buffer = io.BytesIO()
    method = zipfile.ZIP_STORED if stored else zipfile.ZIP_DEFLATED
    with zipfile.ZipFile(buffer, "w") as archive:
        for name, data in files.items():
            entry = zipfile.ZipInfo(name)
            entry.create_system = 0
            entry.external_attr = 0x20
            archive.writestr(entry, data, compress_type=method, compresslevel=9)
    archive_bytes = buffer.getvalue()
    if len(archive_bytes) > MAXIMUM_ARCHIVE_BYTES:
        raise ValueError("安装包超过更新程序允许的大小。")
    return archive_bytes


def build_installer(compiler, destination, files, release, full_version, name):
    with tempfile.TemporaryDirectory(prefix="EasyMarkdown-setup-", dir=destination) as temporary:
        staging = Path(temporary)
        payload = staging / "payload"
        payload.mkdir()
        for filename, data in files.items():
            (payload / filename).write_bytes(data)
        package_names = "|".join(filename.lower() for filename in files)
        subprocess.run([str(compiler), "/Qp", f"/DReleaseVersion={release}", f"/DReleaseBuild={full_version}",
                        f"/DPayloadDir={payload}", f"/DReleaseFiles={package_names}", f"/O{staging}",
                        f"/F{name.removesuffix('.exe')}", str(INSTALLER_SCRIPT)], check=True)
        return (staging / name).read_bytes()


def load_release_key(signing_key, embedded_public_key):
    from cryptography.hazmat.primitives import serialization
    from cryptography.hazmat.primitives.asymmetric import ec

    pem = signing_key.read_bytes()
    try:
        key = serialization.load_pem_private_key(pem, None)
    except TypeError:
        password = getpass.getpass("Windows 更新签名密钥密码：").encode()
        key = serialization.load_pem_private_key(pem, password)
    if not isinstance(key, ec.EllipticCurvePrivateKey) or not isinstance(key.curve, ec.SECP256R1):
        raise ValueError("更新签名需要 P-256 私钥。")
    coordinates = key.public_key().public_numbers()
    if embedded_public_key != f"{coordinates.x:064x}{coordinates.y:064x}":
        raise ValueError("签名密钥与可执行文件内置的 Windows 更新公钥不匹配。")
    return key


def sign_payload(key, payload):
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.asymmetric import ec, utils

    algorithm = ec.ECDSA(hashes.SHA256())
    signature = key.sign(payload, algorithm)
    key.public_key().verify(signature, payload, algorithm)
    r, s = utils.decode_dss_signature(signature)
    return payload + f"signature\t{r:064x}{s:064x}\n".encode("ascii")


def manifest_payload(release, build, arch, archive_bytes, digest):
    row = f"{release}\t{build}\t{arch}\t10.0.19045\t{len(archive_bytes)}\t{digest}\n"
    return RELEASE_HEADER + row.encode("ascii")


def changelog_points(changelog, release):
    heading = f"## {release}"
    current = False
    found = False
    points = []
    for line in changelog.replace("\r\n", "\n").split("\n"):
        if line.startswith("## "):
            if current and line != heading:
                current = False
            if line == heading:
                if found:
                    raise ValueError(f"版本记录重复列出了 {release}。")
                current = found = True
            continue
        if current and line.startswith("- "):
            text = re.sub(r"\[([^\[\]]+)\]\([^\s)]+\)", r"\1", line[2:].strip(" "))
            text = text.replace("`", "").replace("**", "").strip(" ")
            if not text:
                raise ValueError(f"版本 {release} 有空白更新要点。")
            points.append(f"• {text}")
    if not points or len(points) > MAXIMUM_NOTE_LINES:
        raise ValueError(f"版本 {release} 须包含 1 至 {MAXIMUM_NOTE_LINES} 条更新要点。")
    return points


def notes_payload(changelog, release, build, arch, digest):
    points = changelog_points(changelog, release)
    for line in points:
        if len(line.encode("utf-16-le")) // 2 > MAXIMUM_NOTE_LINE_UNITS or any(
                ord(character) < 32 or 127 <= ord(character) <= 159 or ord(character) in UNSAFE_NOTE_CODEPOINTS
                for character in line):
            raise ValueError(f"版本 {release} 的更新要点过长或包含控制字符。")
    row = f"{release}\t{build}\t{arch}\t{digest}\n".encode("ascii")
    body = ("\n".join(points) + "\n").encode("utf-8")
    payload = NOTES_HEADER + row + body
    if len(payload) + SIGNATURE_LINE_SIZE > MAXIMUM_NOTES_BYTES:
        raise ValueError(f"版本 {release} 的更新说明超过允许大小。")
    return payload


def sign_release(signing_key, embedded_public_key, release, build, arch, archive_bytes, digest, changelog):
    manifest = manifest_payload(release, build, arch, archive_bytes, digest)
    notes = notes_payload(changelog, release, build, arch, digest)
    key = load_release_key(signing_key, embedded_public_key)
    return sign_payload(key, manifest), sign_payload(key, notes)


def write_output(path, contents):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as file:
        location = Path(file.name)
        try:
            file.write(contents)
            file.close()
            os.replace(location, path)
        finally:
            location.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True, help="由 CMake 安装命令生成的目录")
    parser.add_argument("--destination", type=Path, required=True, help="本地发布产物目录")
    parser.add_argument("--iscc", type=Path, help="Inno Setup 的 ISCC.exe 路径，用于生成首次安装包")
    parser.add_argument("--signing-key", type=Path, help="存放在仓库外的 P-256 PEM 私钥")
    parser.add_argument("--stored", action="store_true", help="生成 0.1.52 及更早的更新程序可读取的无压缩包")
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("发布打包须在 Windows 上读取应用的内嵌版本资源。")
    source = args.source.resolve(strict=True)
    destination = args.destination.resolve()
    if destination.is_relative_to(source):
        parser.error("请使用与应用安装目录不同的输出目录。")
    bundle = plistlib.loads((ROOT / "scripts/Info.plist").read_bytes())
    release = bundle["CFBundleShortVersionString"]
    build = bundle["CFBundleVersion"]
    files = collect_files(source)
    executable = files["EasyMarkdown.exe"]
    arch = architecture(executable)
    embedded_version, embedded_build, embedded_key = embedded_release(executable)
    if embedded_version != release or embedded_build != f"{release}.{build}":
        parser.error("可执行文件版本与 scripts/Info.plist 不一致。")
    compiler = args.iscc.resolve() if args.iscc else None
    if compiler and (not compiler.is_file() or arch != "x64"):
        parser.error("首次安装包需要有效的 ISCC.exe 路径和 x64 应用。")
    base_name = f"EasyMarkdown-{release}-windows-{arch}"
    archive_name = f"{base_name}.zip"
    notes_name = f"{base_name}-notes-v1.txt"
    installer_name = f"{base_name}-setup.exe"
    archive = build_archive(files, stored=args.stored)
    digest = hashlib.sha256(archive).hexdigest()
    signed_artifacts = None
    if args.signing_key:
        path = args.signing_key.resolve(strict=True)
        if path.is_relative_to(ROOT):
            parser.error("签名私钥必须保存在项目仓库外。")
        changelog = (ROOT / "CHANGELOG.md").read_bytes().decode("utf-8")
        signed_artifacts = sign_release(path, embedded_key, release, build, arch, archive, digest, changelog)
    elif (destination / "windows-v1.txt").exists() or (destination / notes_name).exists():
        parser.error("输出目录已有更新签名文件。请为未签名的安装包使用其他目录。")
    destination.mkdir(parents=True, exist_ok=True)
    if not compiler and (destination / installer_name).exists():
        parser.error("输出目录已有同版本首次安装包，请提供 --iscc 或改用其他目录。")
    artifacts = [(archive_name, archive)]
    if compiler:
        try:
            installer = build_installer(compiler, destination, files, release, embedded_build, installer_name)
        except (OSError, subprocess.CalledProcessError) as error:
            parser.exit(1, f"无法生成首次安装包：{error}\n")
        artifacts.append((installer_name, installer))
    for name, contents in artifacts:
        write_output(destination / name, contents)
    checksums = "".join(f"{hashlib.sha256(contents).hexdigest()}  {name}\n" for name, contents in artifacts)
    write_output(destination / "SHA256SUMS.txt", checksums.encode("ascii"))
    if signed_artifacts:
        manifest, notes = signed_artifacts
        write_output(destination / notes_name, notes)
        write_output(destination / "windows-v1.txt", manifest)
    print(f"Windows 更新压缩包：{destination / archive_name}")
    if compiler:
        print(f"Windows 首次安装包：{destination / installer_name}")


if __name__ == "__main__":
    main()

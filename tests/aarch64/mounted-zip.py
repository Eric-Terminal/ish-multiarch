"""用 Apple 命令桥和只读挂载验证 Alpine unzip 对大备份包的读取。"""

import argparse
from pathlib import Path
import subprocess
import tempfile
import zipfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probe", type=Path, help="aarch64_apple_command_probe 可执行文件")
    parser.add_argument("root", type=Path, help="已解包的隔离 fakefs 根目录")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "backup.zip"
        block = bytes(1024 * 1024)
        with zipfile.ZipFile(path, "w") as archive:
            with archive.open("payload.bin", "w") as payload:
                for _ in range(344):
                    payload.write(block)
            archive.writestr(zipfile.ZipInfo("tail.txt"), b"mounted-zip-ok\n",
                             zipfile.ZIP_DEFLATED)
        with zipfile.ZipFile(path) as archive:
            if archive.testzip() is not None:
                raise ValueError("宿主校验 ZIP 的 CRC 失败")

        # 目录读取需要从文件末尾定位；提取最后一项还需要跳过大文件数据。
        result = subprocess.run([
            args.probe.resolve(), args.root.resolve(),
            "set -e; /usr/bin/unzip -l /mnt/fixture/backup.zip; "
            "/usr/bin/unzip -p /mnt/fixture/backup.zip tail.txt",
            directory,
        ], stdout=subprocess.PIPE, text=True, timeout=60)
        print(result.stdout, end="")
        result.check_returncode()
        if not any(line.split()[:1] == [str(344 * len(block))] and
                   line.split()[-1] == "payload.bin" for line in result.stdout.splitlines()):
            raise ValueError("unzip 列表缺少完整大小的 payload.bin")
        if not result.stdout.endswith("mounted-zip-ok\n"):
            raise ValueError("unzip 未读出末尾条目的原文")


if __name__ == "__main__":
    main()

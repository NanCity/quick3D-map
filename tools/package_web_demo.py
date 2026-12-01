"""整理可发布到 GitHub Pages 的静态文件，排除构建中间产物和其他城市数据。"""

import argparse
from pathlib import Path
import shutil
import zipfile


def package(build: Path, output: Path) -> None:
    build = build.resolve(strict=True)
    output = output.resolve()
    if output == build or output in build.parents:
        raise ValueError("发布目录不能覆盖构建目录或其上级目录")
    required = ["index.html", "style.css", "boot.js", "coi-serviceworker.js", "qtloader.js", "aksu.js", "aksu.wasm", "aksu.data"]
    for name in required:
        if not (build / name).is_file():
            raise FileNotFoundError(f"缺少构建输出：{name}")
    output.mkdir(parents=True, exist_ok=True)
    for name in required:
        shutil.copyfile(build / name, output / name)
    for worker in build.glob("aksu*.worker.js"):
        shutil.copyfile(worker, output / worker.name)
    for city in ["aksu", "nanjing"]:
        names = ["ATTRIBUTION.txt", "city.json", "features.mvt.json", "features.mvt.sqlite", "features.mvtpack"]
        for name in names[:3]:
            destination = output / "data" / city / name
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(build / "city-data" / city / name, destination)
        # 提供可在桌面版使用的完整离线数据下载，避免让用户逐一保存索引和数据包。
        with zipfile.ZipFile(output / "data" / f"{city}-offline.zip", "w", zipfile.ZIP_DEFLATED) as archive:
            for name in names:
                archive.write(build / "city-data" / city / name, f"{city}/{name}")
    (output / ".nojekyll").write_text("", encoding="utf-8")
    shutil.copyfile(Path(__file__).resolve().parents[1] / "web/fonts/OFL.txt", output / "FONT-LICENSE.txt")
    shutil.copyfile(Path(__file__).resolve().parents[1] / "web/fonts/OFL-Arabic.txt", output / "FONT-LICENSE-Arabic.txt")
    size = sum(path.stat().st_size for path in output.rglob("*") if path.is_file())
    print(f"GitHub Pages output: {output}, {size / 1024 / 1024:.1f} MiB")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    package(args.build, args.output)

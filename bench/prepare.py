"""核对 PIXEL-2 预建规则包，并在全新安装目录中原样复制配方和空台图。"""

import hashlib
import json
from pathlib import Path


def verify_rules(directory, expected):
    rules = (directory / "rules.json").read_bytes()
    digest = hashlib.sha256(rules).hexdigest()
    if digest != expected or (directory / "rules.sha256").read_bytes() != digest.encode("ascii"):
        raise ValueError(f"{directory} 规则摘要与配方不匹配")
    bundle = json.loads(rules)
    for name in ("template", "texture"):
        image = directory / f"{name}.png"
        if hashlib.sha256(image.read_bytes()).hexdigest() != bundle[f"{name}_sha256"]:
            raise ValueError(f"{image} 与规则包不匹配")


def main():
    root = Path(__file__).resolve().parent
    reference = (root / "station.reference.json").read_bytes()
    cfg = json.loads(reference)
    specs = cfg.get("bench_specs", [])
    if (cfg.get("version") != "PIXEL-2" or cfg.get("bench") is not True
            or cfg.get("rules_dir") != "models/pixel"
            or [spec["id"] for spec in specs] != ["small", "large"]):
        raise ValueError("需要包含小规格和大规格的 PIXEL-2 台架配方")
    for spec, name in zip(specs, ("pixel", "pixel-large")):
        verify_rules(root / "models" / name, spec["rules_sha256"])

    background = (root / "desk.png").read_bytes()
    if (cfg["background_file"] != "images/desk.png"
            or hashlib.sha256(background).hexdigest() != cfg["background_sha256"]):
        raise ValueError("木桌空台图与配方不匹配")

    outputs = ((root / "images/desk.png", background),
               (root / "config/station.json", reference))
    for path, _ in outputs:
        if path.parent.is_symlink() or path.is_symlink() or path.exists():
            raise FileExistsError(f"请在全新安装目录中准备配方，拒绝覆盖 {path}")
    for path, data in outputs:
        path.parent.mkdir(exist_ok=True)
        with path.open("xb") as f:
            f.write(data)


if __name__ == "__main__":
    main()

import json


def dump(kn, path):
    head = {k: v for k, v in kn.items() if k not in ("names", "notes", "fields")}
    lines = ["{"]
    parts = [f' "{k}": {json.dumps(v, ensure_ascii=False)}' for k, v in head.items()]
    for key in ("names", "notes", "fields"):
        if key in kn:
            body = ",\n".join("  " + json.dumps(e, ensure_ascii=False, separators=(", ", ": ")) for e in kn[key])
            parts.append(f' "{key}": [\n{body}\n ]' if kn[key] else f' "{key}": []')
    lines.append(",\n".join(parts))
    lines.append("}")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")

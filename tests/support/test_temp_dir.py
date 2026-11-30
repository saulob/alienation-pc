from contextlib import contextmanager
import os
from pathlib import Path
import re
import shutil
import stat
import tempfile


def canonical(path):
    forbidden = {".", "..", ".git", ".claude"}
    if not Path(path).is_absolute() or any(part.lower() in forbidden for part in re.split(r"[\\/]", str(path))):
        raise ValueError(f"unsafe test path: {path}")
    path = Path(path)
    for entry in (path, *path.parents):
        info = entry.lstat()
        if stat.S_ISLNK(info.st_mode) or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise ValueError(f"linked test path: {entry}")
    real = path.resolve(strict=True)
    if any(part.lower() in forbidden for part in real.parts):
        raise ValueError(f"unsafe canonical test path: {real}")
    return real


def remove_owned_directory(root, parent, checkout):
    root = canonical(root)
    parent = canonical(parent)
    checkout = canonical(checkout)
    if root.parent != parent or root == checkout or root in checkout.parents or checkout in root.parents:
        raise ValueError(f"unsafe test cleanup root: {root}")

    def validate(path):
        if not canonical(path).is_relative_to(root):
            raise ValueError(f"test cleanup path escapes fixture: {path}")
        if path.is_dir():
            for child in path.iterdir():
                validate(child)

    def retry_readonly(function, path, error):
        target = Path(path)
        if not isinstance(error[1], PermissionError) or not canonical(target).is_relative_to(root):
            raise error[1]
        info = target.lstat()
        if not stat.S_ISREG(info.st_mode) or info.st_mode & stat.S_IWRITE:
            raise error[1]
        target.chmod(info.st_mode | stat.S_IWRITE)
        function(path)

    validate(root)
    shutil.rmtree(root, onerror=retry_readonly)


@contextmanager
def isolated_temp_directory(checkout, prefix):
    if os.name == "nt":
        parent = os.environ.get("TEMP", os.environ.get("TMP", Path.home() / "AppData" / "Local" / "Temp"))
    else:
        parent = os.environ.get("TMPDIR", "/tmp")
    parent = canonical(parent)
    checkout = checkout.resolve(strict=True)
    if checkout == parent or checkout in parent.parents or not re.fullmatch(r"[a-z0-9-]+", prefix):
        raise ValueError(f"unsafe test temporary parent: {parent}")
    root = Path(tempfile.mkdtemp(prefix=prefix + "-", dir=parent))
    try:
        yield root
    finally:
        remove_owned_directory(root, parent, checkout)

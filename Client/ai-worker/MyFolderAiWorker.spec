# Build on the target OS/architecture with the pinned requirements-build.txt.
from pathlib import Path
from PyInstaller.utils.hooks import collect_submodules, collect_data_files, copy_metadata

root = Path(SPECPATH)
hidden = []
datas = []
for package in ("langgraph", "langgraph_sdk", "langchain_core", "langsmith"):
    hidden += collect_submodules(package, filter=lambda name: ".tests" not in name)
    datas += collect_data_files(package)
for package in ("langgraph", "langgraph-checkpoint", "langgraph-prebuilt", "langchain-core", "httpx", "pydantic"):
    datas += copy_metadata(package, recursive=True)
a = Analysis([str(root / "worker.py")], pathex=[str(root)], binaries=[], datas=datas,
    hiddenimports=hidden, hookspath=[], hooksconfig={}, runtime_hooks=[],
    excludes=["tkinter", "IPython", "pytest", "numpy", "pandas"], noarchive=False)
pyz = PYZ(a.pure)
exe = EXE(pyz, a.scripts, [], exclude_binaries=True, name="MyFolderAiWorker",
    debug=False, bootloader_ignore_signals=False, strip=False, upx=False, console=True)
coll = COLLECT(exe, a.binaries, a.datas, strip=False, upx=False, name="MyFolderAiWorker")

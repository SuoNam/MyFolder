"""Entry point launched by QProcess; stdout is reserved for bounded JSON Lines."""
import os
import sys
import contextlib

# Do not inherit tracing/telemetry or user-site import hooks into the model worker.
for key in list(os.environ):
    if key.startswith(("LANGCHAIN_", "LANGSMITH_", "LANGGRAPH_")):
        os.environ.pop(key, None)
os.environ["LANGCHAIN_TRACING_V2"] = "false"
os.environ["LANGSMITH_TRACING"] = "false"
sys.dont_write_bytecode = True

try:
    with contextlib.redirect_stdout(sys.stderr):
        from myfolder_worker.main import main
except ImportError:
    sys.stderr.write("MyFolder AI Worker dependencies unavailable.\n")
    raise SystemExit(2)

if __name__ == "__main__":
    main()

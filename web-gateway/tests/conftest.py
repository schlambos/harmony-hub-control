import sys
from pathlib import Path

# The package and the test helpers import without an install.
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

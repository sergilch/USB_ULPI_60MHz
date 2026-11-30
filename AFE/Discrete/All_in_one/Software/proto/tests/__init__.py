"""prototype tests: python3 -m unittest discover -s tests -t .   (in Software/proto)"""
import os
import sys

_here = os.path.dirname(os.path.abspath(__file__))
if _here not in sys.path:
    sys.path.insert(0, _here)              # `from util import ...` under either discover layout

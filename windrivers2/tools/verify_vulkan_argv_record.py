#!/usr/bin/env python3
import sys
from pathlib import Path
from package_wddm_release import read_flag_tokens
read_flag_tokens(Path(sys.argv[1]))

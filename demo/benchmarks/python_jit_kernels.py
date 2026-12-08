#!/usr/bin/env python3
"""Thin compatibility wrapper; individual benchmark sources live in benchmarks/cases/."""
from pathlib import Path
import runpy

runpy.run_path(str(Path(__file__).resolve().parents[2] / 'benchmarks/harnesses/python_runner.py'), run_name='__main__')

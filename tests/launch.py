"""tests/export.py started without `cotocoa run`; only the simulation has the connections."""
import os
import runpy
import sys
import yaml
import cotocoa

original = cotocoa.Context
config = yaml.safe_load(os.environ['COTOCOA_TEST_PLAN']) if sys.argv[1] == 'sim' and 'COTOCOA_TEST_PLAN' in os.environ else None
cotocoa.Context = lambda name: original(name, config=config)
runpy.run_path(os.path.join(os.path.dirname(__file__), 'export.py'), run_name='__main__')

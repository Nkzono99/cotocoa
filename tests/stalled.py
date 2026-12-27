import os
import sys
import time
import numpy as np
from cotocoa import Context

name = sys.argv[1]
with Context(name) as ctx:
    if name=='producer':
        ctx.send('field',np.zeros(3),step=99)
        ctx.flush()
    else:
        time.sleep(float(os.environ.get('COTOCOA_TEST_STALL','10')))

#!/bin/bash
#SBATCH -t 0:10:00
#SBATCH --rsc p=5:t=1:c=1
#SBATCH -J cotocoa-clean
#SBATCH -o build/cotocoa-clean.%j.out
#SBATCH -e build/cotocoa-clean.%j.err
set -euo pipefail
cd "${SLURM_SUBMIT_DIR:?}"
export OMP_NUM_THREADS=1 OPENBLAS_NUM_THREADS=1 MKL_NUM_THREADS=1
repo="$PWD"
python="${COTOCOA_PYTHON:-$repo/.venv/bin/python}"
destination="$repo/build/clean-check-$SLURM_JOB_ID"
mkdir -p "$destination/source" "$destination/wheels" "$destination/site"
git archive HEAD | tar -x -C "$destination/source"
source_tree="$destination/source"
cmake -S "$source_tree" -B "$source_tree/build" -DCMAKE_C_COMPILER=mpiicc -DCMAKE_Fortran_COMPILER=mpiifort
cmake --build "$source_tree/build" -j 2
ctest --test-dir "$source_tree/build" --output-on-failure
export PYTHONPATH="$source_tree/python"
"$python" -m pytest -q "$source_tree/tests"
MPICC=mpiicc "$python" -m pip wheel "$source_tree" "$source_tree/ctca4py" --no-deps -w "$destination/wheels"
"$python" -m pip install --no-deps --target "$destination/site" "$destination"/wheels/*.whl
export PYTHONPATH="$destination/site"
unset COTOCOA_LIBRARY     # the wheel of cotocoa has its own, that of ctca4py has none
export CTCA4PY_LIBRARY="$source_tree/build/libcotocoa.so"
cd "$destination"
srun -n 1 "$python" -c 'from pathlib import Path; import cotocoa,ctca4py; from ctca4py import CTCAWorker; from ctca4py.ctcaworker import CTCAWorker as W; assert W is CTCAWorker; assert Path(cotocoa.__file__).parent.parent.name=="site"; assert Path(ctca4py.__file__).parent.parent.name=="site"; W(); print("PASS installed wheels outside source tree")'
cat > "$destination/coupling.yaml" <<EOF
runtime:
  timeout_seconds: 60
programs:
  producer:
    command: ["$source_tree/build/tests/typed_fortran", producer]
    ranks: 2
  consumer:
    command: ["$python", "$source_tree/tests/typed.py", consumer]
    ranks: 2
connections:
  - from: producer.field
    to: consumer.field
    axes: [x, y, z]
EOF
export COTOCOA_TEST_DTYPE=1 COTOCOA_TEST_NDIM=3 COTOCOA_TEST_LOAN=1 COTOCOA_TEST_ASSEMBLE=1
"$python" -m cotocoa run "$destination/coupling.yaml" --launcher slurm --probe-first --run-dir "$destination/run"
"$python" -m cotocoa status "$destination/run" --json > "$destination/status.json"
echo 'PASS clean archive, native build, unit contracts, real wheels and borrowed Fortran/Python assembly'

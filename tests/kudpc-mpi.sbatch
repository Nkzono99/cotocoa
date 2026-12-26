#!/bin/bash
#SBATCH -t 0:30:00
#SBATCH --rsc p=8:t=1:c=1
#SBATCH -J cotocoa-mpi
#SBATCH -o build/cotocoa-mpi.%j.out
#SBATCH -e build/cotocoa-mpi.%j.err

# From the repository root, with the modules it was built with:
#   sbatch -p <queue> tests/kudpc-mpi.sbatch [group ...]      groups: see tests/run_mpi.py
set -euo pipefail
cd "${SLURM_SUBMIT_DIR:?}"
export OMP_NUM_THREADS=1 OPENBLAS_NUM_THREADS=1 MKL_NUM_THREADS=1
export PYTHONPATH="$PWD/python"
"${COTOCOA_PYTHON:-.venv/bin/python}" tests/run_mpi.py "$@"

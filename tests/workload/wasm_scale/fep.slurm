#!/usr/bin/env bash
#SBATCH --job-name=aiwn-wasm-scale
#SBATCH --partition=dgxh100
#SBATCH --cpus-per-task=32
#SBATCH --hint=nomultithread
#SBATCH --mem=12G
#SBATCH --time=00:10:00
set -euo pipefail
umask 077
cd "$SLURM_SUBMIT_DIR"
out="$PWD/results-$SLURM_JOB_ID"
mkdir "$out"
scratch=$(mktemp -d "/dev/shm/aiwn-scale-$SLURM_JOB_ID.XXXXXX")
trap 'rm -rf -- "$scratch"' EXIT
tar -xf "$PWD/payload.tar" -C "$scratch"
cd "$scratch"
sha256sum -c manifest.sha256
cp manifest.sha256 aiwnios-revision air-revision "$out/"
{ hostname; lscpu -e=CPU,SOCKET,CORE,NODE; grep Cpus_allowed_list /proc/self/status; } > "$out/host.txt"
python3 run.py --node ./node --harness node_harness.js --air air --mir mir \
    --out "$out/trials" --cores 1 2 4 8 16 32 --repeats 2 --timeout 38 \
    | tee "$out/run.log"
